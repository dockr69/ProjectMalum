// SPDX-License-Identifier: MIT
#pragma once
/* P3, the A690 kernel service core behind the user client: clients (one address space each), the msm-style
 * parameters Turnip needs at start, buffers, submissions and fence waits. The shape follows the msm UAPI subset
 * Turnip's msm backend uses (GET_PARAM, GEM_NEW, GEM_INFO, GEM_CLOSE, GEM_SUBMIT, WAIT_FENCE; parameter and
 * buffer-flag numbers are msm's, include/uapi/drm/msm_drm.h), so a user-space shim can map one onto the other.
 * KPI-free: address-space objects come from ObjEnv (each is ~200 KB, too big for the kext's static data), the
 * rest through the Vm and Queue environments; tests/gpu_a690_service_driver.cpp drives it against fakes.
 *
 * Not thread-safe: the user client serialises every call (one lock around the service).
 *
 * Client close: the GPU is switched off the client's table first (Queue::retire_vm); its address space is
 * destroyed once that switch completed, so a closed client whose switch is still pending stays a zombie that
 * every later call tries to reap; when the switch itself could not be queued (kAgain: ring full, or a CPU
 * switch found the GPU busy) every later call retries it. After hang() every submission fails with kIo; zombies
 * then wait for the GPU reset, which the glue runs between reset_begin() and reset_done() (the hardware side is
 * gpu_spike's recover). Policy as Linux's recover_worker minus the replay: the reset kills all outstanding work,
 * its fences report kIo for good, and the fault counter (MSM_PARAM_FAULTS) tells Turnip its device is lost. The
 * counter is each client's own: it moves for the culprit and for those whose work the reset dropped, so another
 * program's hang does not take away the desktop's device. */

#include <stddef.h>
#include <stdint.h>

#include "gpu_a690_queue.hpp"
#include "gpu_a690_vm.hpp"

namespace malum::a690svc {

enum : int {
    kOk = 0, kNoEnt = -2, kIo = -5, kNoMem = -12, kBusy = -16, kInval = -22, kNoSpc = -28, kAgain = -35,
    kTimeout = -60,
};

/* msm parameter numbers this service answers */
enum : uint32_t {
    kParamGpuId = 0x01, kParamGmemSize = 0x02, kParamChipId = 0x03, kParamGmemBase = 0x06,
    kParamPriorities = 0x07, kParamFaults = 0x09, kParamVaStart = 0x0e, kParamVaSize = 0x0f,
};
/* A690 (Linux a6xx_catalog.c: revn 690, chip id 0x06090000, SZ_4M GMEM; GMEM base 0 for ADRENO_6XX_GEN3+) */
inline constexpr uint64_t kGpuId = 690, kChipId = 0x06090000, kGmemSize = 4ull << 20, kGmemBase = 0;

/* msm buffer flags this service accepts (MSM_BO_*) */
enum : uint32_t {
    kMsmBoGpuReadOnly = 0x00000002, kMsmBoCached = 0x00010000, kMsmBoWc = 0x00020000,
    kMsmBoUncached = 0x00040000, kMsmBoCacheMask = 0x000f0000,
};

/* A client costs one a690vm::Vm (its object table,  170 KB from ObjEnv) and at least one page table: all taken,
 * 128 are ~23 MB. A process needs one, two with a second copy of the user space (the Metal plug-in's beside
 * Mesa's); 8 leaves room, and one program cannot take the others' slots. */
inline constexpr uint32_t kMaxClients = 128;
inline constexpr uint32_t kMaxClientsPerProcess = 8;
/* No fence progress for this long with work outstanding: the watchdog declares a hang (msm's hangcheck looks
 * at CP progress every 500 ms; with only the fence to go by, a generous window keeps long jobs alive). */
inline constexpr uint32_t kHangUs = 5u * 1000u * 1000u;
/* The queue re-arms after a hang (when the fence catches up) only while at most kMaxRevives hangs fell within
 * the last kReviveWindowUs: a client reopening to hang the GPU again costs everyone at most that many stalls a
 * minute, and cannot stop the GPU for good either (the glue also refuses the culprit's task). */
inline constexpr uint32_t kMaxRevives = 3;
inline constexpr uint64_t kReviveWindowUs = 60ull * 1000u * 1000u;
/* Fence ranges lost to resets that poll/wait keep reporting as kIo (merged when there are more). */
inline constexpr uint32_t kLostRanges = 8;
/* Outstanding submissions a client may have: what another program's turn has to wait for at most. */
inline constexpr uint32_t kMaxInFlight = 8;
/* A refused submitter that has not tried again for this long no longer holds the others back. */
inline constexpr uint64_t kWaiterStaleUs = 100u * 1000u;
/* Owners of outstanding submissions by seqno: more than the ring can hold (8192 words, >= 15 a submission). */
inline constexpr uint32_t kOwnerSlots = 1024;

struct ObjEnv {
    void *ctx;
    /* Zeroed storage for one a690vm::Vm, or nullptr. */
    void *(*alloc)(void *ctx, size_t bytes);
    void (*free)(void *ctx, void *p, size_t bytes);
};

/* The ring as a log line tells it. */
struct State {
    uint32_t completed, issued, space, outstanding, waiting; /* outstanding: the client's; waiting: clients in line */
    bool dead;
};

/* In place of an IOSurface id: the screen (gpu_a690_screen.hpp). MemEnv::open_surface gets it and decides. */
inline constexpr uint32_t kScreenSurface = 0xffffffffu;

class Service {
public:
    Service(a690queue::Queue &queue, const gpu_smmu::Env &smmu, const a690vm::MemEnv &mem,
            const ObjEnv &obj) noexcept
        : q_(queue), smmu_(smmu), mem_(mem), obj_(obj) {}

    /* kNoSpc without a client slot, kNoMem without storage or a root table. */
    int open(uint32_t &client, uint64_t owner = 0) noexcept; /* owner: the process, 0 for none */
    /* kNoEnt for an unknown client; kAgain / kIo when the table switch could not be queued (the client is
     * gone either way and becomes a zombie). */
    int close(uint32_t client) noexcept;

    int get_param(uint32_t client, uint32_t param, uint64_t &value) noexcept;
    /* `flags`: msm MSM_BO_* (GPU_READONLY and one cache mode; none: write-combined). */
    int gem_new(uint32_t client, uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept;
    /* An IOSurface as a buffer of `client` (CPU-cached; the caller keeps the caches in order). kNoEnt when the client
     * may not use it or it does not exist, kInval for id 0 or without surface support. Importing twice gives
     * the same buffer (compared by memory, not by id: an id can go to a new surface while the old memory is still
     * imported); one gem_close ends it, as with a DRM prime import. */
    int gem_import(uint32_t client, uint32_t surface, uint32_t &handle, uint64_t &iova, uint64_t &size) noexcept;
    int gem_info(uint32_t client, uint32_t handle, a690vm::BoInfo &out) noexcept;
    int gem_close(uint32_t client, uint32_t handle) noexcept;
    /* kAgain (try again shortly; the user client does) when the ring is full, the client has kMaxInFlight
     * submissions outstanding, the CPU's table switch needs an idle GPU, or another client has been waiting
     * longer: refused submitters take turns in the order they came, so that no program starves another. */
    int submit(uint32_t client, const a690queue::SubmitReq &req, uint32_t &fence) noexcept;
    /* Non-blocking: kOk once `fence` passed, kAgain before, kIo when it never will (the queue was stopped),
     * kInval for a fence not issued. */
    int poll(uint32_t client, uint32_t fence) noexcept;
    /* Polls until `fence` passed or `timeout_us`: blocks, so never under a lock other callers need (the user
     * client waits with poll() and drops its lock between polls). */
    int wait(uint32_t client, uint32_t fence, uint32_t timeout_us) noexcept;

    /* The caller decided the GPU hung: counts a fault and stops the queue. */
    void hang() noexcept;
    /* Called with the time on every entry and while waiters sleep: hang() once the fence has not moved for
     * kHangUs with work outstanding. The client whose submission is at the head of the queue (the oldest not
     * completed) is refused from then on (kIo); clients merely queued behind it are not. Should the fence still
     * reach the last submission, the queue re-arms (bounded, see kMaxRevives). A GPU that never finishes needs
     * the reset (open). */
    void watchdog(uint64_t now_us) noexcept;
    /* True while a declared hang stopped the queue and a GPU reset is allowed: as for re-arming, at most
     * kMaxRevives hangs within kReviveWindowUs (a client cannot keep the GPU resetting). */
    bool may_reset() const noexcept;
    /* Before the hardware reset: everything issued after the fence the GPU reached is lost (poll/wait: kIo,
     * also after this and later resets). Returns the fence word the reset must leave behind (the last issued). */
    uint32_t reset_begin() noexcept;
    /* After the hardware reset (ring restarted empty, fence word at reset_begin()'s value, TTBR0 at the empty
     * table): the queue takes submissions again; closed clients' tables go. */
    void reset_done() noexcept;
    /* Frees closed buffers and zombie clients whose fences passed. */
    void reap() noexcept;

    State state(uint32_t client) noexcept;
    /* True for a live client a declared hang shut out (unknown handles: false). */
    bool banned(uint32_t client) const noexcept;
    /* The client handle whose submission was at the head of the queue at the last declared hang (0: none). It
     * may have closed since; the handle stays unique (generation-tagged). */
    uint32_t culprit() const noexcept { return culprit_; }
    uint32_t clients() const noexcept;
    uint32_t zombies() const noexcept;
    /* Destroys every client and zombie: only with the GPU stopped. */
    void shutdown() noexcept;

private:
    struct Client {
        a690vm::Vm *vm;
        uint32_t retire_seqno, last_seqno;
        bool submitted, banned;
        uint16_t gen;
        bool live, zombie, retiring; /* retiring: the switch off its table is on the ring */
        uint64_t owner;
        uint64_t ticket, seen_us;    /* refused and waiting: its place in line (0: not waiting), last try */
        uint32_t sent[kMaxInFlight]; /* the newest fences, sent[nsent % kMaxInFlight] the oldest */
        uint32_t nsent;
        uint32_t faults; /* hangs it caused or lost work to: MSM_PARAM_FAULTS */
    };
    bool behind(const Client &c, uint64_t now) const noexcept; /* another one is ahead in line */
    Client *find(uint32_t client) noexcept;
    bool may_revive() const noexcept;
    bool lost(uint32_t fence) const noexcept; /* issued before the last reset and not completed by then */
    int retire(a690vm::Vm &vm, uint32_t &seqno) noexcept; /* retire_vm, recording the seqno as no client's */
    void destroy(Client &c) noexcept;

    a690queue::Queue &q_;
    gpu_smmu::Env smmu_;
    a690vm::MemEnv mem_;
    ObjEnv obj_;
    Client clients_[kMaxClients]{};
    uint32_t culprit_ = 0;
    uint32_t owner_[kOwnerSlots]{}; /* client handle by seqno % kOwnerSlots, 0 for the service's own */
    uint64_t now_us_ = 0;           /* the watchdog's last time */
    uint64_t tickets_ = 0;
    uint64_t hang_us_[kMaxRevives + 1]{};
    uint32_t nhangs_ = 0;
    uint32_t seen_fence_ = 0; /* the watchdog's last observed fence and when it moved (or work began) */
    uint64_t seen_us_ = 0;
    bool watching_ = false;
    /* the fences each reset lost (from < fence <= to), oldest first; when full, the two oldest merge, which can
     * only turn a good fence between them into a reported loss, never a lost one into success */
    struct Lost {
        uint32_t from, to;
    };
    Lost lost_[kLostRanges]{};
    uint32_t nlost_ = 0;
};

} // namespace malum::a690svc
