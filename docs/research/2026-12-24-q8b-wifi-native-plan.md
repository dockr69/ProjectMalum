# Q8B Wi-Fi in the menu bar: what the MT7925 needs for IO80211 (2026-12-24)

Goal: networks, password and state in macOS's own Wi-Fi menu and System Settings, without `malum-wifid`. This
replaces the recommendation "A first, B later" of `2026-12-24-q8b-wifi-dma-and-macos.md`: A works.

## Shown on the board (2026-12-24)

`malum_q8b_wifi=1` with the helper: 31 to 40 networks on 2.4, 5 and 6 GHz; WPA2 join, DHCP; 600 of 600 pings over
five minutes, 3.4 ms on average, no frame dropped. The firmware sent two beacon loss events in that time without
the link being gone, so they stay a counter. About 19 Mbit/s down and 16 up with legacy rates.

## What the Pi 5's driver gives us (read from the source)

- `wifi_native_registry.cpp` (the IO80211 controller, station, Skywalk queues and their requests) never calls the
  radio. It leaves requests in `StationEndpoint` (flags and copies under its lock) and wakes a worker.
- For WPA2, macOS hands the driver the PMK with the join request. `Wpa2Supplicant` (`wifi_native_wpa2.*`) then runs
  the 4-way and group handshakes on Ethernet frames, and depends on no chip. So the password stays out of the kext,
  and the helper's key derivation is not needed.
- `service_pending_eapol` is a template over the link: `send_data`, `set_ccmp_key`, `authorize`.
- Bound to the CYW43455: `wifi_native_boot.cpp` (the worker), `wifi_native_wcl_join.cpp`, the scan and join workers,
  `wifi_native_sae_join.cpp`, and the types `ControlLink`, `ScanBss`, `StationBss`, which these headers share.

## Plan

One worker of our own takes the place of `wifi_native_boot.cpp`, over `mt7925_radio` and `mt7925_link`. The Pi's
files stay as they are; where a header must be shared, its output for the Pi stays byte for byte the same.

| Step | Work | Proof |
|---|---|---|
| 1 | Build the registry, WCL and WPA2 files into the Q8B kext, with a worker that answers "radio on" only | host test; on the board macOS lists a Wi-Fi interface and Ethernet, screen and SSD still work |
| 2 | Scan: `scan_pending` to `mt7925_radio`, its results as `ScanBss` to `ScanEvents` | networks in the menu |
| 3 | Join: network and PMK from the request, `mt7925_link` associates, `Wpa2Supplicant` replaces the helper | host test against the fake access point; then a join from the menu |
| 4 | Data through the Skywalk queues instead of `IOEthernetController` | DHCP, five minutes of pings, iperf3 |
| 5 | Leaving, loss, sleep of the radio, group rekeying, a second network | each from the menu |
| 6 | Faster rates (HT/VHT/HE), then WPA3 with management frame protection, then 6 GHz | research R14 first |

A boot-arg of its own chooses the way (`malum_q8b_wifi=2`); 1 keeps the helper. Each step starts once as a trial.

## Not known

- Whether the station interface comes up on this kernel without anything else of the Pi's platform code.
- Whether macOS accepts the channels of 6 GHz from this controller; step 2 offers 2.4 and 5 GHz only.
- What the menu shows for the rate of a legacy link.
