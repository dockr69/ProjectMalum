/* One TC956x eMAC (see tc956x_mac.hpp). Offsets below are from the eMAC base (BAR4 + 0x40000 / 0x48000). */
#include "tc956x_mac.hpp"

namespace malum::tc956x {
namespace {

/* XGMAC (dwxgmac2.h) */
constexpr uint32_t TX_CONFIG = 0x0000, RX_CONFIG = 0x0004, PACKET_FILTER = 0x0008, RXQ_CTRL0 = 0x00a0;
constexpr uint32_t MDIO_ADDR = 0x0200, MDIO_DATA = 0x0204, MDIO_C22P = 0x0220;
constexpr uint32_t ADDR0_HIGH = 0x0300, ADDR0_LOW = 0x0304;
constexpr uint32_t MTL_TXQ0_OPMODE = 0x1100, MTL_RXQ0_OPMODE = 0x1140;
constexpr uint32_t DMA_MODE = 0x3000, DMA_SYSBUS_MODE = 0x3004, TX_EDMA_CTRL = 0x3040, RX_EDMA_CTRL = 0x3044;
constexpr uint32_t CH_CONTROL = 0x3100, CH_TX_CONTROL = 0x3104, CH_RX_CONTROL = 0x3108, CH_TXDESC_HADDR = 0x3110,
                   CH_TXDESC_LADDR = 0x3114, CH_RXDESC_HADDR = 0x3118, CH_RXDESC_LADDR = 0x311c,
                   CH_TXDESC_TAIL = 0x3124, CH_RXDESC_TAIL = 0x312c, CH_TXDESC_RING_LEN = 0x3130,
                   CH_RXDESC_RING_LEN = 0x3134, CH_INT_EN = 0x3138;
constexpr uint32_t kTe = 1u << 0, kSsShift = 29, kRe = 1u << 0, kAcs = 1u << 1, kCst = 1u << 2;
constexpr uint32_t kPr = 1u << 0, kPm = 1u << 4, kHpf = 1u << 10, kAe = 1u << 31;
constexpr uint32_t kSwr = 1u << 0, kEame = 1u << 11, kUndef = 1u << 0, kPblx8 = 1u << 16, kSt = 1u << 0;
constexpr uint32_t kBlenAll = 0x7fu << 1, kEnLpi = 1u << 15; /* AXI bursts of 4..256 beats; low power requests */
constexpr uint32_t kOwrq3 = 3u << 24; /* XGMAC 3.01a erratum: at most 3 outstanding RX descriptor writes */
constexpr uint32_t kPbl = 32, kFifoBytes = 32768, kOsrLimit = 31;
constexpr uint32_t kMdioBusy = 1u << 22, kMdioSaddr = 1u << 18, kMdioRead = 3u << 16, kMdioWrite = 1u << 16;
/* descriptors (des3) */
constexpr uint32_t kOwn = 1u << 31, kCtxt = 1u << 30, kFd = 1u << 29, kLd = 1u << 28, kEs = 1u << 15;
constexpr uint32_t kRxLenMask = 0x3fffu, kTxLenMask = 0x3fffu;

/* XPCS behind its CSR viewport; PMA */
constexpr uint32_t XPCS = 0x3a00, XPCS_VIEWPORT = 0xffu << 2, PMA = 0x4000;
constexpr uint32_t kVend2 = 31, BMCR = 0x0000, DIG_CTRL1 = 0x8000, AN_CTRL = 0x8001, AN_INTR_STS = 0x8002;
constexpr uint16_t kBmcrReset = 1u << 15, kBmcrSpeed100 = 1u << 13, kBmcrAn = 1u << 12, kBmcrFull = 1u << 8,
                   kBmcrSpeed1000 = 1u << 6;
constexpr uint16_t kDig2G5 = 1u << 2, kDigMacAutoSw = 1u << 9, kAnPcsModeMask = 3u << 1, kAnSgmii = 2u << 1,
                   kAnTxConfigPhy = 1u << 3;
constexpr uint32_t kPmaCommCfg = (0xf7u << 9) | (1u << 8) | 0x04u; /* reference clock C0_REFCK -> CLK_REF_I */

/* clock (CLKCTRLn) and reset (RSTCTRLn) bits of one eMAC */
constexpr uint32_t kClkTx = 7, kClkRx = 14, kClkRmii = 15, kClk125 = 29, kClk312 = 30, kClkAll = 31;
constexpr uint32_t kRstMac = 7, kRstPma = 30, kRstXpcs = 31;
/* EMAC_CTL */
constexpr uint32_t kSpSelMask = 0xfu, kPhyInfMask = 3u << 4, kPhyInfPcs = 1u << 4, kInvSgmSigDet = 1u << 6,
                   kLpiHwClkEn = 1u << 8, kInitDone = 1u << 21;

constexpr uint32_t kTxRing = 0, kRxRing = kRingDescs * 16, kTxBufs = 4096, kRxBufs = kTxBufs + kRingDescs * kBufBytes;

struct SpeedSel {
    uint32_t mbps, sp_sel, mac_ss;
};
constexpr SpeedSel kSpeeds[] = {{2500, 4, 2}, {1000, 5, 3}, {100, 6, 4}, {10, 7, 7}};

void put32(uint8_t *p, uint32_t v) noexcept {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get32(const uint8_t *p) noexcept {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

} // namespace

void Mac::bit(uint32_t reg, uint32_t b, bool set) const noexcept {
    const uint32_t v = e_.bar4.rd(reg);
    e_.bar4.wr(reg, set ? v | (1u << b) : v & ~(1u << b));
}

uint8_t *Mac::desc(bool rx, uint32_t i) const noexcept {
    return e_.dma.va + (rx ? kRxRing : kTxRing) + 16u * i;
}

bool Mac::pma_init() noexcept {
    bit(kRstCtrl[port_], kRstPma, true);
    if (pma_with_xpcs_) bit(kRstCtrl[port_], kRstXpcs, true);
    wr(PMA + 0x01b8, 0); /* CML_GL_PM_CFG0: normal operation */
    for (uint32_t i = 0; i < 5; ++i) {
        wr(PMA + 0x1080 + 0x14 * i, 0); /* HWT_REFCK_R_EN */
        wr(PMA + 0x1090 + 0x14 * i, 0); /* HWT_REFCK_TERM_EN */
        wr(PMA + 0x1888 + 0x8 * i, kPmaCommCfg);
    }
    bit(kRstCtrl[port_], kRstPma, false);
    if (pma_with_xpcs_) bit(kRstCtrl[port_], kRstXpcs, false);
    for (uint32_t t = 0; t < 20000; ++t) { /* 1 s in 50 us steps, as Linux */
        if (e_.bar4.rd(kEmacCtl[port_]) & kInitDone) return true;
        e_.delay_us(50);
    }
    return false;
}

void Mac::trace(const char *step) const noexcept {
    /* Never while the XPCS is in reset: one read of it then and the whole function reads all ones until the next
     * power-up (board, 2026-12-23). */
    if (!e_.trace || (e_.bar4.rd(kRstCtrl[port_]) & 1u << kRstXpcs)) return;
    const uint32_t v[8] = {e_.bar4.rd(kEmacCtl[port_]),
                           e_.bar4.rd(kRstCtrl[port_]),
                           uint32_t(xpcs_rd(3, 2)) << 16 | xpcs_rd(3, 3), /* the PCS's own ID */
                           uint32_t(xpcs_rd(kVend2, 2)) << 16 | xpcs_rd(kVend2, 3),
                           uint32_t(xpcs_rd(kVend2, BMCR)) << 16 | xpcs_rd(kVend2, DIG_CTRL1),
                           rd(XPCS + XPCS_VIEWPORT),
                           rd(PMA + 0x1888),
                           rd(PMA + 0x1080)};
    e_.trace(step, port_, v);
}

/* The XPCS's blocks (MMDs): which exist, which are on, and the state of its power sequence. */
void Mac::xpcs_dump() const noexcept {
    if (!e_.trace) return;
    static constexpr struct {
        const char *name;
        uint8_t mmd;
        uint16_t reg[8];
    } kBlocks[] = {{"pma mmd1", 1, {0, 1, 2, 3, 5, 6, 7, 8}},
                   {"pcs mmd3", 3, {0, 1, 5, 6, 7, 8, 0x14, 0x20}},
                   {"pcs mmd3 vendor", 3, {0x8000, 0x8001, 0x8002, 0x8005, 0x8006, 0x8007, 0x800b, 0x8010}},
                   {"an mmd7", 7, {0, 1, 2, 3, 5, 6, 0x8000, 0x8001}},
                   {"vs mmd30", 30, {0, 1, 2, 3, 5, 6, 8, 9}},
                   {"mii mmd31", 31, {0, 1, 2, 3, 4, 0x8000, 0x8001, 0x8010}}};
    for (const auto &b : kBlocks) {
        uint32_t v[8];
        for (uint32_t i = 0; i < 8; ++i) v[i] = uint32_t(b.reg[i]) << 16 | xpcs_rd(b.mmd, b.reg[i]);
        e_.trace(b.name, port_, v);
    }
}

bool Mac::xpcs_alive() const noexcept {
    xpcs_wr(kVend2, DIG_CTRL1, xpcs_rd(kVend2, DIG_CTRL1) | kDig2G5);
    return xpcs_rd(kVend2, DIG_CTRL1) & kDig2G5;
}

bool Mac::serdes_start() noexcept {
    pma_with_xpcs_ = false; /* Linux: the XPCS leaves reset once the PMA is ready */
    bool ready = pma_init();
    bit(kRstCtrl[port_], kRstXpcs, false);
    trace("XPCS released");
    if (e_.bar4.rd(kEmacCtl[port_]) == 0xffffffffu) return false; /* the function is gone: touch nothing more */
    if (ready && xpcs_alive()) return true;
    xpcs_dump();
    /* The vendor's driver selects the PCS type (MMD 3 CTRL2 = 1, 10GBASE-X family) before anything SGMII. */
    xpcs_wr(3, 7, (xpcs_rd(3, 7) & ~0xfu) | 1u);
    trace("PCS type 1");
    if (ready && xpcs_alive()) return true;
    xpcs_dump();

    pma_with_xpcs_ = true; /* the vendor's driver: both together, then wait */
    ready = pma_init();
    trace("both released");
    if (ready && xpcs_alive()) return true;

    for (uint32_t b = 24; b <= 26; ++b) bit(kClkCtrl[0], b, true); /* PLL, SGMII, REFCLKO: off in both drivers */
    bit(kClkCtrl[port_], kClk125, true);
    bit(kClkCtrl[port_], kClk312, true);
    ready = pma_init();
    trace("all clocks on");
    return ready; /* a dead XPCS shows in the diagnostic; the PHY's MDIO works without it */
}

uint16_t Mac::xpcs_rd(uint32_t mmd, uint32_t reg) const noexcept {
    const uint32_t csr = mmd << 16 | reg;
    wr(XPCS + XPCS_VIEWPORT, csr >> 8);
    return static_cast<uint16_t>(rd(XPCS + ((csr & 0xffu) << 2)));
}

void Mac::xpcs_wr(uint32_t mmd, uint32_t reg, uint16_t v) const noexcept {
    const uint32_t csr = mmd << 16 | reg;
    wr(XPCS + XPCS_VIEWPORT, csr >> 8);
    wr(XPCS + ((csr & 0xffu) << 2), v);
}

bool Mac::xpcs_reset() noexcept {
    xpcs_wr(kVend2, BMCR, kBmcrReset);
    for (uint32_t t = 0; t < 12; ++t) { /* 600 ms in 50 ms steps, as Linux */
        e_.delay_us(50000);
        if (!(xpcs_rd(kVend2, BMCR) & kBmcrReset)) return true;
    }
    return false;
}

bool Mac::set_speed(uint32_t mbps) noexcept {
    const SpeedSel *s = nullptr;
    for (const SpeedSel &c : kSpeeds)
        if (c.mbps == mbps) s = &c;
    if (!s) return false;
    const uint32_t ctl = e_.bar4.rd(kEmacCtl[port_]) & ~(kSpSelMask | kPhyInfMask | kInvSgmSigDet);
    e_.bar4.wr(kEmacCtl[port_], ctl | s->sp_sel | kPhyInfPcs | kLpiHwClkEn);
    const bool ok = pma_init() && xpcs_and_mac_speed(mbps, s->mac_ss);
    trace("speed set");
    return ok;
}

bool Mac::xpcs_and_mac_speed(uint32_t mbps, uint32_t mac_ss) noexcept {
    const bool x2500 = mbps == 2500;
    if (speed_ == 0 || x2500 != xpcs_2500_) {
        if (!xpcs_reset()) return false;
        xpcs_2500_ = x2500;
    }
    const uint16_t dig = xpcs_rd(kVend2, DIG_CTRL1) & ~(kDig2G5 | kDigMacAutoSw);
    if (x2500) { /* 2500BASE-X: no autonegotiation */
        xpcs_wr(kVend2, DIG_CTRL1, dig | kDig2G5);
        const uint16_t bmcr = xpcs_rd(kVend2, BMCR) & ~(kBmcrAn | kBmcrSpeed100);
        xpcs_wr(kVend2, BMCR, bmcr | kBmcrSpeed1000);
    } else { /* SGMII, MAC side, speed taken from the PHY (out of band) */
        xpcs_wr(kVend2, BMCR, xpcs_rd(kVend2, BMCR) & ~kBmcrAn);
        xpcs_wr(kVend2, AN_CTRL, (xpcs_rd(kVend2, AN_CTRL) & ~(kAnPcsModeMask | kAnTxConfigPhy)) | kAnSgmii);
        xpcs_wr(kVend2, DIG_CTRL1, dig);
        xpcs_wr(kVend2, AN_INTR_STS, 0);
        /* AN stays enabled at a fixed speed: without it this XPCS sends nothing at 1000 and below (Linux) */
        xpcs_wr(kVend2, BMCR,
                (mbps == 1000 ? kBmcrSpeed1000 : mbps == 100 ? kBmcrSpeed100 : 0) | kBmcrFull | kBmcrAn);
    }
    wr(TX_CONFIG, (rd(TX_CONFIG) & ~(7u << kSsShift)) | mac_ss << kSsShift);
    speed_ = mbps;
    return true;
}

void Mac::arm_rx(uint32_t i) noexcept {
    uint8_t *d = desc(true, i);
    const uint64_t buf = bus(kRxBufs + i * kBufBytes);
    put32(d, static_cast<uint32_t>(buf));
    put32(d + 4, static_cast<uint32_t>(buf >> 32));
    put32(d + 8, 0);
    put32(d + 12, kOwn);
    e_.sync(d, 16);
    wr(CH_RXDESC_TAIL, static_cast<uint32_t>(bus(kRxRing + 16u * (i + 1)))); /* one past the last armed */
}

bool Mac::init(const Env &e, uint32_t port, const uint8_t mac[6]) noexcept {
    if (port > 1 || !common_ready() || !e.dma.va || e.dma.bytes < kMacDmaBytes ||
        e.dma.pa + e.dma.bytes > (1ull << 36))
        return false;
    e_ = e;
    port_ = port;
    base_ = kMacBase[port];
    speed_ = 0;
    tx_head_ = tx_tail_ = rx_head_ = rx_dropped_ = rx_taken_ = 0;
    rx_skip_ = false;

    /* from reset, in dwmac-tc956x's order */
    const uint32_t clk = kClkCtrl[port], rst = kRstCtrl[port];
    bit(clk, kClk125, false);
    bit(clk, kClk312, false);
    static constexpr uint32_t kResets[] = {kRstMac, kRstPma, kRstXpcs}, kClocks[] = {kClkTx, kClkRx, kClkAll};
    for (uint32_t b : kResets) bit(rst, b, true);
    for (uint32_t b : kClocks) bit(clk, b, false);
    if (port == 1) bit(clk, kClkRmii, false);
    for (uint32_t b : kClocks) bit(clk, b, true);
    if (port == 1) bit(clk, kClkRmii, true);
    const uint32_t ctl = e_.bar4.rd(kEmacCtl[port]) & ~(kSpSelMask | kPhyInfMask | kInvSgmSigDet);
    e_.bar4.wr(kEmacCtl[port], ctl | 4u | kPhyInfPcs | kLpiHwClkEn);
    bit(rst, kRstMac, false);
    if (!serdes_start()) return false;

    wr(DMA_MODE, rd(DMA_MODE) | kSwr);
    bool reset = false;
    for (uint32_t t = 0; t < 1000 && !reset; ++t) { /* 100 ms */
        reset = !(rd(DMA_MODE) & kSwr);
        if (!reset) e_.delay_us(100);
    }
    if (!reset) return false;
    /* 36-bit addresses (EAME) and the AXI master as dwmac-tc956x sets it: every burst length allowed. Without the
     * lengths the reset value decides whether the DMA may issue a burst at all. */
    wr(DMA_SYSBUS_MODE,
       rd(DMA_SYSBUS_MODE) | kEame | kOsrLimit << 24 | kOsrLimit << 16 | kBlenAll | kEnLpi | kUndef);
    wr(TX_EDMA_CTRL, 0x3fffffffu);
    wr(RX_EDMA_CTRL, 0x3fffffffu);
    wr(CH_CONTROL, rd(CH_CONTROL) | kPblx8);
    wr(CH_INT_EN, 0); /* polled */
    wr(CH_TX_CONTROL, kPbl << 16);
    wr(CH_RX_CONTROL, kPbl << 16 | kBufBytes << 1);

    for (uint32_t i = 0; i < kRxBufs; ++i) e_.dma.va[i] = 0;
    e_.sync(e_.dma.va, kRxBufs);
    const uint64_t txr = bus(kTxRing), rxr = bus(kRxRing);
    wr(CH_TXDESC_HADDR, static_cast<uint32_t>(txr >> 32));
    wr(CH_TXDESC_LADDR, static_cast<uint32_t>(txr));
    wr(CH_RXDESC_HADDR, static_cast<uint32_t>(rxr >> 32));
    wr(CH_RXDESC_LADDR, static_cast<uint32_t>(rxr));
    wr(CH_TXDESC_RING_LEN, kRingDescs - 1);
    wr(CH_RXDESC_RING_LEN, (kRingDescs - 1) | kOwrq3);
    wr(CH_TXDESC_TAIL, static_cast<uint32_t>(txr));
    for (uint32_t i = 0; i < kRingDescs; ++i) arm_rx(i);

    constexpr uint32_t kQs = (kFifoBytes / 256 - 1) << 16;
    wr(MTL_TXQ0_OPMODE, kQs | 2u << 2 | 1u << 1); /* TQS, TXQEN enabled, TSF store and forward */
    wr(MTL_RXQ0_OPMODE, kQs | 1u << 5);           /* RQS, RSF store and forward */
    wr(RXQ_CTRL0, (rd(RXQ_CTRL0) & ~3u) | 2u);    /* queue 0 enabled (generic/DCB) */

    wr(ADDR0_HIGH, kAe | uint32_t(mac[5]) << 8 | mac[4]);
    wr(ADDR0_LOW, uint32_t(mac[3]) << 24 | uint32_t(mac[2]) << 16 | uint32_t(mac[1]) << 8 | mac[0]);
    wr(RX_CONFIG, rd(RX_CONFIG) | kAcs | kCst); /* the MAC strips pad and FCS */
    wr(PACKET_FILTER, kHpf);
    if (!xpcs_and_mac_speed(2500, kSpeeds[0].mac_ss)) return false; /* EMAC_CTL and PMA are at 2500 already */

    wr(CH_TX_CONTROL, rd(CH_TX_CONTROL) | kSt);
    wr(TX_CONFIG, rd(TX_CONFIG) | kTe);
    wr(CH_RX_CONTROL, rd(CH_RX_CONTROL) | kSt);
    wr(RX_CONFIG, rd(RX_CONFIG) | kRe);
    running_ = true;
    return true;
}

void Mac::stop() noexcept {
    if (!running_) return;
    running_ = false;
    wr(CH_TX_CONTROL, rd(CH_TX_CONTROL) & ~kSt);
    wr(TX_CONFIG, rd(TX_CONFIG) & ~kTe);
    wr(RX_CONFIG, rd(RX_CONFIG) & ~kRe);
    wr(CH_RX_CONTROL, rd(CH_RX_CONTROL) & ~kSt);
}

int Mac::tx(const uint8_t *frame, uint32_t len) noexcept {
    const uint32_t next = (tx_head_ + 1) % kRingDescs;
    if (len == 0 || len > kMaxFrame || next == tx_tail_) return -1;
    uint8_t *buf = e_.dma.va + kTxBufs + tx_head_ * kBufBytes;
    for (uint32_t i = 0; i < len; ++i) buf[i] = frame[i];
    e_.sync(buf, len);
    uint8_t *d = desc(false, tx_head_);
    const uint64_t b = bus(kTxBufs + tx_head_ * kBufBytes);
    put32(d, static_cast<uint32_t>(b));
    put32(d + 4, static_cast<uint32_t>(b >> 32));
    put32(d + 8, len & kTxLenMask);
    put32(d + 12, kOwn | kFd | kLd | (len & kTxLenMask));
    e_.sync(d, 16);
    tx_head_ = next;
    wr(CH_TXDESC_TAIL, static_cast<uint32_t>(bus(kTxRing + 16u * tx_head_)));
    return 0;
}

uint32_t Mac::reclaim_tx() noexcept {
    uint32_t n = 0;
    while (tx_tail_ != tx_head_) {
        uint8_t *d = desc(false, tx_tail_);
        e_.sync(d, 16);
        if (get32(d + 12) & kOwn) break;
        tx_tail_ = (tx_tail_ + 1) % kRingDescs;
        ++n;
    }
    return n;
}

uint32_t Mac::rx_poll(void (*deliver)(void *, const uint8_t *, uint32_t), void *arg, uint32_t budget) noexcept {
    uint32_t delivered = 0;
    for (uint32_t seen = 0; seen < kRingDescs && delivered < budget; ++seen) {
        const uint32_t i = rx_head_;
        uint8_t *d = desc(true, i);
        e_.sync(d, 16);
        const uint32_t s = get32(d + 12);
        if (s & kOwn) break;
        const uint32_t len = s & kRxLenMask;
        if (s & kCtxt) {
        } else if (!(s & kLd)) { /* part of a frame larger than one buffer */
            if (!rx_skip_) ++rx_dropped_;
            rx_skip_ = true;
        } else if (rx_skip_) {
            rx_skip_ = false;
        } else if ((s & kEs) || !(s & kFd) || len == 0 || len > kBufBytes) {
            ++rx_dropped_;
        } else {
            uint8_t *buf = e_.dma.va + kRxBufs + i * kBufBytes;
            e_.sync(buf, len);
            deliver(arg, buf, len);
            ++delivered;
        }
        arm_rx(i);
        ++rx_taken_;
        rx_head_ = (i + 1) % kRingDescs;
    }
    return delivered;
}

void Mac::set_filter(bool promisc, bool allmulti, uint32_t mc_count) noexcept {
    wr(PACKET_FILTER, kHpf | (promisc ? kPr : 0) | (allmulti || mc_count ? kPm : 0));
}

bool Mac::mdio_idle() noexcept {
    for (uint32_t t = 0; t < 100; ++t) { /* 10 ms */
        if (!(rd(MDIO_DATA) & kMdioBusy)) return true;
        e_.delay_us(100);
    }
    return false;
}

int Mac::mdio_read(uint32_t phy, int dev, uint32_t reg) noexcept {
    if (phy > 31 || dev > 31 || !mdio_idle()) return -1;
    uint32_t addr = phy << 16;
    if (dev < 0) {
        wr(MDIO_C22P, 1u << phy); /* XGMAC >= 2.20: any address may be clause 22 */
        addr |= reg & 0x1fu;
    } else {
        wr(MDIO_C22P, rd(MDIO_C22P) & ~(1u << phy));
        addr |= (reg & 0xffffu) | uint32_t(dev) << 21;
    }
    wr(MDIO_ADDR, addr);
    wr(MDIO_DATA, kMdioBusy | kMdioRead); /* CSR clock range 0 */
    if (!mdio_idle()) return -1;
    return static_cast<int>(rd(MDIO_DATA) & 0xffffu);
}

bool Mac::mdio_write(uint32_t phy, int dev, uint32_t reg, uint16_t v) noexcept {
    if (phy > 31 || dev > 31 || !mdio_idle()) return false;
    uint32_t addr = phy << 16, cmd = kMdioBusy | kMdioWrite | v;
    if (dev < 0) {
        wr(MDIO_C22P, 1u << phy);
        addr |= reg & 0x1fu;
        cmd |= kMdioSaddr;
    } else {
        wr(MDIO_C22P, rd(MDIO_C22P) & ~(1u << phy));
        addr |= (reg & 0xffffu) | uint32_t(dev) << 21;
    }
    wr(MDIO_ADDR, addr);
    wr(MDIO_DATA, cmd);
    return mdio_idle();
}

} // namespace malum::tc956x
