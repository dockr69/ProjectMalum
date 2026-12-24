#pragma once
/* State the spike's steps share (gpu_spike*.cpp only): DMA chunks, the GPU SMMU's geometry and tables, the GMU's
 * memory, the HFI queues, the SQE image. Nothing is freed: the spike leaves the board in a documented state. */

#include "gpu_ring.hpp"
#include "gpu_smmu.hpp"
#include "gpu_spike.hpp"

namespace malum::gpu_spike {

/* ~22 GMU chunks (gmu::kRanges, 16.6 MiB) + ~20 page tables + the SQE image + ring, memptrs, sentinel + the
 * buffers of steps 10-12 (4 + 6 + 5) and their page tables: 70 through step 12 (host-counted), 10 spare */
inline constexpr uint32_t kMaxAllocs = 80;
inline constexpr uint32_t kIbScratch = 512; /* dwords: IBs are built here, then copied with word stores */
inline constexpr uint32_t kChunk = 1u << 20; /* GMU memory comes in chunks of at most 1 MiB (contiguity) */

/* SMMU-500 (arm,mmu-500): global space 0, global space 1 one page above, context banks from NUMPAGE pages up */
inline constexpr uint32_t kSmmuCr0 = 0x0, kSmmuIdr0 = 0x20, kSmmuIdr1 = 0x24, kSmmuSmr = 0x800, kSmmuS2cr = 0xc00;
inline constexpr uint32_t kCr0ClientPd = 1u << 0, kSmrValid = 1u << 31;
inline constexpr uint32_t kCbTlbiAll = 0x618, kCbTlbSync = 0x7f0, kCbTlbStatus = 0x7f4, kCbTtbr0 = 0x020;
inline constexpr uint32_t kCbFsr = 0x58, kCbFar = 0x60, kCbFsynr0 = 0x68; /* fault status, address, syndrome */
inline constexpr int kBankGpu = 0, kBankGmu = 1;
/* Stream IDs (board DT iommus): GPU 0x0 and 0x1, GMU 0x5, each with mask 0xc00 */
inline constexpr uint32_t kSidMask = 0xc00;

/* Kernel-half (TTBR1) IOVAs: the SQE image read-only (unprivileged: its fetch is not APRIV), the ring
 * privileged read-only, memptrs and the sentinel buffer privileged read-write */
inline constexpr uint64_t kSqeIova = gpu_smmu::kVaHalf + 0x10000000ull;
inline constexpr uint64_t kRingIova = gpu_smmu::kVaHalf + 0x10100000ull;
inline constexpr uint64_t kMemptrsIova = gpu_smmu::kVaHalf + 0x10200000ull;
inline constexpr uint64_t kSentinelIova = gpu_smmu::kVaHalf + 0x10300000ull;
inline constexpr uint32_t kSentinel = 0x600d0690u, kCpuInit = 0xdeadbeefu;
/* Steps 10 and up, one 16 MiB window per step: shader, UAV descriptors, IB and constant buffer read-only, the
 * UAVs read-write, all unprivileged (SP, IB and indirect constant fetches are not APRIV accesses). */
enum CsSlot : uint32_t { kCsCode, kCsDesc, kCsIb, kCsUbo, kCsUav0 };
inline constexpr uint64_t cs_iova(uint32_t step, uint32_t slot) {
    return gpu_smmu::kVaHalf + 0x10400000ull + uint64_t(step - 10) * 0x1000000ull + uint64_t(slot) * 0x100000ull;
}
/* Step 12 in the same scheme: both shaders and the IB read-only, the render target and the CCU flush timestamp
 * read-write, all unprivileged. */
enum DrawSlot : uint32_t { kDrawVs, kDrawFs, kDrawIb, kDrawRt, kDrawFlush };
inline constexpr uint64_t draw_iova(uint32_t slot) { return cs_iova(12, slot); }
inline constexpr uint32_t kDrawSize = 32, kDrawPixel = 0xff00ff00u; /* RGBA8 UNORM (0, 1, 0, 1), little endian */

struct Alloc {
    uint64_t phys;
    uint8_t *cpu;
    uint32_t size;
};

struct GmuMap {
    uint32_t va, size;
    uint8_t *cpu;
};

struct State {
    Env e{};
    Firmware fw{};
    Alloc allocs[kMaxAllocs];
    uint32_t nallocs = 0;
    uint32_t replay = 0; /* a recovery's re-run: alloc() hands out allocs[0..replay) again, zeroed, in order */
    uint32_t smr[3] = {}, nsmr = 0; /* the stream-match registers step 3 took (a re-run takes the same) */
    /* true from the start of a recovery until it succeeded: the GPU is stopped, CX may be off and the bank
     * geometry is being rebuilt, so the handoff calls stay off the SMMU */
    bool smmu_down = false;
    bool gx_collapsed = false; /* force_off collapsed and clamped GX: step_power releases it */
    /* SMMU */
    uint32_t page = 0, cb_base = 0, num_smr = 0;
    gpu_smmu::Env smmu{};
    gpu_smmu::Root gpu_user{}, gpu_kernel{}, gmu_root{};
    /* GMU memory, by GMU address */
    GmuMap gmu_maps[kMaxAllocs];
    uint32_t ngmu = 0;
    uint32_t hfi_seq = 0;
    /* SQE, ring, memptrs (fence at 0, read pointer at gpu_ring::kMemptrsRptr), sentinel buffer */
    uint64_t sqe_iova = 0;
    gpu_ring::Ring ring{nullptr, nullptr};
    volatile uint32_t *memptrs = nullptr, *sentinel = nullptr;
    uint32_t ib[kIbScratch]; /* steps 10-12 build their IB here (normal memory), then copy it word by word */
};

/* Fresh state for one run, field by field (no large temporary on the kernel stack). */
void reset(State &s, const Env &e, const Firmware &fw) noexcept;
/* For a recovery's re-run of steps 2-9: keeps Env, firmware, the allocations and the stream matches; every other
 * field as reset(). */
void reset_for_replay(State &s) noexcept;
/* Zeroed, 4 KiB-aligned, physically contiguous; false when the allocator fails or the table is full. */
bool alloc(State &s, uint32_t size, Alloc &out) noexcept;
/* CPU view of a DMA physical address (page tables), nullptr when not ours. */
uint8_t *cpu_of(const State &s, uint64_t phys) noexcept;
/* CPU view of GMU address `va` with `len` bytes behind it in one chunk, nullptr otherwise. */
uint8_t *gmu_cpu(const State &s, uint32_t va, uint32_t len) noexcept;
/* Bounded poll of (rd & mask) == want; true when it matched. */
bool poll(const Env &e, Win w, uint32_t off, uint32_t mask, uint32_t want, uint32_t poll_us,
          uint32_t total_us) noexcept;

int step_smmu(State &s) noexcept; /* 3 */
int step_gmu(State &s) noexcept;  /* 4 */
int step_sqe(State &s) noexcept;  /* 5 */
int step_cp(State &s) noexcept;      /* 6 */
int step_trust(State &s) noexcept;   /* 7 */
int step_submit(State &s) noexcept;  /* 8 */
int step_readback(State &s) noexcept; /* 9 */
int step_compute(State &s) noexcept;  /* 10 */
int step_saxpy(State &s) noexcept;    /* 11 */
int step_draw(State &s) noexcept;     /* 12 */

/* Shared by steps 6-10 (gpu_spike_cp.cpp): a fresh buffer mapped in the GPU bank's kernel half (logs `what`
 * with the failing stage and error), the write pointer to the CP with a bounded drain, the CP status dump. */
/* After a failed step from 4 on (0: after a hang): each context bank's fault status, and for a fault its address and syndrome. */
void smmu_report(const State &s, uint32_t step) noexcept;
/* For the service handoff (gpu_spike_mem.cpp): bank-0 TLB flush, CPU TTBR0 switch, plain write-pointer kick. */
int handoff_flush(void *ctx, int bank) noexcept;
int handoff_set_ttbr0(void *ctx, uint64_t table) noexcept;
void handoff_kick(void *ctx, uint32_t wptr) noexcept;
void handoff_report(void *ctx) noexcept; /* gpu_spike_cp.cpp */
int handoff_clock(void *ctx, bool low) noexcept; /* gpu_spike_gmu.cpp */
/* The recovery's stop (gpu_spike_recover.cpp): everything before the re-run of steps 2-9. Logs what did not
 * settle and goes on, as upstream does; only GPU-window accesses need GX on and are skipped without it. */
void force_off(State &s) noexcept;
bool map_new(State &s, uint32_t size, uint64_t iova, uint32_t perm, Alloc &a, const char *what) noexcept;
bool cp_kick(State &s) noexcept;
void cp_report(const State &s, uint32_t step) noexcept;
bool wait_fence(State &s, uint32_t seqno) noexcept;
int probe_irq_line(State &s) noexcept; /* after step 9: gpu_spike_irq.cpp */

} // namespace malum::gpu_spike
