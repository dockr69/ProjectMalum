/* Compile-time checks of malum-kext/q8b_pcie_state.hpp. */
#include "q8b_pcie_state.hpp"
using namespace malum::q8b_pcie;

static_assert(controller_of(0x510000000) == &kControllers[0]);  /* the SSD's BAR0 */
static_assert(controller_of(0x490500000) == &kControllers[1]);  /* the TC956x */
static_assert(controller_of(0x410500000) == &kControllers[2]);  /* pcie4, domain 6: the MT7925 */
static_assert(controller_of(0x420000000) == &kControllers[2]);  /* its prefetchable window */
static_assert(controller_of(0x40000000) == nullptr);            /* the bus address that stopped the board */
static_assert(controller_of(0x540000000) == nullptr && controller_of(0x4ffffffff) == nullptr);
static_assert(power_problems(0x80000000, 1, 1, 1, 1) == 0);
static_assert(power_problems(0, 1, 1, 1, 1) == 1);
static_assert(power_problems(0x80000000, 0x80000000, 1, 1, 1) == 2);
static_assert(power_problems(0x80000000, 1, 0x80000000, 1, 1) == 4);
static_assert(power_problems(0x80000000, 1, 1, 0x80000000, 1) == 8);
static_assert(power_problems(0x80000000, 1, 1, 1, 0x80000000) == 16);
static_assert(link_up(0x20430000) && !link_up(0x00430000) && !link_up(0xffffffff));
static_assert(command_with_bus_master(0x00100007) == 0);
static_assert(command_with_bus_master(0x20100003) == 0x7); /* the board; no status bit is cleared */
static_assert(config_address(kControllers[1], kEthernetPath[1]) == 0x480218000); /* 02:03.0 */
static_assert(config_address(kControllers[1], kEthernetPath[3]) == 0x480301000); /* 03:00.1 */

static_assert(pcie4_bus_address(0x410500000) == 0x40500000); /* memory window: bus 0x40000000 */
static_assert(pcie4_bus_address(0x420100000) == 0x420100000); /* prefetchable window: identical */
static_assert(config_address(kControllers[2], kWifi) == 0x400100000);

int main() { return 0; }
