#pragma once
/* The Wi-Fi link as macOS sees it: an IOEthernetController (IONetworkingFamily, as eth_q8b; not IO80211), so DHCP
 * and the network settings work, and on it the user client of the root helper (malum_wifi_q8b_abi.h). No checksum
 * offload. The default route is not this driver's business: the helper ranks the service last. */
#include "mt7925_control.hpp"

namespace malum::q8b_wifi_net {

/* Attaches the interface with the card's address. `link` must stay; false leaves no interface. */
bool start(mt7925::Link &link, wlan::ScanTable &table) noexcept;
/* Polls the card until quiesce(): frames in and out, link state, loss of the access point. */
void run() noexcept;
/* Before restart or power off: leave the network and stop touching the card. */
void quiesce() noexcept;

} // namespace malum::q8b_wifi_net
