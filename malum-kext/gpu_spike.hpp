#pragma once
/* The gated A690 board spike (P2, docs/superpowers/plans/2026-12-19-pddrmmsm-q8b-gpu-port.md): its steps in
 * order over abstract register windows, so the whole sequence is host-tested (tests/test_q8b_gpu.py). KPI-free;
 * gpu_a690_spike.cpp maps the windows and calls run() only when boot-arg malum_gpu_spike=N is set.
 *
 * Each step logs "[Q8B-GPU] step N ..." and the spike stops at the first failure; every wait is bounded
 * (spec "Wait budgets"). Steps:
 *   0 firmware check (no hardware) and the cooling gate     5 SQE image in the GPU's kernel half
 *   1 G11: the three gpucc GDSC words, read-only            6 hw_init, ring, CP start, ME_INIT
 *   2 CX GDSC on, GMU/hub roots 200 MHz, the branches       7 zap-less trust fallback (after CP init, as upstream)
 *   3 GPU SMMU stage 1, stream matches                      8 sentinel CP_MEM_WRITE + fence submission
 *   4 GMU memory, firmware, boot, HFI, GX on                9 read back: fence, then the GPU-written value
 *                                                          10 an ir3 compute shader (cs_iota) through an IB
 *                                                          11 cs_saxpy: float FMA, two UAVs, a constant buffer
 *                                                          12 a sysmem draw: a RECTLIST into a 32x32 RGBA8 target
 * After step 9, with irq_probe: the interrupt line probe (gpu_spike_irq.cpp), read-only on the GIC.
 * Nothing claims a step it did not run. */

#include <stddef.h>
#include <stdint.h>

#include "gpu_ring.hpp"

namespace malum::gpu_spike {

enum class Win : uint8_t { Gcc, Gpucc, Gpu, Gmu, Rscc, Pdc, Smmu, Gicd };

enum : int { kOk = 0, kSkipped = 1, kIo = -5, kNoMem = -12, kInval = -22, kNotBuilt = -38, kTimeout = -60 };

inline constexpr uint32_t kLastStep = 12;
inline constexpr uint64_t kMaxFirmware = 16u << 20; /* a660_gmu.bin is ~40 KiB, a660_sqe.fw ~30 KiB */

struct Env {
    void *ctx;
    uint32_t (*rd)(void *ctx, Win w, uint32_t off);
    void (*wr)(void *ctx, Win w, uint32_t off, uint32_t v);
    void (*delay_us)(void *ctx, uint32_t us);
    void (*log)(const char *fmt, uint32_t a, uint32_t b);
    /* Zeroed, 4 KiB-aligned, physically contiguous memory with an uncached CPU view; false on failure. */
    bool (*dma_alloc)(void *ctx, uint32_t size, uint64_t *phys, uint8_t **cpu);
    void (*barrier)(void *ctx); /* dsb: CPU writes to DMA memory visible to the GPU, the GMU and the walker */
};

struct Firmware {
    const uint8_t *sqe;
    size_t sqe_len;
    const uint8_t *gmu;
    size_t gmu_len;
};

struct Request {
    uint32_t last_step; /* malum_gpu_spike=N; 0 = do nothing */
    bool cooled;        /* malum_gpu_cooled=1: fan or heatsink confirmed; without it only steps 0-1 run */
    bool irq_probe = false; /* malum_gpu_irqprobe=1: after step 9, which GIC line the fence IRQ raises */
};

struct Outcome {
    uint32_t reached; /* last step completed */
    int err;          /* kOk, kSkipped (stopped at the cooling gate) or the failing step's error */
};

/* What a bring-up that reached step 9 (the GPU executed and wrote back) leaves to the P3 service: the kernel ring
 * and its fence, the GPU bank's TTBR0 table (the spike maps only in the kernel half, so it holds nothing: the
 * service's "empty" table), and calls on the spike's state for the bank-0 TLB flush, a TTBR0 switch by the
 * CPU (ASID 0, then the flush) and the write-pointer kick (barrier first, no drain). */
struct Handoff {
    gpu_ring::Ring *ring;
    const volatile uint32_t *fence;
    uint64_t fence_iova, info_iova, user_table;
    void *ctx;
    int (*flush)(void *ctx, int bank);
    int (*set_ttbr0)(void *ctx, uint64_t table);
    void (*kick)(void *ctx, uint32_t wptr);
    /* The GPU reset after a declared hang (gpu_spike_recover.cpp): stops the GPU as Linux's a6xx_recover does on
     * an A690 (SQE halt, GMU forced off, bus halt, core reset, RSC off, clocks off, CX collapse), then steps 2-9
     * again on the same memory, stream matches and kernel tables, and leaves `fence` in the fence word with
     * TTBR0 at the empty table and an empty ring. kOk, or the failing step's error: the GPU is then stopped and
     * stays so (a reboot brings it back). Every wait is bounded. */
    int (*recover)(void *ctx, uint32_t fence);
    /* After a declared hang, before anything is stopped: logs the fence, the ring and IB pointers, the CP's and
     * RBBM's error registers and the SMMU banks' faults. Reads only; GPU registers only with GX on. */
    void (*report)(void *ctx);
    /* GX clock: 270 MHz (low) or 690 MHz, by the vote message Linux's devfreq sends while the GPU runs. kOk once the
     * GMU acknowledged it (about 0.1 ms; bounded at 1 s). */
    int (*clock)(void *ctx, bool low);
};

/* `out`, when given, is filled only by a run with req.last_step == 9 that passed it: later steps leave
 * unprivileged buffers in the kernel half, so a GPU that ran them is never handed to clients. */
Outcome run(const Env &e, const Firmware &fw, const Request &req, Handoff *out = nullptr) noexcept;

/* /chosen/malum-gpu-fw `reg`: four little-endian u64 <sqe_pa sqe_size gmu_pa gmu_size> (q8b_dt.py). False for an
 * empty or oversized image or a range that wraps. */
struct FwPlace {
    uint64_t sqe_pa, sqe_size, gmu_pa, gmu_size;
};
bool parse_fw_place(const uint8_t raw[32], FwPlace &out) noexcept;

/* Shape checks before any register access: SQE whole dwords and at least the version word plus one
 * instruction; GMU parses (gpu_gmu::parse_image) into at least one loadable block. */
int check_firmware(const Firmware &fw, void (*log)(const char *, uint32_t, uint32_t)) noexcept;

} // namespace malum::gpu_spike
