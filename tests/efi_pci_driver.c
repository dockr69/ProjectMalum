/* malum-xlate/q8b/efi_pci.c against a fake UEFI: root port, the switch's upstream and downstream ports, both
 * Ethernet functions behind them, and an unrelated bridge. Prints what the loader prints. */
#include "efi_pci.h"

#include "efi_out.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            printf("line %d: %s\n", __LINE__, #e);                                                           \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

efi_system_table *g_st;
static efi_boot_services bs;
efi_boot_services *g_bs = &bs;

void out(const char *s) { fputs(s, stdout); }
void out_hex(uint64_t v) { printf("0x%016llx", (unsigned long long)v); }
void out_kv(const char *name, uint64_t v) { out(name), out_hex(v); }
void out_hexw(uint64_t v, int digits) { printf("%0*llx", digits, (unsigned long long)v); }
void out_dec(uint64_t v) { printf("%llu", (unsigned long long)v); }
void out_status(const char *what, efi_status st) { printf("%s %llx\n", what, (unsigned long long)st); }

static int allocated, refuse_memory;
static efi_status allocate_pages(uint32_t type, uint32_t memory_type, uint64_t pages, uint64_t *memory) {
    (void)memory_type;
    if (type != 1 /* AllocateMaxAddress */ || *memory != 0xffffffffULL || pages != MQ8B_WIFI_DMA_BYTES / 4096) return 2;
    if (refuse_memory) return 9;
    ++allocated;
    *memory = 0xc8600000ULL;
    return 0;
}

struct dev {
    efi_pci_io io;
    uint64_t seg, bus, dev, fn;
    uint32_t cfg[64];
    int stubborn; /* Attributes() reports success but leaves the command register alone */
};
static struct dev devs[7];
static int ndevs = 6;

static efi_status pci_read(efi_pci_io *io, uint32_t w, uint32_t off, uint64_t n, void *buf) {
    (void)w, (void)n;
    *(uint32_t *)buf = ((struct dev *)io)->cfg[off / 4];
    return 0;
}
static efi_status pci_write(efi_pci_io *io, uint32_t w, uint32_t off, uint64_t n, void *buf) {
    (void)w, (void)n;
    uint32_t *at = &((struct dev *)io)->cfg[off / 4];
    *at = (*at & 0xffff0000U & ~*(uint32_t *)buf) | (*(uint32_t *)buf & 0xffffU); /* status: write 1 to clear */
    return 0;
}
static efi_status location(efi_pci_io *io, uint64_t *s, uint64_t *b, uint64_t *d, uint64_t *f) {
    const struct dev *x = (struct dev *)io;
    *s = x->seg, *b = x->bus, *d = x->dev, *f = x->fn;
    return 0;
}
static efi_status attributes(efi_pci_io *io, uint32_t op, uint64_t a, uint64_t *res) {
    (void)res;
    struct dev *x = (struct dev *)io;
    if (op != EFI_PCI_IO_ATTRIBUTE_OPERATION_ENABLE) return EFI_UNSUPPORTED;
    if (!x->stubborn) x->cfg[1] |= (a & EFI_PCI_IO_ATTRIBUTE_MEMORY ? 2U : 0U) | (a & EFI_PCI_IO_ATTRIBUTE_BUS_MASTER ? 4U : 0U);
    return 0;
}
static efi_status bar_attributes(efi_pci_io *io, uint8_t number, uint64_t *sup, void **res) {
    (void)sup;
    const uint64_t base = ((struct dev *)io)->cfg[4 + 2 * number] & ~0xfU, size = 0x4000;
    uint8_t *d = calloc(1, 64);
    d[0] = 0x8a, d[1] = 43;
    memcpy(d + 14, &base, 8);
    memcpy(d + 38, &size, 8);
    *res = d;
    return 0;
}
static efi_status locate(uint32_t t, const efi_guid *g, void *k, uint64_t *n, efi_handle **h) {
    (void)t, (void)g, (void)k;
    *n = ndevs;
    *h = calloc(ndevs, sizeof(**h));
    for (int i = 0; i < ndevs; ++i) (*h)[i] = &devs[i];
    return 0;
}
static efi_status handle(efi_handle h, const efi_guid *g, void **i) {
    (void)g;
    *i = h;
    return 0;
}
static efi_status release(void *p) {
    free(p);
    return 0;
}

static void add(int i, uint32_t id, uint32_t class_rev, uint64_t seg, uint64_t bus, uint64_t dev, uint64_t fn, uint32_t buses) {
    struct dev *x = &devs[i];
    memset(x, 0, sizeof(*x));
    x->io.pci_read = pci_read, x->io.pci_write = pci_write, x->io.get_location = location;
    x->io.attributes = attributes, x->io.get_bar_attributes = bar_attributes;
    x->seg = seg, x->bus = bus, x->dev = dev, x->fn = fn;
    x->cfg[0] = id;
    x->cfg[1] = 1U << 20 | 2U; /* capability list; memory decode on, bus master off */
    x->cfg[2] = class_rev;
    if (buses) x->cfg[6] = buses;
    x->cfg[0x34 / 4] = 0x70;
    x->cfg[0x70 / 4] = 0x10;
    x->cfg[0x78 / 4] = 0x00002810;
    if (!buses) x->cfg[4] = 0x40500004U + (uint32_t)fn * 0x4000U, x->cfg[6] = 0x40400004U, x->cfg[8] = 0x40000004U + (uint32_t)fn * 0x200000U;
}

int main(void) {
    bs.locate_handle_buffer = locate, bs.handle_protocol = handle, bs.free_pool = release;
    for (int enable = 0; enable < 2; ++enable) {
        add(0, 0x00081b36, 0x06040000, 4, 0, 0, 0, 0x00ff0100); /* root port, buses 1-ff */
        add(1, 0x06231179, 0x06040000, 4, 1, 0, 0, 0x00050201);
        add(2, 0x06231179, 0x06040000, 4, 2, 3, 0, 0x00030302);
        add(3, 0x02201179, 0x02000000, 4, 3, 0, 0, 0);
        add(4, 0x02201179, 0x02000000, 4, 3, 0, 1, 0);
        add(5, 0x00081b36, 0x06040000, 2, 0, 0, 0, 0x00ff0100); /* another segment: not on the path */
        devs[1].stubborn = 1;
        struct mq8b_eth eth[2];
        CHECK(g10_eth_inventory(eth, enable) == 3U);
        for (int i = 0; i < 5; ++i) CHECK((devs[i].cfg[1] & 0xffffU) == (enable ? 6U : 2U));
        CHECK((devs[5].cfg[1] & 0xffffU) == 2U);
    }
    /* The MT7925 behind domain 6: memory decode only, bus mastering stays as it was (no DMA yet) */
    uint64_t bar = 1, size = 1, dma = 1;
    bs.allocate_pages = allocate_pages;
    g10_wifi_inventory(&bar, &size, &dma);
    CHECK(bar == 0 && size == 0 && dma == 0 && !allocated); /* none enumerated: no memory taken */
    add(6, 0x792514c3, 0x02800000, 6, 1, 0, 0, 0);
    ndevs = 7;
    devs[6].cfg[1] = 1U << 20;
    g10_wifi_inventory(&bar, &size, 0);
    CHECK(bar == 0x40500000ULL && size == 0x4000 && !allocated);
    CHECK((devs[6].cfg[1] & 0xffffU) == 2U);
    g10_wifi_inventory(&bar, &size, &dma);
    CHECK(allocated == 1 && dma == 0xc8600000ULL && bar == 0x40500000ULL);
    refuse_memory = 1;
    g10_wifi_inventory(&bar, &size, &dma);
    CHECK(dma == 0 && bar == 0x40500000ULL);
    return 0;
}
