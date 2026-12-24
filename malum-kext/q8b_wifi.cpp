/* See q8b_wifi.hpp. Nothing here is proven on the board: it rests on what the probe levels 1 to 8 are there to
 * show. No network name, BSSID or full MAC address goes to the log. */
#include "q8b_wifi.hpp"

#include "kheap.hpp"
#include "mt7925_radio.hpp"
#include "q8b_pcie.hpp"
#include "q8b_wifi_hw.hpp"
#include "q8b_wifi_net.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_wifi {

namespace {

namespace mt = malum::mt7925;
namespace hw = malum::q8b_wifi_hw;
namespace wlan = malum::wlan;
namespace net = malum::q8b_wifi_net;

mt::Dev g_dev{};
mt::Capability g_cap{};
/* on the heap: the kext's static memory is small */
wlan::ScanTable *g_scan_table = nullptr;
mt::Link g_link{};

/* Ownership, reset, rings, firmware and capabilities: probe levels 2 to 8 in one go. */
bool bring_up(mt::Io &io) noexcept {
    hw::step("ownership handshake, chip ID");
    mt::Chip chip{};
    if (!hw::stage("firmware own", mt::firmware_own(io)) || !hw::stage("driver own", mt::driver_own(io)) ||
        !hw::stage("chip", mt::read_chip(io, chip)))
        return false;
    io.note = nullptr;
    hw::step("WFSYS reset");
    if (!hw::stage("WFSYS reset", mt::wfsys_reset(io)) || !hw::stage("firmware own", mt::firmware_own(io)) ||
        !hw::stage("driver own", mt::driver_own(io)))
        return false;
    g_dev.io = io;
    hw::Firmware fw;
    if (!hw::pool_ready(g_dev.pool) || !hw::work_ready(g_dev) || !hw::firmware(fw)) return false;
    hw::master_on();
    hw::step("start WFDMA, download the ROM patch and the RAM code");
    if (!hw::stage("WFDMA", mt::dma_start(g_dev)) ||
        !hw::stage("patch", mt::load_patch(g_dev, fw.patch, fw.patch_size)) ||
        !hw::stage("firmware", mt::load_ram(g_dev, fw.ram, fw.ram_size)))
        return false;
    hw::step("capabilities, radio setup, interface");
    if (!hw::stage("capabilities", mt::read_capability(g_dev, g_cap))) return false;
    if (!g_cap.has_mac) {
        klog("[Q8B-WIFI] the firmware reports no MAC address: stopped\n");
        return false;
    }
    klog("[Q8B-WIFI] MAC vendor %02x:%02x:%02x, %u streams, 5 GHz %u, 6 GHz %u, HE %u, EHT %u\n", g_cap.mac[0],
         g_cap.mac[1], g_cap.mac[2], g_cap.nss, g_cap.has_5ghz, g_cap.has_6ghz, g_cap.he, g_cap.eht);
    if (!hw::stage("radio setup", mt::radio_setup(g_dev)) ||
        !hw::stage("interface", mt::add_interface(g_dev, g_cap.mac)) ||
        !hw::stage("receive filter", mt::rx_filter(g_dev)))
        return false;
    uint32_t rules = 0;
    const mt::Err clc = mt::load_clc(g_dev, fw.ram, fw.ram_size, rules);
    klog("[Q8B-WIFI] regulatory tables for the world domain: %u rules sent: %s\n", rules, mt::err_name(clc));
    return true;
}

uint32_t bands() noexcept {
    return 1u << wlan::kBand2g | (g_cap.has_5ghz ? 1u << wlan::kBand5g : 0u) |
           (g_cap.has_6ghz ? 1u << wlan::kBand6g : 0u);
}

/* Every band the card has, passively, then one line per network without anything that names it. */
void scan_all() noexcept {
    static const char *const kBandName[] = {"?", "2.4", "5", "6"};
    g_scan_table->count = g_scan_table->dropped = 0;
    for (uint8_t band = wlan::kBand2g; band <= wlan::kBand6g; ++band) {
        if (!(bands() & (1u << band))) continue;
        klog("[Q8B-WIFI] next: passive scan, %s GHz\n", kBandName[band]);
        mt::ScanStats st{};
        const mt::Err e = mt::scan(g_dev, band, *g_scan_table, st);
        klog("[Q8B-WIFI] scan %s GHz: %s; %u frames, %u beacons, %u by the firmware, strongest %d dBm, %u ms\n", kBandName[band],
             mt::err_name(e), st.frames, st.beacons, st.by_mcu, st.strongest, st.ms);
        for (uint32_t k = 0; k < mt::kKinds; ++k)
            if (st.kinds[k]) klog("[Q8B-WIFI] management frames of subtype %u: %u\n", k, st.kinds[k]);
        if (st.unreadable)
            klog("[Q8B-WIFI] %u buffers were no frame, the first began %08x %08x %08x %08x\n", st.unreadable,
                 st.first[0], st.first[1], st.first[2], st.first[3]);
    }
    if (!g_scan_table->count) hw::dump(g_dev);
    klog("[Q8B-WIFI] %u networks (%u more did not fit)\n", g_scan_table->count, g_scan_table->dropped);
    for (uint32_t i = 0; i < g_scan_table->count; ++i) {
        const wlan::ScanEntry &n = g_scan_table->entry[i];
        klog("[Q8B-WIFI] %u: %s GHz channel %u, %d dBm, %s\n", i + 1, kBandName[n.band < 4 ? n.band : 0], n.channel,
             n.signal, wlan::security_name(n.security));
        kpi_IOSleep(2);
    }
}

void run(void *) noexcept {
    mt::Io io{};
    if (!(g_scan_table = kheap::array<wlan::ScanTable>(1))) return;
    if (!hw::open_card(io) || !hw::state_readable(io)) return;
    if (bring_up(io) && hw::stage("channel list", mt::set_domain(g_dev, bands()))) {
        scan_all();
        g_link.dev = &g_dev;
        g_link.bands = bands();
        for (int i = 0; i < 6; ++i)
            g_link.own[i] = g_cap.mac[i];
        if (net::start(g_link, *g_scan_table)) {
            net::run(); /* returns at restart or power off, with the card stopped */
            return;
        }
    }
    if (g_dev.pool.va) {
        hw::dump(g_dev);
        hw::master_off(g_dev.io);
    }
    klog("[Q8B-WIFI] driver stopped\n");
}

} // namespace

void start_if_requested() noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_q8b_wifi", &on, sizeof(on)) || on != 1) return;
    if (!malum::q8b_pcie::on_board()) {
        klog("[Q8B-WIFI] not an SC8280XP: driver skipped\n");
        return;
    }
    if (!kpi_IOCreateThread(run, nullptr)) klog("[Q8B-WIFI] no thread for the driver\n");
}

} // namespace malum::q8b_wifi
