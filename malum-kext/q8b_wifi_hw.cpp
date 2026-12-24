/* See q8b_wifi_hw.hpp. The SC8280XP can stop on a read nothing answers, so every step is logged before its
 * access, and each one checks what the next relies on. */
#include "q8b_wifi_hw.hpp"

#include "kheap.hpp"
#include "q8b_pcie.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_wifi_hw {

namespace mt = malum::mt7925;
namespace pcie = malum::q8b_pcie;

namespace {

constexpr uint32_t kMemoryDecode = 1u << 1;
constexpr uint32_t kBarMax = 0x400000u;
constexpr uint32_t kLogDrainMs = 20; /* lets the serial line go out before an access that may never return */

MmioRegion g_gcc, g_root, g_config, g_bar, g_pool;

constexpr uint32_t kIntxDisable = 1u << 10;
constexpr size_t kFirmwareMax = 4u << 20;
uint32_t g_root_command, g_card_command;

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

} // namespace

void step(const char *what) noexcept {
    klog("[Q8B-WIFI] next: %s\n", what);
    kpi_IOSleep(kLogDrainMs);
}




bool stage(const char *what, mt::Err e) noexcept {
    klog("[Q8B-WIFI] %s: %s\n", what, mt::err_name(e));
    return e == mt::Err::kOk;
}

/* What the engine and the chip show after a stage that did not work. */
void dump(const mt::Dev &dev) noexcept {
    klog("[Q8B-WIFI] GLO_CFG 0x%08x HOST_INT_STA 0x%08x CONN_ON_MISC 0x%08x\n", g_bar.rd32(mt::kGloCfg),
         g_bar.rd32(0xd4200u), g_bar.rd32(0xe00f0u));
    const mt::Ring *const rings[] = {&dev.wm, &dev.fwdl, &dev.rx_mcu, &dev.rx_data};
    const char *const names[] = {"command", "download", "event", "receive"};
    for (int i = 0; i < 4; ++i)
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

bool open_card(mt::Io &io) noexcept {
    uint64_t reg[2] = {};
    if (!q8b_devtree::read_property("/chosen/malum-wifi", "reg", reg, sizeof(reg)) || !reg[0]) {
        klog("[Q8B-WIFI] the loader handed over no MT7925 (/chosen/malum-wifi; see its \"G10 Wi-Fi\" lines)\n");
        return false;
    }
    klog("[Q8B-WIFI] BAR0 0x%llx size 0x%llx\n", reg[0], reg[1]);
    if (reg[1] < mt::kMinBarSize || reg[1] > kBarMax) {
        klog("[Q8B-WIFI] unexpected BAR0 size: stopped\n");
        return false;
    }
    if (!path_ready(reg[0])) return false;
    step("map BAR0");
    if (!g_bar.map(reg[0], static_cast<size_t>(reg[1]))) {
        klog("[Q8B-WIFI] mapping BAR0 failed\n");
        return false;
    }
    io = {nullptr, io_rd, io_wr, io_sleep, io_note, static_cast<uint32_t>(reg[1])};
    return true;
}

bool state_readable(const mt::Io &io) noexcept {
    uint32_t lpctl = 0, misc = 0;
    mt::Err e = mt::read32(io, mt::kLpctl, lpctl);
    if (e == mt::Err::kOk) e = mt::read32(io, mt::kConnMisc, misc);
    klog("[Q8B-WIFI] LPCTL 0x%08x (%s has the chip) CONN_ON_MISC 0x%08x: %s\n", lpctl,
         lpctl & mt::kOwnSync ? "firmware" : "host", misc, mt::err_name(e));
    return e == mt::Err::kOk;
}

bool work_ready(mt::Dev &dev) noexcept {
    dev.work = kheap::array<mt::Work>(1);
    if (!dev.work) klog("[Q8B-WIFI] no heap for the buffers\n");
    return dev.work != nullptr;
}

void master_on() noexcept {
    g_root_command = g_root.rd32(pcie::kCommand) & 0xffffu;
    g_card_command = g_config.rd32(pcie::kCommand) & 0xffffu;
    step("let the root port and the card master the bus");
    g_root.wr32(pcie::kCommand, g_root_command | pcie::kBusMaster);
    g_config.wr32(pcie::kCommand, g_card_command | pcie::kBusMaster | kIntxDisable);
    klog("[Q8B-WIFI] command: root port 0x%04x -> 0x%04x, card 0x%04x -> 0x%04x\n", g_root_command,
         g_root.rd32(pcie::kCommand) & 0xffffu, g_card_command, g_config.rd32(pcie::kCommand) & 0xffffu);
}

void master_off(const mt::Io &io) noexcept {
    /* a later system must not find this memory written to */
    step("stop WFDMA and bus mastering");
    (void)stage("WFDMA stop", mt::dma_stop(io));
    g_config.wr32(pcie::kCommand, (g_card_command | kIntxDisable) & ~pcie::kBusMaster);
    const uint32_t after = g_config.rd32(pcie::kCommand); /* the read also pushes what the card had posted */
    g_root.wr32(pcie::kCommand, g_root_command);
    klog("[Q8B-WIFI] card command 0x%04x: bus mastering %s; root port back to 0x%04x\n", after & 0xffffu,
         after & pcie::kBusMaster ? "STILL ON" : "off", g_root.rd32(pcie::kCommand) & 0xffffu);
}

} // namespace malum::q8b_wifi_hw
