#pragma once
/* The apps side of the Q8B audio DSP link: SMEM items, GLINK on them, the GPR channel "adsp_apps" and the first
 * question to the DSP's audio framework manager (APM): is the framework ready? Free of kernel calls (host-tested in
 * tests/q8b_adsp_link.cpp against a scripted ADSP); the two registers it touches go through callbacks.
 *
 * Layout as Linux uses it (drivers/rpmsg/qcom_glink_smem.c, sc8280xp.dtsi; facts, no code taken from Linux):
 *   SMEM partition shared by apps (host 0) and the ADSP (remote-pid 2)
 *   item 478  descriptor, 32 bytes, made by apps: [0] TX tail, [1] TX head, [2] RX tail, [3] RX head
 *   item 479  our TX FIFO, 16 KiB, made by apps
 *   item 480  the ADSP's FIFO (our RX), made by the ADSP
 *   allocation under TCSR mutex 3 (smem hwlocks = <&tcsr_mutex 3>, tcsr_mutex@1f40000, stride 0x1000), owner id 1
 *   doorbell  IPCC@408000 SEND_ID (0x0c) = client LPASS (3) << 16 | signal GLINK_QMP (0)
 *   channel   "adsp_apps" is opened by the ADSP; apps answers (Linux registers the GPR device on the remote open)
 * GLINK, SMEM and GPR come from UniXNU (malum-kext/qcom_unixnu). */
#include <stdint.h>

#include "qcom_unixnu/QcomGlink.h"
#include "qcom_unixnu/QcomSmem.h"
#include "qcom_unixnu/ShengGpr.h"

namespace malum::q8b_adsp_link {

inline constexpr uint64_t kMutexPhys = 0x01f40000ull + 3ull * 0x1000ull;
inline constexpr uint64_t kIpccPhys = 0x00408000ull;
inline constexpr uint32_t kIpccSendId = 0x0c;
inline constexpr uint32_t kDoorbell = 3u << 16 | 0u;
inline constexpr uint32_t kAppsProcId = 1;
inline constexpr uint32_t kMutexTries = 1000;
inline constexpr uint16_t kAdspPid = 2;
inline constexpr uint16_t kItemDesc = 478, kItemTx = 479, kItemRx = 480;
inline constexpr uint32_t kDescBytes = 32, kTxFifoBytes = 0x4000;
inline constexpr uint32_t kIntents = 8, kIntentBytes = 512, kIntentBytesTotal = kIntents * kIntentBytes;
inline constexpr uint32_t kApmQueries = 10;

enum class Reg : uint8_t { kMutex, kIpccSend };
struct Hw {
    volatile uint8_t *smem;  // the SMEM region, mapped
    uint32_t smem_size;
    void *ctx;
    uint32_t (*rd32)(void *ctx, Reg r);
    void (*wr32)(void *ctx, Reg r, uint32_t v);
    void (*delay_us)(void *ctx, uint32_t us);
};

enum class Stage : uint8_t {
    kIdle,
    kNoPartition,   // no SMEM partition shared with the ADSP
    kMutexBusy,     // TCSR mutex 3 stayed taken by another processor
    kAllocFailed,   // items 478/479 could not be made or found
    kWaitRxFifo,    // the ADSP has not made item 480 yet
    kWaitChannel,   // GLINK runs, "adsp_apps" is not open yet
    kWaitApm,       // asked the APM, no "ready" yet
    kReady,         // the APM says the audio framework is ready
    kApmRefused,    // the APM answered the query with an error
    kApmGaveUp,     // no "ready" after kApmQueries questions
    kLinkCorrupt,   // the receive FIFO held something that cannot be GLINK: the link stopped
};

struct Link {
    Hw hw{};
    QcomSmem smem{};
    QcomSmemPartition part{};
    QcomGlink glink{};
    QcomGlinkChannel *gpr = nullptr;
    GprSpfProbe spf{};
    Stage stage = Stage::kIdle;
    int last_rc = 0;           // the last SMEM or GLINK error code
    uint32_t doorbells = 0;
    uint8_t channel_up = 0;
    /* Every packet on adsp_apps once the APM is ready; data is valid during the call only. */
    void (*packet)(void *ctx, const uint8_t *data, uint32_t length) = nullptr;
    void *packet_ctx = nullptr;
    uint8_t *intents = nullptr;  // kIntentBytesTotal of receive buffers, set by the owner before start (data only)
};

/* The apps side of SMP2P (drivers/soc/qcom/smp2p.c): item 429 with "master-kernel", then the doorbell. A DSP started
 * before the OS has its own item (443) and, in SMP2P version 1, adds "slave-kernel" only once ours is there.
 * Writes nothing and touches no register unless the DSP's item is sound. l is only the work space (too large for a
 * kernel stack); start() sets it up again afterwards. */
inline constexpr uint16_t kItemSmp2pIn = 443, kItemSmp2pOut = 429;
inline constexpr uint32_t kSmp2pDoorbell = 3u << 16 | 2u;  // IPCC client LPASS, signal SMP2P
enum class Smp2p : uint8_t { kSent, kNoPartition, kNoDspItem, kBadDspItem, kMutexBusy, kAllocFailed };
Smp2p smp2p_open(Link &l, const Hw &hw) noexcept;
const char *smp2p_name(Smp2p s) noexcept;

/* Finds the partition, makes items 478 and 479 under the mutex, sets GLINK up on them and waits for the ADSP to
 * open "adsp_apps". Returns the stage reached; kAllocFailed without l.intents. */
Stage start(Link &l, const Hw &hw) noexcept;
/* One step: picks up item 480 once the ADSP made it, runs GLINK, asks the APM once the channel is up. Call it on
 * every doorbell from the ADSP or timer tick (the link polls; IPCC receive interrupts come later). */
Stage poll(Link &l) noexcept;
/* The APM answer timer ran out: ask again or give up. */
Stage apm_timeout(Link &l) noexcept;
/* After kReady: runs GLINK once and hands packets to l.packet. kReady, or kLinkCorrupt when the link stopped. */
Stage service(Link &l) noexcept;
/* After kReady: queues one GPR packet; QcomGlinkOk, QcomGlinkAgain (retry after service) or another error. */
int send(Link &l, const uint8_t *data, uint32_t length) noexcept;
const char *stage_name(Stage s) noexcept;
/* Ended: no further poll changes the stage. */
bool finished(Stage s) noexcept;

} // namespace malum::q8b_adsp_link
