#pragma once
/* Halt/restart quiesce for the Q8B (shutdown_q8b.cpp): stops the DMA masters and sends the NVMe its shutdown
 * notification before XNU's PSCI SYSTEM_OFF / SYSTEM_RESET, as shutdown_pi5 does on the Pi 5. */

namespace malum::shutdown_q8b {

/* Publishes MalumQ8BQuiesce under IOResources with an IOPlatformHaltRestartAction priority. Boot-arg
 * malum_quiesce: 1 (default) on, 0 off, 2 on and also run the quiesce once right away (QEMU test: there is no
 * userland to shut down). */
bool register_quiesce() noexcept;

/* The quiesce itself, once per boot (later calls return at once): the thermal guard's power-off calls it too. */
void quiesce_all(const char *why) noexcept;

} // namespace malum::shutdown_q8b
