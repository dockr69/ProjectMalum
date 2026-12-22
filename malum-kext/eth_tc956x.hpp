#pragma once
/* The TC956x as an EthHw backend for MalumQ8BEthernet (eth_q8b). */

#include "eth_hw.hpp"

namespace malum::eth_tc956x {

/* False, after logging, when /chosen/malum-eth names no function. */
bool backend(eth::EthHw &out) noexcept;

} // namespace malum::eth_tc956x
