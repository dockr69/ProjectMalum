#pragma once
/* A snapshot of one TC956x eMAC for the log: where a frame gets stuck between the ring in memory and the cable.
 * Reads only registers that Linux's register dump also reads on a running port (dwxgmac2: 0x0000-0x18f4 and
 * 0x3000-0x38fc), the XPCS and the PHY's status, and none that a read clears except the latched link bits.
 * Meaning of the debug fields: Linux dwxgmac2.h, mmc_core.c and amd/xgbe/xgbe-common.h (facts only). */

#include <stdint.h>

namespace malum::tc956x {

struct Diag {
    bool running;
    /* software's ring positions and the descriptors there, as memory has them now */
    uint32_t tx_head, tx_tail, rx_head, rx_taken, tx_desc[4], rx_desc[4];
    /* DMA */
    uint32_t dma_mode, sysbus, dma_debug, ch_status, tx_control, rx_control;
    uint32_t tx_base_hi, tx_base, tx_tail_ptr, tx_cur, tx_buf_hi, tx_buf;
    uint32_t rx_base_hi, rx_base, rx_tail_ptr, rx_cur, rx_buf_hi, rx_buf;
    /* MTL */
    uint32_t mtl_mode, txq_mode, txq_debug, rxq_mode, rxq_debug, rxq_map, q_int;
    /* MAC */
    uint32_t tx_config, rx_config, filter, rxq_ctrl0, rxq_ctrl1, feature0, feature1;
    uint32_t mmc_tx_gb, mmc_tx_g, mmc_tx_under, mmc_rx_gb, mmc_rx_bcast, mmc_rx_crc, mmc_rx_fifo_over;
    /* chip */
    uint32_t clk, rst, emac_ctl;
    /* XPCS, PHY (-1: MDIO failed) */
    uint16_t xpcs_ctrl, xpcs_status, xpcs_dig, xpcs_an;
    int phy_status, phy_specific, phy_partner, serdes_fifo;
};

enum class Verdict : uint32_t {
    kPortDown,        /* never brought up: nothing was read */
    kGone,            /* reads all ones: the function left the bus */
    kBusError,        /* fatal bus error: a DMA access to host memory was refused */
    kTxNotFetched,    /* frames queued, none in the FIFO, none sent: the DMA gets no descriptor or data */
    kTxStuckInMac,    /* frames in the FIFO, none sent: MAC, XPCS or PMA clock */
    kWriteBackUnseen, /* the DMA is through the ring but memory still says OWN: coherency or posted writes */
    kSerdesDown,      /* TX runs; the XPCS has no receive link: SerDes, polarity, PHY host side */
    kNothingReceived, /* TX runs, XPCS link up, no frame counted at all */
    kOnlyBadFrames,   /* every received frame has a CRC error: SerDes rate or polarity */
    kRxNotDelivered,  /* good frames counted, none reached the ring: filter, MTL queue or RX DMA */
    kWorking,
};

Verdict diag_verdict(const Diag &d) noexcept;
const char *diag_text(Verdict v) noexcept;

/* When to take one: at the 10th and 70th link poll with the link up (500 ms each), four at most per boot. */
class DiagSchedule {
public:
    bool due(bool link_up) noexcept;

private:
    uint32_t polls_ = 0, taken_ = 0;
};

} // namespace malum::tc956x
