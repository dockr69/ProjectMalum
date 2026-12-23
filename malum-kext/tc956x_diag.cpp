/* TC956x eMAC snapshot (see tc956x_diag.hpp). Offsets are from the eMAC base, channel and queue 0. */
#include "tc956x_diag.hpp"
#include "tc956x_mac.hpp"

namespace malum::tc956x {
namespace {

constexpr uint32_t kOwn = 1u << 31, kFbe = 1u << 12, kTxqNotEmpty = 1u << 4, kXpcsLink = 1u << 2;
constexpr uint32_t kMmc = 0x0800, kVend2 = 31;

} // namespace

void Mac::snapshot(uint32_t phy, Diag &d) noexcept {
    d = Diag{};
    if (!running_) return;
    d.running = true;
    d.tx_head = tx_head_;
    d.tx_tail = tx_tail_;
    d.rx_head = rx_head_;
    d.rx_taken = rx_taken_;
    const uint8_t *td = desc(false, tx_tail_), *rd_ = desc(true, rx_head_);
    e_.sync(const_cast<uint8_t *>(td), 16);
    e_.sync(const_cast<uint8_t *>(rd_), 16);
    for (uint32_t i = 0; i < 16; ++i) {
        d.tx_desc[i / 4] |= uint32_t(td[i]) << (8 * (i % 4));
        d.rx_desc[i / 4] |= uint32_t(rd_[i]) << (8 * (i % 4));
    }

    const struct {
        uint32_t &to;
        uint32_t off;
    } regs[] = {
        {d.dma_mode, 0x3000},     {d.sysbus, 0x3004},       {d.dma_debug, 0x3020},    {d.ch_status, 0x3160},
        {d.tx_control, 0x3104},   {d.rx_control, 0x3108},   {d.tx_base_hi, 0x3110},   {d.tx_base, 0x3114},
        {d.tx_tail_ptr, 0x3124},  {d.tx_cur, 0x3144},       {d.tx_buf_hi, 0x3150},    {d.tx_buf, 0x3154},
        {d.rx_base_hi, 0x3118},   {d.rx_base, 0x311c},      {d.rx_tail_ptr, 0x312c},  {d.rx_cur, 0x314c},
        {d.rx_buf_hi, 0x3158},    {d.rx_buf, 0x315c},       {d.mtl_mode, 0x1000},     {d.txq_mode, 0x1100},
        {d.txq_debug, 0x1108},    {d.rxq_mode, 0x1140},     {d.rxq_debug, 0x1148},    {d.rxq_map, 0x1030},
        {d.q_int, 0x1174},        {d.tx_config, 0x0000},    {d.rx_config, 0x0004},    {d.filter, 0x0008},
        {d.rxq_ctrl0, 0x00a0},    {d.rxq_ctrl1, 0x00a4},    {d.feature0, 0x011c},     {d.feature1, 0x0120},
        {d.mmc_tx_gb, kMmc + 0x1c},    {d.mmc_tx_g, kMmc + 0x8c},       {d.mmc_tx_under, kMmc + 0x7c},
        {d.mmc_rx_gb, kMmc + 0x100},   {d.mmc_rx_bcast, kMmc + 0x118},  {d.mmc_rx_crc, kMmc + 0x128},
        {d.mmc_rx_fifo_over, kMmc + 0x190},
    };
    for (const auto &r : regs) r.to = rd(r.off);
    d.clk = e_.bar4.rd(kClkCtrl[port_]);
    d.rst = e_.bar4.rd(kRstCtrl[port_]);
    d.emac_ctl = e_.bar4.rd(kEmacCtl[port_]);
    if (d.ch_status == 0xffffffffu) return;

    d.xpcs_ctrl = xpcs_rd(kVend2, 0x0000);
    (void)xpcs_rd(kVend2, 0x0001); /* link latches low: the second read is current */
    d.xpcs_status = xpcs_rd(kVend2, 0x0001);
    d.xpcs_dig = xpcs_rd(kVend2, 0x8000);
    d.xpcs_an = xpcs_rd(kVend2, 0x8001);
    d.phy_status = mdio_read(phy, -1, 1);
    d.phy_specific = mdio_read(phy, -1, 0x11);
    d.phy_partner = mdio_read(phy, 7, 33);
    d.serdes_fifo = mdio_read(phy + 1, 1, 0x9072);
}

Verdict diag_verdict(const Diag &d) noexcept {
    if (!d.running) return Verdict::kPortDown;
    if (d.ch_status == 0xffffffffu) return Verdict::kGone;
    if (d.ch_status & kFbe) return Verdict::kBusError;
    if (d.tx_head != d.tx_tail && (d.tx_desc[3] & kOwn)) {
        if (d.tx_cur == d.tx_base + 16u * d.tx_head) return Verdict::kWriteBackUnseen;
        if (d.txq_debug & kTxqNotEmpty) return Verdict::kTxStuckInMac;
        if (d.mmc_tx_gb == 0) return Verdict::kTxNotFetched;
    }
    if (d.rx_taken) return Verdict::kWorking;
    if (d.mmc_rx_gb == 0) return d.xpcs_status & kXpcsLink ? Verdict::kNothingReceived : Verdict::kSerdesDown;
    return d.mmc_rx_crc >= d.mmc_rx_gb ? Verdict::kOnlyBadFrames : Verdict::kRxNotDelivered;
}

const char *diag_text(Verdict v) noexcept {
    switch (v) {
    case Verdict::kPortDown: return "port not running";
    case Verdict::kGone: return "function reads all ones";
    case Verdict::kBusError: return "DMA BUS ERROR: host memory access refused";
    case Verdict::kTxNotFetched: return "TX NOT FETCHED: DMA gets nothing from host memory";
    case Verdict::kTxStuckInMac: return "TX STUCK IN MAC: fetched, not sent";
    case Verdict::kWriteBackUnseen: return "WRITE-BACK UNSEEN: DMA done, memory still says OWN";
    case Verdict::kSerdesDown: return "SERDES DOWN: XPCS has no receive link";
    case Verdict::kNothingReceived: return "NOTHING RECEIVED: XPCS link up, no frame";
    case Verdict::kOnlyBadFrames: return "ONLY BAD FRAMES: CRC errors";
    case Verdict::kRxNotDelivered: return "RX NOT DELIVERED: frames counted, none in the ring";
    case Verdict::kWorking: return "receiving";
    }
    return "?";
}

bool DiagSchedule::due(bool link_up) noexcept {
    polls_ = link_up ? polls_ + 1 : 0;
    if ((polls_ != 10 && polls_ != 70) || taken_ == 4) return false;
    ++taken_;
    return true;
}

} // namespace malum::tc956x
