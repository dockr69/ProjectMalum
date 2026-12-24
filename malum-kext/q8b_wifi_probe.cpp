/* See q8b_wifi_probe.hpp. The SC8280XP can stop on a read nothing answers, so every step is logged before its
 * access, and each one checks what the next relies on. */
#include "q8b_wifi_probe.hpp"

#include "mt7925_mcu.hpp"
#include "q8b_pcie.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_wifi_probe {

namespace {

namespace mt = malum::mt7925;
namespace pcie = malum::q8b_pcie;

constexpr uint32_t kMemoryDecode = 1u << 1;
constexpr uint32_t kBarMax = 0x400000u;
constexpr uint32_t kLogDrainMs = 20; /* lets the serial line go out before an access that may never return */

MmioRegion g_gcc, g_root, g_config, g_bar, g_pool;

constexpr uint32_t kIntxDisable = 1u << 10;
constexpr size_t kFirmwareMax = 4u << 20;
constexpr int kLastLevel = 8;

void step(const char *what) noexcept {
    klog("[Q8B-WIFI] next: %s\n", what);
    kpi_IOSleep(kLogDrainMs);
}

uint32_t io_rd(void *, uint32_t off) noexcept {
    return g_bar.rd32(off);
}
void io_wr(void *, uint32_t off, uint32_t v) noexcept {
    g_bar.wr32(off, v);
}
void io_sleep(void *, uint32_t us) noexcept {
    if (us >= 1000u)
        kpi_IOSleep(us / 1000u);
    else
        kpi_IODelay(us);
}
void io_note(void *, const char *what, uint32_t off) noexcept {
    klog("[Q8B-WIFI] next: %s, BAR0+0x%06x\n", what, off);
    kpi_IOSleep(kLogDrainMs);
}

/* Offset of the PCI Express capability, 0 without one. */
uint32_t express_cap(const MmioRegion &config) noexcept {
    uint32_t at = config.rd32(0x34) & 0xfcu;
    for (int guard = 0; at >= 0x40u && guard < 48; ++guard) {
        const uint32_t v = config.rd32(at);
        if ((v & 0xffu) == 0x10u) return at;
        at = (v >> 8) & 0xfcu;
    }
    return 0;
}

/* Power, clocks, root port, link, endpoint: all that must hold before BAR0 is read. */
bool path_ready(uint64_t bar0) noexcept {
    const pcie::Controller *c = pcie::controller_of(bar0);
    if (!c || c != &pcie::kControllers[2]) {
        klog("[Q8B-WIFI] BAR0 0x%llx is not behind pcie4: not touched\n", bar0);
        return false;
    }
    step("map and read pcie4's clock and power registers in GCC");
    if (!g_gcc.map(c->gcc, 0x100)) return false;
    const uint32_t gdscr = g_gcc.rd32(pcie::kGdscr), q2a = g_gcc.rd32(pcie::kSlaveQ2aCbcr),
                   slave = g_gcc.rd32(pcie::kSlaveCbcr), cfg = g_gcc.rd32(pcie::kCfgCbcr),
                   aux = g_gcc.rd32(pcie::kAuxCbcr);
    const uint32_t problems = pcie::power_problems(gdscr, q2a, slave, cfg, aux);
    klog("[Q8B-WIFI] GDSCR 0x%08x, q2a 0x%08x, slave 0x%08x, cfg 0x%08x, aux 0x%08x, problems 0x%x\n", gdscr, q2a,
         slave, cfg, aux, problems);
    if (problems) return false;

    step("read the root port's config space");
    if (!g_root.map(c->ecam, 0x1000)) return false;
    const uint32_t root_id = g_root.rd32(0);
    if (root_id != pcie::kRootPortId) {
        klog("[Q8B-WIFI] root port reads 0x%08x\n", root_id);
        return false;
    }
    const uint32_t command = g_root.rd32(pcie::kCommand), buses = g_root.rd32(0x18),
                   link = g_root.rd32(pcie::kLinkStatus);
    klog("[Q8B-WIFI] root port 0x%08x command 0x%08x buses 0x%08x link 0x%08x: link %s\n", root_id, command, buses,
         link, pcie::link_up(link) ? "up" : "down");
    if (!pcie::link_up(link) || !(command & kMemoryDecode) || ((buses >> 8) & 0xffu) != pcie::kWifi.bus) {
        klog("[Q8B-WIFI] root port: link, memory decode or secondary bus is not as expected: stopped\n");
        return false;
    }

    step("read the card's config space, 01:00.0");
    if (!g_config.map(pcie::config_address(*c, pcie::kWifi), 0x1000)) return false;
    const uint32_t id = g_config.rd32(0);
    if (id != pcie::kWifi.id) {
        klog("[Q8B-WIFI] 01:00.0 reads 0x%08x, not 14c3:7925: stopped\n", id);
        return false;
    }
    const uint32_t card = g_config.rd32(pcie::kCommand), lo = g_config.rd32(0x10), hi = g_config.rd32(0x14);
    const uint32_t cap = express_cap(g_config);
    const uint32_t devctl = cap ? g_config.rd32(cap + 0x08u) : 0u, lnk = cap ? g_config.rd32(cap + 0x10u) : 0u;
    klog("[Q8B-WIFI] 01:00.0 14c3:7925 command 0x%08x BAR0 0x%08x/0x%08x devctl 0x%08x link 0x%08x (ASPM %u)\n", card,
         lo, hi, devctl, lnk, lnk & 3u);
    const uint64_t configured = uint64_t(hi) << 32 | (lo & ~0xfu);
    if (!(card & kMemoryDecode) || configured != pcie::pcie4_bus_address(bar0)) {
        klog("[Q8B-WIFI] memory decode off, or BAR0 is not at bus 0x%llx: stopped\n", pcie::pcie4_bus_address(bar0));
        return false;
    }
    return true;
}

bool stage(const char *what, mt::Err e) noexcept {
    klog("[Q8B-WIFI] %s: %s\n", what, mt::err_name(e));
    return e == mt::Err::kOk;
}

/* What the engine and the chip show after a stage that did not work. */
void dump(const mt::Dev &dev) noexcept {
    klog("[Q8B-WIFI] GLO_CFG 0x%08x HOST_INT_STA 0x%08x CONN_ON_MISC 0x%08x\n", g_bar.rd32(mt::kGloCfg),
         g_bar.rd32(0xd4200u), g_bar.rd32(0xe00f0u));
    const mt::Ring *const rings[] = {&dev.wm, &dev.fwdl, &dev.rx_mcu};
    const char *const names[] = {"command", "download", "event"};
    for (int i = 0; i < 3; ++i)
        klog("[Q8B-WIFI] %s ring: base 0x%08x cpu %u dma %u, mine %u\n", names[i], g_bar.rd32(rings[i]->regs),
             g_bar.rd32(rings[i]->regs + 8), g_bar.rd32(rings[i]->regs + 12), rings[i]->index);
}

/* The loader's DMA memory, mapped uncached. Lines UEFI left dirty are written back before the card sees it. */
bool pool_ready(mt::Pool &pool) noexcept {
    uint64_t at = 0;
    if (!q8b_devtree::read_property("/chosen/malum-wifi", "dma", &at, sizeof(at)) || !at ||
        at + mt::kPoolBytes > (1ull << 32)) {
        klog("[Q8B-WIFI] no DMA memory below 4 GiB from the loader (/chosen/malum-wifi dma 0x%llx)\n", at);
        return false;
    }
    klog("[Q8B-WIFI] next: map %u KiB of DMA memory at 0x%llx\n", mt::kPoolBytes >> 10, at);
    kpi_IOSleep(kLogDrainMs);
    if (!g_pool.map(at, mt::kPoolBytes)) return false;
    cpu_cache_clean_inv(const_cast<uint8_t *>(g_pool.raw()), mt::kPoolBytes);
    pool = {reinterpret_cast<volatile uint32_t *>(g_pool.raw()), at, mt::kPoolBytes};
    return true;
}

struct Firmware {
    const uint8_t *patch, *ram;
    size_t patch_size, ram_size;
};
bool firmware(Firmware &fw) noexcept {
    uint64_t reg[4] = {};
    if (!q8b_devtree::read_property("/chosen/malum-wifi-fw", "reg", reg, sizeof(reg))) {
        klog("[Q8B-WIFI] no /chosen/malum-wifi-fw (bundle built without --wifi-fw?)\n");
        return false;
    }
    fw = {reinterpret_cast<const uint8_t *>(kpi_ml_static_ptovirt(reg[0])),
          reinterpret_cast<const uint8_t *>(kpi_ml_static_ptovirt(reg[2])), static_cast<size_t>(reg[1]),
          static_cast<size_t>(reg[3])};
    if (!fw.patch || !fw.ram || !fw.patch_size || !fw.ram_size || fw.patch_size > kFirmwareMax ||
        fw.ram_size > kFirmwareMax) {
        klog("[Q8B-WIFI] /chosen/malum-wifi-fw: bad range\n");
        return false;
    }
    klog("[Q8B-WIFI] firmware: patch %lu bytes, RAM code %lu bytes\n", static_cast<unsigned long>(fw.patch_size),
         static_cast<unsigned long>(fw.ram_size));
    return true;
}

/* Levels 4 and up, with bus mastering on. */
void dma_levels(int mode, mt::Dev &dev) noexcept {
    step("set up the DMA rings and start WFDMA");
    if (!stage("WFDMA", mt::dma_start(dev))) return dump(dev);
    klog("[Q8B-WIFI] GLO_CFG 0x%08x, rings at 0x%llx\n", g_bar.rd32(mt::kGloCfg), dev.pool.pa);
    if (mode < 5) return;

    step("first MCU command: patch semaphore");
    uint8_t status = 0;
    mt::Err e = mt::patch_semaphore(dev, mt::kSemGet, status);
    klog("[Q8B-WIFI] patch semaphore get: %s, answer %u\n", mt::err_name(e), status);
    if (e != mt::Err::kOk) return dump(dev);
    if (status == mt::kSemGranted) {
        e = mt::patch_semaphore(dev, mt::kSemRelease, status);
        klog("[Q8B-WIFI] patch semaphore release: %s, answer %u\n", mt::err_name(e), status);
        if (e != mt::Err::kOk) return dump(dev);
    }
    if (mode < 6) return;

    Firmware fw;
    if (!firmware(fw)) return;
    step("download the ROM patch");
    if (!stage("patch", mt::load_patch(dev, fw.patch, fw.patch_size))) return dump(dev);
    if (mode < 7) return;

    step("download the RAM code and start it");
    if (!stage("firmware", mt::load_ram(dev, fw.ram, fw.ram_size))) return dump(dev);
    klog("[Q8B-WIFI] CONN_ON_MISC 0x%08x\n", g_bar.rd32(0xe00f0u));
    if (mode < 8) return;

    step("ask the firmware for the capabilities");
    mt::Capability cap;
    if (!stage("capabilities", mt::read_capability(dev, cap))) return dump(dev);
    klog("[Q8B-WIFI] MAC %02x:%02x:%02x:%02x:%02x:%02x (%s)\n", cap.mac[0], cap.mac[1], cap.mac[2], cap.mac[3],
         cap.mac[4], cap.mac[5], cap.has_mac ? "from the firmware" : "not reported");
    klog("[Q8B-WIFI] %u spatial streams, 5 GHz %u, 6 GHz %u, max width code %u, HE %u, EHT %u, chip cap 0x%llx\n",
         cap.nss, cap.has_5ghz, cap.has_6ghz, cap.max_bw, cap.he, cap.eht, cap.chip_cap);
}

/* Levels 3 and up: subsystem reset, then DMA between bus mastering on and off again. */
void bring_up(int mode, mt::Io io) noexcept {
    io.note = nullptr; /* BAR0 is proven; a line before each stage is enough */
    step("WFSYS reset");
    if (!stage("WFSYS reset", mt::wfsys_reset(io))) return;
    step("ownership handshake again");
    if (!stage("firmware own", mt::firmware_own(io)) || !stage("driver own", mt::driver_own(io))) return;
    if (mode < 4) return;

    mt::Dev dev{};
    dev.io = io;
    if (!pool_ready(dev.pool)) return;
    const uint32_t root = g_root.rd32(pcie::kCommand) & 0xffffu, card = g_config.rd32(pcie::kCommand) & 0xffffu;
    step("let the root port and the card master the bus");
    g_root.wr32(pcie::kCommand, root | pcie::kBusMaster);
    g_config.wr32(pcie::kCommand, card | pcie::kBusMaster | kIntxDisable);
    klog("[Q8B-WIFI] command: root port 0x%04x -> 0x%04x, card 0x%04x -> 0x%04x\n", root,
         g_root.rd32(pcie::kCommand) & 0xffffu, card, g_config.rd32(pcie::kCommand) & 0xffffu);

    dma_levels(mode, dev);

    /* nothing polls after the probe, and a later system must not find this memory written to */
    step("stop WFDMA and bus mastering");
    (void)stage("WFDMA stop", mt::dma_stop(io));
    g_config.wr32(pcie::kCommand, (card | kIntxDisable) & ~pcie::kBusMaster);
    const uint32_t after = g_config.rd32(pcie::kCommand); /* the read also pushes what the card had posted */
    g_root.wr32(pcie::kCommand, root);
    klog("[Q8B-WIFI] card command 0x%04x: bus mastering %s; root port back to 0x%04x\n", after & 0xffffu,
         after & pcie::kBusMaster ? "STILL ON" : "off", g_root.rd32(pcie::kCommand) & 0xffffu);
}

void probe(int mode) noexcept {
    uint64_t reg[2] = {};
    if (!q8b_devtree::read_property("/chosen/malum-wifi", "reg", reg, sizeof(reg)) || !reg[0]) {
        klog("[Q8B-WIFI] the loader handed over no MT7925 (/chosen/malum-wifi; see its \"G10 Wi-Fi\" lines)\n");
        return;
    }
    klog("[Q8B-WIFI] probe %d: BAR0 0x%llx size 0x%llx\n", mode, reg[0], reg[1]);
    if (reg[1] < mt::kMinBarSize || reg[1] > kBarMax) {
        klog("[Q8B-WIFI] unexpected BAR0 size: stopped\n");
        return;
    }
    if (!path_ready(reg[0])) return;
    step("map BAR0");
    if (!g_bar.map(reg[0], static_cast<size_t>(reg[1]))) {
        klog("[Q8B-WIFI] mapping BAR0 failed\n");
        return;
    }
    const mt::Io io{nullptr, io_rd, io_wr, io_sleep, io_note, static_cast<uint32_t>(reg[1])};

    uint32_t lpctl = 0, misc = 0;
    mt::Err e = mt::read32(io, mt::kLpctl, lpctl);
    if (e == mt::Err::kOk) e = mt::read32(io, mt::kConnMisc, misc);
    klog("[Q8B-WIFI] LPCTL 0x%08x (%s has the chip) CONN_ON_MISC 0x%08x: %s\n", lpctl,
         lpctl & mt::kOwnSync ? "firmware" : "host", misc, mt::err_name(e));
    if (e != mt::Err::kOk) return;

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
    if (!pcie::on_board()) {
        klog("[Q8B-WIFI] not an SC8280XP: probe skipped\n");
        return;
    }
    probe(mode);
    klog("[Q8B-WIFI] probe done\n");
}

} // namespace malum::q8b_wifi_probe
