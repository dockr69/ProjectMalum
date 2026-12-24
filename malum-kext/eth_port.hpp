#pragma once
/* One Ethernet port's logic between the hardware backend and the network family: bring-up with a stable
 * address, the pull-model output loop, the 1 ms poll (TX completions, RX, link every 500 ms). */

#include "eth_hw.hpp"

namespace malum::eth {

inline constexpr uint32_t kRxBudget = 64, kLinkPollTicks = 500;
inline constexpr uint32_t kRxRounds = 8; /* batches of kRxBudget frames one poll takes at most */
inline constexpr int kOutputDone = 0, kOutputNoResources = 1;

class Port {
public:
    bool bring_up(const EthHw &hw, const Family &fam, uint32_t port, const uint8_t *serial, size_t n) noexcept;
    int output() noexcept; /* outputStart: kOutputNoResources stalls the family until signal */
    void poll() noexcept;
    void set_filter(bool promisc, bool allmulti, uint32_t mc_count) noexcept;
    const uint8_t *mac() const noexcept { return mac_; }
    Link link() const noexcept { return link_; }
    uint32_t tx_errors() const noexcept { return tx_errors_; }
    uint32_t rx_dropped() const noexcept { return rx_dropped_; }
    bool up() const noexcept { return up_; }

private:
    static void deliver(void *self, const uint8_t *frame, uint32_t len) noexcept;
    EthHw hw_{};
    Family fam_{};
    uint32_t port_ = 0, ticks_ = 0, tx_errors_ = 0, rx_dropped_ = 0;
    Link link_{};
    uint8_t mac_[6]{};
    bool up_ = false;
    volatile bool stalled_ = false;
    uint8_t frame_[kMaxFrame + 1]{};
};

/* Ports in order; port 1 only after port 0 came up (function 0 does the chip's common bring-up). Returns the
 * mask of ports that came up. */
uint32_t bring_up_all(const EthHw &hw, const Family &fam, Port *ports, const uint8_t *serial, size_t n) noexcept;

/* Stable locally administered unicast address from the board serial, distinct per port (and from USB's). */
void derive_mac(const uint8_t *serial, size_t n, uint32_t port, uint8_t out[6]) noexcept;

} // namespace malum::eth
