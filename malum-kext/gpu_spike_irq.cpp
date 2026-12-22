/* The interrupt line probe (research R3), after step 9 with boot-arg malum_gpu_irqprobe=1: does the A690's RBBM
 * interrupt reach the GIC, and at which INTID? sc8280xp.dtsi gives the GPU SPI 300 (INTID 332), but how
 * AppleARMGICv3 numbers a DT specifier is unknown (R3.4), so before a driver registers a handler this proves the
 * wire alone, without delivering anything:
 *   - the GIC is only read. A level-sensitive SPI is pending while its line is high, enabled or not, so
 *     GICD_ISPENDR shows the line without an interrupt reaching a CPU. If firmware left INTID 332 enabled,
 *     raising it would hand XNU an interrupt nobody handles: the probe stops before touching the GPU.
 *   - the GPU: RBBM_INT_CLEAR_CMD drops the CACHE_FLUSH_TS status the earlier fences left (the ring sets the IRQ
 *     bit on every fence, gpu_ring.cpp), RBBM_INT_0_MASK lets only CP_CACHE_FLUSH_TS (bit 20) through, one empty
 *     submission, its fence, then clear and mask 0 again (as gpu_a690_init.cpp leaves it: polled).
 * Every ISPENDR word up to GICD_TYPER's line count is compared before and after, so a line other than 332 is
 * named too (other devices' lines may change in between: the log lists every new one, at most 8). */

#include "gpu_spike_state.hpp"

namespace malum::gpu_spike {

namespace {

constexpr uint32_t RBBM_INT_CLEAR_CMD = 0x0037, RBBM_INT_0_MASK = 0x0038, RBBM_INT_0_STATUS = 0x0201; /* a6xx.xml */
constexpr uint32_t kCacheFlushTs = 1u << 20;
constexpr uint32_t kGpuIntid = 332; /* GIC_SPI 300 + 32 */
constexpr uint32_t GICD_CTLR = 0x0000, GICD_TYPER = 0x0004, GICD_IGROUPR = 0x0080, GICD_ISENABLER = 0x0100,
                   GICD_ISPENDR = 0x0200, GICD_IPRIORITYR = 0x0400, GICD_ICFGR = 0x0c00, GICD_IGRPMODR = 0x0d00,
                   GICD_IROUTER = 0x6000;
constexpr uint32_t kMaxWords = 32; /* INTIDs 0..1023 */

uint32_t gicd(const Env &e, uint32_t off) { return e.rd(e.ctx, Win::Gicd, off); }
uint32_t gicd_bit(const Env &e, uint32_t base, uint32_t id) { return gicd(e, base + id / 32 * 4) >> (id % 32) & 1u; }
uint32_t gpu(const Env &e, uint32_t word) { return e.rd(e.ctx, Win::Gpu, word * 4); }
void gpu_wr(const Env &e, uint32_t word, uint32_t v) { e.wr(e.ctx, Win::Gpu, word * 4, v); }

} // namespace

int probe_irq_line(State &s) noexcept {
    const Env &e = s.e;
    const uint32_t typer = gicd(e, GICD_TYPER);
    if (typer == 0xffffffffu) {
        e.log("[Q8B-GPU] irq probe: the GIC distributor reads all ones, probe skipped\n", 0, 0);
        return kIo;
    }
    const uint32_t id = kGpuIntid, words = (typer & 0x1fu) + 1 < kMaxWords ? (typer & 0x1fu) + 1 : kMaxWords;
    e.log("[Q8B-GPU] irq probe: GICD_CTLR=0x%08x TYPER=0x%08x\n", gicd(e, GICD_CTLR), typer);
    const uint32_t cfg = gicd(e, GICD_ICFGR + id / 16 * 4) >> (id % 16 * 2) & 3u;
    const uint32_t state = gicd_bit(e, GICD_IGROUPR, id) | gicd_bit(e, GICD_IGRPMODR, id) << 1 |
                           gicd_bit(e, GICD_ISENABLER, id) << 2 | gicd_bit(e, GICD_ISPENDR, id) << 3 | cfg << 4;
    e.log("[Q8B-GPU] irq probe: INTID %u bits 0x%02x (0 group1, 1 grpmod, 2 enabled, 3 pending, 4-5 ICFGR)\n", id,
          state);
    e.log("[Q8B-GPU] irq probe: INTID %u priority 0x%02x\n", id,
          gicd(e, GICD_IPRIORITYR + id / 4 * 4) >> (id % 4 * 8) & 0xffu);
    e.log("[Q8B-GPU] irq probe: IROUTER 0x%08x%08x\n", gicd(e, GICD_IROUTER + id * 8 + 4),
          gicd(e, GICD_IROUTER + id * 8));
    if (state & 4u) {
        e.log("[Q8B-GPU] irq probe: INTID %u is enabled at the GIC: an IRQ would reach XNU unhandled, stopped\n", id, 0);
        return kOk;
    }

    gpu_wr(e, RBBM_INT_CLEAR_CMD, gpu(e, RBBM_INT_0_STATUS));
    gpu_wr(e, RBBM_INT_0_MASK, kCacheFlushTs);
    e.delay_us(e.ctx, 10);
    uint32_t before[kMaxWords];
    for (uint32_t w = 0; w < words; ++w) before[w] = gicd(e, GICD_ISPENDR + w * 4);
    e.log("[Q8B-GPU] irq probe: before the fence RBBM_INT_0_STATUS=0x%08x, INTID 332 pending %u\n",
          gpu(e, RBBM_INT_0_STATUS), before[id / 32] >> (id % 32) & 1u);

    const uint32_t seqno = s.memptrs[0] + 1;
    int rc = gpu_ring::emit_submit(s.ring, nullptr, 0, seqno, kMemptrsIova, nullptr);
    if (rc == gpu_ring::kOk && !(cp_kick(s) && wait_fence(s, seqno))) rc = kTimeout;
    if (rc != gpu_ring::kOk) {
        e.log("[Q8B-GPU] irq probe: fence %u did not pass (err %d)\n", seqno, uint32_t(rc));
    } else {
        e.log("[Q8B-GPU] irq probe: fence %u passed, RBBM_INT_0_STATUS=0x%08x\n", seqno, gpu(e, RBBM_INT_0_STATUS));
        uint32_t named = 0;
        for (uint32_t w = 0; w < words; ++w) {
            const uint32_t now = gicd(e, GICD_ISPENDR + w * 4), fresh = now & ~before[w];
            for (uint32_t b = 0; b < 32 && named < 8; ++b)
                if (fresh >> b & 1u) {
                    e.log("[Q8B-GPU] irq probe: newly pending INTID %u\n", w * 32 + b, 0);
                    ++named;
                }
        }
        const uint32_t hit = gicd_bit(e, GICD_ISPENDR, id);
        e.log(hit ? "[Q8B-GPU] irq probe: INTID %u pending after the fence: the GPU line is wired as in sc8280xp.dtsi\n"
                  : "[Q8B-GPU] irq probe: INTID %u not pending after the fence (%u other lines newly pending)\n",
              id, named);
    }
    gpu_wr(e, RBBM_INT_CLEAR_CMD, kCacheFlushTs);
    gpu_wr(e, RBBM_INT_0_MASK, 0);
    e.delay_us(e.ctx, 10);
    e.log("[Q8B-GPU] irq probe: after the clear INTID %u pending %u (a level line drops)\n", id,
          gicd_bit(e, GICD_ISPENDR, id));
    return rc == gpu_ring::kOk ? kOk : rc;
}

} // namespace malum::gpu_spike
