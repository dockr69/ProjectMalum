/* Gate G10 for the Q8B UEFI loader: the PCIe functions UEFI enumerated that Malum hands to XNU (NVMe, and the
 * TC956x Ethernet functions behind the QPS615 switch). Only EFI_PCI_IO handles are touched: config reads of
 * functions UEFI did not enumerate (a powered-off TC9563 port) raise an SError. */
#include "efi_pci.h"

#include "efi_out.h"

static const efi_guid kPciIoGuid = {
    0x4cf5b200, 0x68b8, 0x4ca5, {0x9e, 0xec, 0xb2, 0x3e, 0x3f, 0x50, 0x02, 0x9a}};

static uint64_t le64_at(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i)
        v = v << 8 | p[i];
    return v;
}

/* A BAR from GetBarAttributes: an ACPI QWORD address space descriptor (tag 0x8a, length 43, ResType 0 =
 * memory; AddrRangeMin at 14 is the CPU address from UEFI 2.7 on, AddrTranslationOffset at 30, AddrLen at
 * 38). pci_mem_bar cross-checks it against the BAR in config space (mq8b_bar0_cpu). */
static int pci_bar_attr(efi_pci_io *io, uint8_t index, uint64_t *base, uint64_t *size, uint64_t *xlat) {
    void *res = 0;
    if (io->get_bar_attributes(io, index, 0, &res) || !res) return -1;
    const uint8_t *d = (const uint8_t *)res;
    int ok = d[0] == 0x8a && (d[1] | d[2] << 8) == 43 && d[3] == 0;
    if (ok) {
        *base = le64_at(d + 14);
        *xlat = le64_at(d + 30);
        *size = le64_at(d + 38);
    }
    g_bs->free_pool(res);
    return ok && *base && *size ? 0 : -1;
}

/* "[Q8B] G10 <what> SSSS:BB:DD.F VVVV:DDDD" */
static void out_pci_function(const char *what, uint64_t seg, uint64_t bus, uint64_t dev, uint64_t fn,
                             uint32_t id) {
    out("[Q8B] G10 ");
    out(what);
    out(" ");
    out_hexw(seg, 4);
    out(":");
    out_hexw(bus, 2);
    out(":");
    out_hexw(dev, 2);
    out(".");
    out_hexw(fn, 1);
    out(" ");
    out_hexw(id & 0xffffU, 4);
    out(":");
    out_hexw(id >> 16, 4);
}

/* GetBarAttributes' number for the BAR in register `index`: edk2 numbers the BARs, and a 64-bit one takes two
 * registers but one number (the TC956x's BAR4 behind 64-bit BARs 0 and 2 is number 2). -1 if `index` is the upper
 * half of a 64-bit BAR or config space cannot be read. */
static int pci_bar_number(efi_pci_io *io, uint32_t index) {
    int number = 0;
    uint32_t reg = 0;
    for (; reg < index; ++number) {
        uint32_t v = 0;
        if (io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x10U + 4U * reg, 1, &v)) return -1;
        reg += (v & 7U) == 4U ? 2U : 1U; /* memory BAR, type 64-bit */
    }
    return reg == index ? number : -1;
}

/* The SC8280XP's PCIe controllers with something behind them on the Q8B, by segment (board DTB: linux,pci-domain,
 * reg "atu"; ranges: the CPU address of their 256 MiB memory window at bus 0x40000000) and their register blocks in GCC
 * (gcc-sc8280xp.c). */
#define SC8280XP_ROOT_PORT 0x010e17cbU
static const struct pci_controller {
    uint64_t seg, atu, gcc, window;
} kControllers[] = {
    {2, 0x3c001000, 0x0019d000, 0x510000000}, /* pcie@1c20000, 2A: M.2 */
    {4, 0x34001000, 0x001a0000, 0x490000000}, /* pcie@1c10000, 3A: QPS615 Ethernet */
};

static uint32_t mmio32(uint64_t at) { return *(volatile const uint32_t *)(uintptr_t)at; }

/* Power (GDSCR bit 31) and the slave_q2a, slave, cfg and aux clocks (CBCR bit 31 = off): reading a controller
 * without them stops the SoC. GCC itself is always on. */
static int pci_controller_on(const struct pci_controller *c) {
    return (mmio32(c->gcc + 0x04) >> 31) && !((mmio32(c->gcc + 0x10) | mmio32(c->gcc + 0x14) | mmio32(c->gcc + 0x24) |
                                            mmio32(c->gcc + 0x28)) >> 31);
}

/* 1 if UEFI enumerated an SC8280XP root port as function 0 of this segment: then it is the board, not QEMU. */
static int pci_is_sc8280xp(uint64_t want) {
    static int known[8]; /* 0: not looked yet, 1: no, 2: yes */
    if (want >= 8U) return 0;
    if (known[want]) return known[want] == 2;
    uint64_t count = 0;
    efi_handle *handles = 0;
    if (g_bs->locate_handle_buffer(EFI_LOCATE_BY_PROTOCOL, &kPciIoGuid, 0, &count, &handles)) return 0;
    known[want] = 1;
    for (uint64_t i = 0; i < count; ++i) {
        efi_pci_io *io;
        uint32_t id;
        uint64_t seg, bus, dev, fn;
        if (!g_bs->handle_protocol(handles[i], &kPciIoGuid, (void **)&io) &&
            !io->get_location(io, &seg, &bus, &dev, &fn) && seg == want && bus == 0 && dev == 0 && fn == 0 &&
            !io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x00, 1, &id) && id == SC8280XP_ROOT_PORT)
            known[want] = 2;
    }
    g_bs->free_pool(handles);
    return known[want] == 2;
}

static uint64_t atu_at(const struct pci_controller *c, uint32_t region) {
    return c->atu + (uint64_t)region * MQ8B_ATU_STRIDE;
}

static void atu_read(const struct pci_controller *c, uint32_t region, uint32_t w[MQ8B_ATU_WORDS]) {
    for (uint32_t i = 0; i < MQ8B_ATU_WORDS; ++i)
        w[i] = mmio32(atu_at(c, region) + 4U * i);
}

/* Opens the DTB's memory window in the last region that is free and exists (its registers keep what is written).
 * Like Linux: everything first, the enable bit last. */
static int atu_open(const struct pci_controller *c, struct mq8b_atu *r) {
    uint32_t want[MQ8B_ATU_WORDS], got[MQ8B_ATU_WORDS];
    *r = (struct mq8b_atu){.base = c->window, .limit = c->window + 0x0fffffffULL, .target = 0x40000000ULL};
    mq8b_atu_encode(r, want);
    for (uint32_t n = MQ8B_ATU_REGIONS; n-- > 0;) {
        static const uint8_t order[] = {2, 3, 4, 5, 6, 0, 1};
        atu_read(c, n, got);
        if (got[1] >> 31) continue; /* in use */
        for (size_t i = 0; i < sizeof(order); ++i)
            *(volatile uint32_t *)(uintptr_t)(atu_at(c, n) + 4U * order[i]) = want[order[i]];
        __asm__ volatile("dsb sy");
        for (int tries = 0; tries < 10; ++tries) {
            struct mq8b_atu now;
            atu_read(c, n, got);
            if (mq8b_atu_decode(got, &now) && now.base == r->base && now.limit == r->limit && now.target == r->target) {
                out_kv(" [opened iATU region ", n);
                out("]");
                return 0;
            }
            g_bs->stall(1000);
        }
    }
    return -1;
}

/* Radxa's UEFI reports bus addresses with translation 0, but the CPU reaches them elsewhere (the M.2 slot: bus
 * 0x40000000 is CPU 0x510000000), and an access to the bus address itself stops the SoC. Takes the mapping from the
 * controller, or opens the one of the DTB: UEFI may leave none. 0 if *cpu is right or was corrected, else -1. */
static int pci_bus_to_cpu(efi_pci_io *io, uint64_t *cpu, uint64_t size) {
    uint64_t seg, bus, dev, fn;
    if (io->get_location(io, &seg, &bus, &dev, &fn)) return -1;
    if (!pci_is_sc8280xp(seg)) return 0;
    const struct pci_controller *c = 0;
    for (size_t i = 0; i < sizeof(kControllers) / sizeof(kControllers[0]); ++i)
        if (kControllers[i].seg == seg) c = &kControllers[i];
    if (!c || !pci_controller_on(c)) {
        out(c ? " [controller without power or clocks]" : " [unknown controller]");
        return -1;
    }
    struct mq8b_atu r;
    uint64_t at = 0;
    int overlap = 0;
    for (uint32_t n = 0; n < MQ8B_ATU_REGIONS && !at; ++n) {
        uint32_t w[MQ8B_ATU_WORDS];
        atu_read(c, n, w);
        const int memory = mq8b_atu_decode(w, &r);
        if (w[1] >> 31) {
            out_kv("\n[Q8B] G10  iATU region ", n);
            out_kv(" ctrl ", w[0]);
            out_kv(" cpu ", r.base);
            out_kv("..", r.limit);
            out_kv(" bus ", r.target);
            overlap |= r.base <= c->window + 0x0fffffffULL && r.limit >= c->window;
        }
        if (memory) at = mq8b_atu_cpu(&r, *cpu, size);
    }
    if (!at && !overlap && !atu_open(c, &r)) at = mq8b_atu_cpu(&r, *cpu, size);
    if (!at) return -1;
    *cpu = at;
    return 0;
}

/* Memory BAR `index` as a CPU address, checked against config space; prints " BARn=… size=… xlat=…" or why it
 * is unusable (then returns -1 and the caller skips the function). */
static int pci_mem_bar(efi_pci_io *io, uint8_t index, uint64_t *cpu, uint64_t *size) {
    uint64_t reported = 0, xlat = 0;
    uint32_t cfg_lo = 0, cfg_hi = 0;
    const uint32_t cfg = 0x10U + 4U * index;
    char name[] = " BAR0";
    name[4] = (char)('0' + index);
    const int number = pci_bar_number(io, index);
    if (number < 0 || pci_bar_attr(io, (uint8_t)number, &reported, size, &xlat) ||
        io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, cfg, 1, &cfg_lo) ||
        io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, cfg + 4U, 1, &cfg_hi)) {
        out(name);
        out(" not a memory BAR: skipped\n");
        return -1;
    }
    const int bar = mq8b_bar0_cpu(cfg_lo, cfg_hi, reported, xlat, cpu);
    if (bar == MQ8B_BAR_MISMATCH) {
        out(name);
        out(" ");
        out_hex(reported);
        out_kv(" xlat=", xlat);
        out(" disagrees with config space ");
        out_hex(cfg_lo);
        out("/");
        out_hex(cfg_hi);
        out(": skipped\n");
        return -1;
    }
    if (bar == MQ8B_BAR_CORRECTED) out(" (AddrRangeMin was the device address: corrected)");
    if (pci_bus_to_cpu(io, cpu, *size)) {
        out(name);
        out_kv(" bus ", *cpu);
        out(": no window of the PCIe controller reaches it: skipped\n");
        return -1;
    }
    out(name);
    out_kv("=", *cpu);
    out_kv(" size=", *size);
    out_kv(" xlat=", xlat);
    return 0;
}

/* Memory decode and bus mastering for XNU; no I/O decode (edk2 refuses attributes a function lacks). */
static int pci_enable(efi_pci_io *io) {
    efi_status st = io->attributes(io, EFI_PCI_IO_ATTRIBUTE_OPERATION_ENABLE,
                                   EFI_PCI_IO_ATTRIBUTE_MEMORY | EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, 0);
    if (!st) {
        out(" -> handed to XNU (memory + bus master on)");
        return 0;
    }
    out(" enable FAILED, status ");
    out_hex(st);
    out(": not handed to XNU\n");
    return -1;
}

static efi_handle *pci_handles(uint64_t *count) {
    efi_handle *handles = 0;
    efi_status st = g_bs->locate_handle_buffer(EFI_LOCATE_BY_PROTOCOL, &kPciIoGuid, 0, count, &handles);
    if (st && st != EFI_NOT_FOUND) out_status("G10 LocateHandleBuffer(PciIo)", st);
    if (st) *count = 0;
    return st ? 0 : handles;
}

/* " link GenN xW" from the PCI Express capability's Link Status, nothing for a function without one. Config reads
 * only, through EFI_PCI_IO, so only functions UEFI enumerated are touched. */
static void out_pcie_link(efi_pci_io *io) {
    uint32_t v = 0;
    if (io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x04, 1, &v) || !(v & (1U << 20)))
        return; /* no capability list */
    if (io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x34, 1, &v)) return;
    uint32_t ptr = v & 0xfcU;
    for (int guard = 0; ptr >= 0x40U && guard < 48; ++guard) {
        if (io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, ptr, 1, &v)) return;
        if ((v & 0xffU) == 0x10U) {
            uint32_t ctl_sts = 0;
            if (io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, ptr + 0x10U, 1, &ctl_sts)) return;
            out(" link Gen");
            out_dec((ctl_sts >> 16) & 0xfU);
            out(" x");
            out_dec((ctl_sts >> 20) & 0x3fU);
            return;
        }
        ptr = (v >> 8) & 0xfcU;
    }
}

void g10_pci_census(void) {
    uint64_t count = 0;
    efi_handle *handles = pci_handles(&count);
    for (uint64_t i = 0; i < count; ++i) {
        efi_pci_io *io;
        uint32_t id, class_rev;
        uint64_t seg, bus, dev, fn;
        if (g_bs->handle_protocol(handles[i], &kPciIoGuid, (void **)&io) ||
            io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x00, 1, &id) ||
            io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x08, 1, &class_rev) ||
            io->get_location(io, &seg, &bus, &dev, &fn))
            continue;
        out_pci_function("PCI", seg, bus, dev, fn, id);
        out(" class ");
        out_hexw(class_rev >> 8, 6);
        out_pcie_link(io);
        if (id == 0x792514c3U) out(" (MediaTek MT7925 Wi-Fi: not driven yet)");
        out("\n");
    }
    if (handles) g_bs->free_pool(handles);
    if (count == 0) out("[Q8B] G10 PCI: UEFI enumerated no function\n");
}

size_t g10_nvme_inventory(struct mq8b_nvme *list, size_t cap, int enable_first) {
    uint64_t count = 0;
    efi_handle *handles = pci_handles(&count);
    size_t n = 0;
    for (uint64_t i = 0; i < count; ++i) {
        efi_pci_io *io;
        uint32_t id, class_rev;
        uint64_t seg, bus, dev, fn;
        if (g_bs->handle_protocol(handles[i], &kPciIoGuid, (void **)&io) ||
            io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x08, 1, &class_rev) || (class_rev >> 8) != 0x010802)
            continue;
        if (io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x00, 1, &id) ||
            io->get_location(io, &seg, &bus, &dev, &fn)) {
            out("[Q8B] G10 NVMe controller with unreadable ID or location skipped\n");
            continue;
        }
        struct mq8b_nvme c = {.seg = (uint32_t)seg,
                              .bus = (uint32_t)bus,
                              .dev = (uint32_t)dev,
                              .fn = (uint32_t)fn,
                              .vendor = (uint16_t)id,
                              .device = (uint16_t)(id >> 16)};
        out_pci_function("NVMe", seg, bus, dev, fn, id);
        if (pci_mem_bar(io, 0, &c.bar0, &c.bar0_size)) continue;
        if (enable_first && n == 0 && pci_enable(io)) continue;
        out("\n");
        if (n < cap) list[n++] = c;
    }
    if (handles) g_bs->free_pool(handles);
    if (n == 0) out("[Q8B] G10 no NVMe controller enumerated by UEFI\n");
    return n;
}

/* QEMU-only test hook: QEMU cannot present 1179:0220, so qemu_smoke builds a loader that takes
 * virtio-rng-pci,disable-legacy=on (1af4:1044, memory BARs 1 and 4) or an NVMe controller (64-bit BAR 0, BAR 4) as
 * the stand-in. Never set for the board. */
#ifdef MQ8B_TEST_ETH_ID
#define ETH_ID MQ8B_TEST_ETH_ID
#define ETH_BAR0 MQ8B_TEST_ETH_BAR0
#else
#define ETH_ID 0x02201179U /* Toshiba TC956x eMAC, device 0x0220 */
#define ETH_BAR0 0U
#endif

unsigned g10_eth_inventory(struct mq8b_eth eth[2], int enable) {
    uint64_t count = 0;
    efi_handle *handles = pci_handles(&count);
    unsigned present = 0;
    for (uint64_t i = 0; i < count; ++i) {
        efi_pci_io *io;
        uint32_t id;
        uint64_t seg, bus, dev, fn;
        if (g_bs->handle_protocol(handles[i], &kPciIoGuid, (void **)&io) ||
            io->pci_read(io, EFI_PCI_IO_WIDTH_UINT32, 0x00, 1, &id) || id != ETH_ID)
            continue;
        if (io->get_location(io, &seg, &bus, &dev, &fn)) {
            out("[Q8B] G10 Ethernet function with unreadable location skipped\n");
            continue;
        }
        out_pci_function("Ethernet", seg, bus, dev, fn, id);
        if (fn > 1 || present & (1U << fn)) {
            out(" not eMAC0/eMAC1 or seen twice: skipped\n");
            continue;
        }
        struct mq8b_eth e = {
            .seg = (uint32_t)seg, .bus = (uint32_t)bus, .dev = (uint32_t)dev, .fn = (uint32_t)fn};
        if (pci_mem_bar(io, ETH_BAR0, &e.bar0, &e.bar0_size) || pci_mem_bar(io, 4, &e.bar4, &e.bar4_size))
            continue;
        if (enable && pci_enable(io)) continue;
        out("\n");
        eth[fn] = e;
        present |= 1U << fn;
    }
    if (handles) g_bs->free_pool(handles);
    if (!present) out("[Q8B] G10 no TC956x Ethernet enumerated by UEFI\n");
    return present;
}
