/* TC956x function 0: the resources both MACs share (clocks, resets, TAMAP, MSIGEN, PHY resets). */
#include "tc956x_hw.hpp"

namespace ravyn::tc956x {
namespace {

bool g_ready;
uint32_t g_revision;
Tamap g_prior;

void update(const Mmio &m, uint32_t off, uint32_t bit, bool set) noexcept {
    const uint32_t v = m.rd(off);
    m.wr(off, set ? v | (1u << bit) : v & ~(1u << bit));
}

void tamap_write(const Mmio &bar0, uint32_t entry, const Tamap &t) noexcept {
    const uint32_t base = kTamap + entry * kTamapStride;
    bar0.wr(base + kTamapSrcHi, t.src_hi);
    bar0.wr(base + kTamapTrslLo, t.trsl_lo);
    bar0.wr(base + kTamapTrslHi, t.trsl_hi);
    bar0.wr(base + kTamapTrslParam, t.trsl_param);
    bar0.wr(base + kTamapSrcLo, t.src_lo); /* last: ATR_IMPL enables the entry */
}

} // namespace

bool common_init(const Env &e) noexcept {
    g_ready = false;
    const uint32_t ncid = e.bar4.rd(kNcid);
    if (ncid == 0xffffffffu) return false;
    g_revision = ncid & 0xffu;

    static constexpr uint32_t kHeld[] = {kBitMcu, kBitMcu1, kBitIntc, kBitUart0};
    static constexpr uint32_t kStopped[] = {kBitMcu, kBitSram, kBitPll, kBitSgmii, kBitRefclko, kBitIntc, kBitUart0};
    for (uint32_t bit : kHeld) update(e.bar4, kRstCtrl[0], bit, true);
    for (uint32_t bit : kStopped) update(e.bar4, kClkCtrl[0], bit, false);
    update(e.bar4, kRstCtrl[0], kBitMsigen, true);
    update(e.bar4, kClkCtrl[0], kBitMsigen, false);

    const uint32_t base = kTamap;
    g_prior = {e.bar0.rd(base + kTamapSrcLo), e.bar0.rd(base + kTamapSrcHi), e.bar0.rd(base + kTamapTrslLo),
               e.bar0.rd(base + kTamapTrslHi), e.bar0.rd(base + kTamapTrslParam)};
    for (uint32_t entry = 1; entry < 4; ++entry) tamap_write(e.bar0, entry, Tamap{});
    tamap_write(e.bar0, 0,
                Tamap{static_cast<uint32_t>(kAxiPcieOffset) | kTamapAtrSize << 1 | kTamapAtrImpl,
                      static_cast<uint32_t>(kAxiPcieOffset >> 32), 0, 0, 0});

    update(e.bar4, kClkCtrl[0], kBitMsigen, true);
    update(e.bar4, kRstCtrl[0], kBitMsigen, false);
    e.bar4.wr(kMsigen[0] + kMsiOutEn, 0);
    e.bar4.wr(kMsigen[1] + kMsiOutEn, 0);

    /* drive low before switching to output, so the PHYs never see a high pulse first */
    e.bar4.wr(kGpioOut0, e.bar4.rd(kGpioOut0) & ~kPhyResetGpios);
    e.bar4.wr(kGpioEn0, e.bar4.rd(kGpioEn0) & ~kPhyResetGpios);
    e.delay_us(kPhyResetAssertUs);
    e.bar4.wr(kGpioOut0, e.bar4.rd(kGpioOut0) | kPhyResetGpios);
    e.delay_us(kPhyResetDeassertUs);

    g_ready = true;
    return true;
}

bool common_ready() noexcept {
    return g_ready;
}

uint32_t common_revision() noexcept {
    return g_revision;
}

Tamap common_prior_tamap() noexcept {
    return g_prior;
}

} // namespace ravyn::tc956x
