/* See q8b_wifi_probe.hpp. */
#include "q8b_wifi_probe.hpp"

#include "q8b_pcie.hpp"
#include "q8b_wifi_hw.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_wifi_probe {

namespace {

namespace mt = malum::mt7925;
namespace hw = malum::q8b_wifi_hw;

constexpr int kLastLevel = 8;

uint32_t glo(const mt::Dev &dev) noexcept {
    return dev.io.rd(dev.io.ctx, mt::kGloCfg);
}
uint32_t misc(const mt::Dev &dev) noexcept {
    return dev.io.rd(dev.io.ctx, 0xe00f0u);
}

/* Levels 4 and up, with bus mastering on. */
void dma_levels(int mode, mt::Dev &dev) noexcept {
    hw::step("set up the DMA rings and start WFDMA");
    if (!hw::stage("WFDMA", mt::dma_start(dev))) return hw::dump(dev);
    klog("[Q8B-WIFI] GLO_CFG 0x%08x, rings at 0x%llx\n", glo(dev), dev.pool.pa);
    if (mode < 5) return;

    hw::step("first MCU command: patch semaphore");
    uint8_t status = 0;
    mt::Err e = mt::patch_semaphore(dev, mt::kSemGet, status);
    klog("[Q8B-WIFI] patch semaphore get: %s, answer %u\n", mt::err_name(e), status);
    if (e != mt::Err::kOk) return hw::dump(dev);
    if (status == mt::kSemGranted) {
        e = mt::patch_semaphore(dev, mt::kSemRelease, status);
        klog("[Q8B-WIFI] patch semaphore release: %s, answer %u\n", mt::err_name(e), status);
        if (e != mt::Err::kOk) return hw::dump(dev);
    }
    if (mode < 6) return;

    hw::Firmware fw;
    if (!hw::firmware(fw)) return;
    hw::step("download the ROM patch");
    if (!hw::stage("patch", mt::load_patch(dev, fw.patch, fw.patch_size))) return hw::dump(dev);
    if (mode < 7) return;

    hw::step("download the RAM code and start it");
    if (!hw::stage("firmware", mt::load_ram(dev, fw.ram, fw.ram_size))) return hw::dump(dev);
    klog("[Q8B-WIFI] CONN_ON_MISC 0x%08x\n", misc(dev));
    if (mode < 8) return;

    hw::step("ask the firmware for the capabilities");
    mt::Capability cap;
    if (!hw::stage("capabilities", mt::read_capability(dev, cap))) return hw::dump(dev);
    /* the vendor part only: an address names the device */
    klog("[Q8B-WIFI] MAC vendor %02x:%02x:%02x (%s)\n", cap.mac[0], cap.mac[1], cap.mac[2],
         cap.has_mac ? "from the firmware" : "not reported");
    klog("[Q8B-WIFI] %u spatial streams, 5 GHz %u, 6 GHz %u, max width code %u, HE %u, EHT %u, chip cap 0x%llx\n",
         cap.nss, cap.has_5ghz, cap.has_6ghz, cap.max_bw, cap.he, cap.eht, cap.chip_cap);
}

/* Levels 3 and up: subsystem reset, then DMA between bus mastering on and off again. */
void bring_up(int mode, mt::Io io) noexcept {
    io.note = nullptr; /* BAR0 is proven; a line before each stage is enough */
    hw::step("WFSYS reset");
    if (!hw::stage("WFSYS reset", mt::wfsys_reset(io))) return;
    hw::step("ownership handshake again");
    if (!hw::stage("firmware own", mt::firmware_own(io)) || !hw::stage("driver own", mt::driver_own(io))) return;
    if (mode < 4) return;

    mt::Dev dev{};
    dev.io = io;
    if (!hw::pool_ready(dev.pool) || !hw::work_ready(dev)) return;
    hw::master_on();
    dma_levels(mode, dev);
    hw::master_off(io); /* nothing polls after the probe */
}

void probe(int mode) noexcept {
    klog("[Q8B-WIFI] probe %d\n", mode);
    mt::Io io{};
    if (!hw::open_card(io) || !hw::state_readable(io)) return;

    mt::Err e = mt::Err::kOk;
    if (mode >= 2) {
        e = mt::firmware_own(io);
        klog("[Q8B-WIFI] firmware own: %s\n", mt::err_name(e));
        if (e != mt::Err::kOk) return;
        e = mt::driver_own(io);
        klog("[Q8B-WIFI] driver own: %s\n", mt::err_name(e));
        if (e != mt::Err::kOk) return;
    }

    mt::Chip chip;
    e = mt::read_chip(io, chip);
    klog("[Q8B-WIFI] chip ID 0x%08x revision 0x%08x: %s\n", chip.id, chip.rev, mt::err_name(e));
    if (e == mt::Err::kOk && mode >= 3) bring_up(mode, io);
}

} // namespace

void run_if_requested() noexcept {
    int mode = 0;
    if (!kpi_PE_parse_boot_argn("malum_wifi_probe", &mode, sizeof(mode)) || mode < 1 || mode > kLastLevel) return;
    if (!malum::q8b_pcie::on_board()) {
        klog("[Q8B-WIFI] not an SC8280XP: probe skipped\n");
        return;
    }
    probe(mode);
    klog("[Q8B-WIFI] probe done\n");
}

} // namespace malum::q8b_wifi_probe
