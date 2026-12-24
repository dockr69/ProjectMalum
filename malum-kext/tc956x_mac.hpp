#pragma once
/* One TC956x eMAC: XGMAC 3.01 core, its XPCS (SGMII / 2500BASE-X) and PMA, DMA channel 0, and the MDIO bus to
 * its PHY. Polled, one TX and one RX ring. Register facts: docs/research/2026-12-18-q8b-tc956x-ethernet.md
 * (Linux dwxgmac2, stmmac_mdio, pcs-xpcs, dwmac-tc956x; facts only). Not board-verified. */

#include "tc956x_diag.hpp"
#include "tc956x_hw.hpp"

namespace malum::tc956x {

/* Polled every millisecond, later under load: at 2.5 Gb/s up to 204 full frames arrive in one, and what the ring
 * cannot hold is lost (64 descriptors gave 148 Mb/s of TCP on a 2.5 Gb/s link). */
inline constexpr uint32_t kRingDescs = 512, kBufBytes = 2048;
inline constexpr uint32_t kRingBytes = 2 * kRingDescs * 16;
/* TX ring, RX ring, then the TX and RX buffers; Env::dma for one Mac must be at least this large. */
inline constexpr uint32_t kMacDmaBytes = kRingBytes + 2 * kRingDescs * kBufBytes;
inline constexpr uint32_t kMaxFrame = 1518; /* without FCS; the MAC strips it */

class Mac {
public:
    /* Needs common_init() to have succeeded (function 1 waits for function 0). Brings the eMAC out of reset at
     * 2500 Mb/s with the rings armed and TX/RX running; false (nothing started) on a timeout, a DMA area that
     * is too small or outside the 2^36 TAMAP window, or a port other than 0/1. */
    bool init(const Env &e, uint32_t port, const uint8_t mac[6]) noexcept;
    /* 2500 (2500BASE-X) or 1000/100/10 (SGMII, out-of-band): EMAC_CTL, PMA re-init, XPCS, MAC speed. */
    bool set_speed(uint32_t mbps) noexcept;
    /* Copies the frame into the next TX buffer; 0, or -1 when the ring is full or len is out of range. */
    int tx(const uint8_t *frame, uint32_t len) noexcept;
    /* Frees descriptors the DMA has finished; returns how many. */
    uint32_t reclaim_tx() noexcept;
    /* Hands up to `budget` received frames to deliver (data valid only during the call) and re-arms their
     * descriptors; frames with errors or spanning descriptors are dropped. Returns frames delivered. */
    uint32_t rx_poll(void (*deliver)(void *arg, const uint8_t *frame, uint32_t len), void *arg,
                     uint32_t budget) noexcept;
    /* The hash filter is not used: any multicast address or allmulti passes all multicast (a superset; the
     * stack filters the rest). */
    void set_filter(bool promisc, bool allmulti, uint32_t mc_count) noexcept;
    /* Before power goes away: TX DMA, transmitter, receiver, RX DMA off, in that order. A port init() never
     * started is not touched; a second call does nothing. */
    void stop() noexcept;
    /* dev < 0: clause 22; else clause 45 MMD dev. -1 on a timeout. */
    int mdio_read(uint32_t phy, int dev, uint32_t reg) noexcept;
    bool mdio_write(uint32_t phy, int dev, uint32_t reg, uint16_t v) noexcept;
    /* The port's state for the log (tc956x_diag.hpp); nothing is read on a port that is not running. */
    void snapshot(uint32_t phy, Diag &d) noexcept;
    /* TX descriptors free for tx(); one stays empty so a full ring differs from an empty one */
    uint32_t tx_room() const noexcept { return (tx_tail_ + kRingDescs - tx_head_ - 1) % kRingDescs; }
    uint32_t speed() const noexcept { return speed_; }
    uint32_t rx_dropped() const noexcept { return rx_dropped_; }

private:
    uint32_t rd(uint32_t off) const noexcept { return e_.bar4.rd(base_ + off); }
    void wr(uint32_t off, uint32_t v) const noexcept { e_.bar4.wr(base_ + off, v); }
    void bit(uint32_t reg, uint32_t b, bool set) const noexcept;
    bool pma_init() noexcept;
    /* PMA, then XPCS out of reset, in the first of three ways after which the XPCS keeps what is written to it. */
    bool serdes_start() noexcept;
    bool xpcs_alive() const noexcept;
    void xpcs_type() const noexcept;
    void trace(const char *step) const noexcept;
    void xpcs_dump() const noexcept;
    bool xpcs_and_mac_speed(uint32_t mbps, uint32_t mac_ss) noexcept;
    bool xpcs_reset() noexcept;
    uint16_t xpcs_rd(uint32_t mmd, uint32_t reg) const noexcept;
    void xpcs_wr(uint32_t mmd, uint32_t reg, uint16_t v) const noexcept;
    bool mdio_idle() noexcept;
    uint8_t *desc(bool rx, uint32_t i) const noexcept;
    uint64_t bus(uint32_t off) const noexcept { return e_.dma.pa + off + kAxiPcieOffset; }
    void arm_rx(uint32_t i) noexcept;

    Env e_{};
    uint32_t port_ = 0, base_ = 0, speed_ = 0;
    uint32_t tx_head_ = 0, tx_tail_ = 0, rx_head_ = 0, rx_dropped_ = 0, rx_taken_ = 0;
    bool xpcs_2500_ = false, rx_skip_ = false, running_ = false;
};

} // namespace malum::tc956x
