#pragma once
/* First contact with the MT7925 Wi-Fi card (boot-arg malum_wifi_probe=1: PCI IDs, link, chip ID and revision;
 * =2: the driver-own handshake first, as Linux does before it reads the ID). Each further level adds one stage:
 * =3 WFSYS reset, =4 DMA rings, =5 the first MCU command, =6 ROM patch, =7 RAM code and firmware start,
 * =8 capabilities (MAC address, streams, bands). DMA is stopped again before the probe returns. */
namespace malum::q8b_wifi_probe {
void run_if_requested() noexcept;
}
