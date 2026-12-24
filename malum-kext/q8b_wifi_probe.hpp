#pragma once
/* First contact with the MT7925 Wi-Fi card (boot-arg malum_wifi_probe=1: PCI IDs, link, chip ID and revision;
 * =2: the driver-own handshake first, as Linux does before it reads the ID). No firmware, no DMA. */
namespace malum::q8b_wifi_probe {
void run_if_requested() noexcept;
}
