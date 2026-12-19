#pragma once
/* QEMU test backend for MalumQ8BEthernet (build_malum_kext.py --eth-crossover): two ports joined by a crossover
 * cable, so what one transmits the other receives, through the real port logic and controller. */

#include "eth_hw.hpp"
#include "eth_port.hpp"

namespace ravyn::eth_crossover {

bool backend(eth::EthHw &out) noexcept;
/* After both controllers attached and before polling starts: one frame each way through the backend, the
 * port logic and the family's input path; logs "crossover self-test: frame A->B received" per direction. */
bool self_test(const eth::EthHw &hw, eth::Port *ports) noexcept;

} // namespace ravyn::eth_crossover
