#pragma once
/* MalumQ8BEthernet: one IOEthernetController per TC956x eMAC that came up, polled every millisecond. */

#include "eth_hw.hpp"

namespace malum::eth_q8b {

bool register_classes() noexcept;
/* Brings the ports up and creates their controllers on a thread of its own; true once that thread runs. */
bool start(const eth::EthHw &hw) noexcept;
/* Before power goes away (shutdown_q8b): stops polling and each live port's DMA and MAC, under its TX lock. */
void quiesce() noexcept;

} // namespace malum::eth_q8b
