/* Host driver for malum-xlate/q8b/q8b_layout.c, used by tests/test_q8b_loader.py.
 *
 *   abi                         print struct sizes and offsets, one "name value" per line
 *   validate FILE               print "OK" or "ERR <reason>"
 *   place MEM ALIGN VIRT S:Z..  merge regions, print the chosen phys_base or "NONE"
 *   fixup FILE PHYS TIMEBASE FB_BASE FB_SIZE STRIDE WIDTH HEIGHT DEPTH [NVME_BAR0|none NVME_SIZE]
 *                               validate, copy segments, apply fixups, print each segment as hex
 *   fb BASE SIZE STRIDE WIDTH HEIGHT DEPTH PHYS MEM STUB STUB_BYTES
 *                               print mq8b_fb_usable's "OK" or "ERR <reason>"
 *   fbmacos FORMAT              print "yes" if mq8b_fb_for_macos takes the EFI pixel format, else "no"
 *   gic FILE                    print the FDT's GICv3 distributor address or "ERR <reason>"
 *   findreg FILE COMPAT [EXCL]  print mq8b_fdt_find_reg's address or "ERR <reason>"
 *   smmu500 SCR0 SID SMR:S2CR.. print "<bypass|translate|fault> <SMR index or -1>" or "ERR <reason>"
 *   smmuv3 CR0 GBPA             print "bypass", "translate" or "fault"
 *   bar0 LO HI RANGE_MIN XLAT    print "ok ADDR", "corrected ADDR" or "mismatch" (gate G10)
 *   gbpa_write GBPA ABORT       print the stub's GBPA bypass write (ABORT 1: the test build's abort)
 *   gbpa_took CR0 GBPA ABORT    print "yes" when the stub's readback counts as done
 *   gdsc STATUS                 print "on" or "off" (gate G11)
 *   s2cr_bypass S2CR            print the stub's bypass S2CR and "changed" or "already"
 *   usbplan SCR0 SID SMR:S2CR.. print "switch N", "ready" or "off <reason>" (USB gadget DMA route)
 *   dwc3 GCTL DSTS              print the port mode and connect speed (gate G12)
 */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "q8b_layout.h"
#include "q8b_smmu500.h"
#include "q8b_smmuv3.h"

static unsigned long long num(const char *s) {
    return strtoull(s, NULL, 0);
}

static uint8_t *slurp(const char *path, uint64_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(n ? (size_t)n : 1);
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    fclose(f);
    *size = (uint64_t)n;
    return buf;
}

static const char *kind_name(uint32_t kind) {
    return kind == MQ8B_SMMU_TRANSLATE ? "translate" : kind == MQ8B_SMMU_BYPASS ? "bypass" : "fault";
}

static void print_regions(const struct mq8b_region *r, size_t n) {
    for (size_t i = 0; i < n; ++i)
        printf("%s%#llx+%#llx", i ? " " : "", (unsigned long long)r[i].start, (unsigned long long)r[i].size);
    printf("\n");
}

/* "START+SIZE START+SIZE ..." */
static size_t parse_regions(const char *s, struct mq8b_region *r, size_t cap) {
    size_t n = 0;
    char *end;
    while (*s && n < cap) {
        r[n].start = strtoull(s, &end, 0);
        r[n].size = strtoull(end + 1, &end, 0);
        ++n;
        s = end;
        while (*s == ' ')
            ++s;
    }
    return n;
}

int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "abi")) {
        printf("version %u\nfix.nvme_bar0 %d\nfix.nvme_bar0_size %d\n", MQ8B_ABI_VERSION, MQ8B_FIX_NVME_BAR0,
               MQ8B_FIX_NVME_BAR0_SIZE);
        printf("header %zu\nsegment %zu\nfixup %zu\nhandoff %zu\n", sizeof(struct mq8b_bundle_header),
               sizeof(struct mq8b_segment), sizeof(struct mq8b_fixup), sizeof(struct mq8b_handoff));
        printf("header.console_base %zu\nheader.boot_args_offset %zu\n",
               offsetof(struct mq8b_bundle_header, console_base),
               offsetof(struct mq8b_bundle_header, boot_args_offset));
        printf("fixup.offset %zu\nhandoff.mem_size %zu\n", offsetof(struct mq8b_fixup, offset),
               offsetof(struct mq8b_handoff, mem_size));
        printf("handoff.fb_base %zu\nhandoff.fb_stride %zu\n", offsetof(struct mq8b_handoff, fb_base),
               offsetof(struct mq8b_handoff, fb_stride));
        printf("header.wdt_base %zu\nhandoff.wdt_base %zu\n", offsetof(struct mq8b_bundle_header, wdt_base),
               offsetof(struct mq8b_handoff, wdt_base));
        printf("header.gicr_base %zu\nheader.gic_relay %zu\nhandoff.gicr_base %zu\nhandoff.gic_ds %zu\n",
               offsetof(struct mq8b_bundle_header, gicr_base), offsetof(struct mq8b_bundle_header, gic_relay),
               offsetof(struct mq8b_handoff, gicr_base), offsetof(struct mq8b_handoff, gic_ds));
        printf("header.pcie_smmu_mode %zu\nheader.pcie_smmu_base %zu\n",
               offsetof(struct mq8b_bundle_header, pcie_smmu_mode),
               offsetof(struct mq8b_bundle_header, pcie_smmu_base));
        printf("handoff.pcie_smmu_base %zu\nhandoff.pcie_smmu_mode %zu\n", offsetof(struct mq8b_handoff, pcie_smmu_base),
               offsetof(struct mq8b_handoff, pcie_smmu_mode));
        printf("header.usb_sid %zu\nhandoff.apps_smmu_base %zu\nhandoff.usb_sid %zu\nhandoff.usb_reserved %zu\n",
               offsetof(struct mq8b_bundle_header, usb_sid), offsetof(struct mq8b_handoff, apps_smmu_base),
               offsetof(struct mq8b_handoff, usb_sid), offsetof(struct mq8b_handoff, usb_reserved));
        printf("fix.usb_dma %d\nhandoff.usb_dma_cell %zu\n", MQ8B_FIX_USB_DMA,
               offsetof(struct mq8b_handoff, usb_dma_cell));
        printf("handoff.gpucc_base %zu\n", offsetof(struct mq8b_handoff, gpucc_base));
        printf("fix.eth0_bar0 %d\nfix.eth0_bar0_size %d\nfix.eth0_bar4 %d\nfix.eth0_bar4_size %d\n", MQ8B_FIX_ETH0_BAR0,
               MQ8B_FIX_ETH0_BAR0_SIZE, MQ8B_FIX_ETH0_BAR4, MQ8B_FIX_ETH0_BAR4_SIZE);
        printf("fix.eth1_bar0 %d\nfix.eth1_bar0_size %d\nfix.eth1_bar4 %d\nfix.eth1_bar4_size %d\n", MQ8B_FIX_ETH1_BAR0,
               MQ8B_FIX_ETH1_BAR0_SIZE, MQ8B_FIX_ETH1_BAR4, MQ8B_FIX_ETH1_BAR4_SIZE);
        printf("fix.wifi_bar0 %d\nfix.wifi_bar0_size %d\n", MQ8B_FIX_WIFI_BAR0, MQ8B_FIX_WIFI_BAR0_SIZE);
        printf("fix.wifi_dma %d\nwifi_dma_bytes %llu\n", MQ8B_FIX_WIFI_DMA, (unsigned long long)MQ8B_WIFI_DMA_BYTES);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "gic")) {
        uint64_t size, gicd = 0;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        const char *err = mq8b_fdt_gicv3_dist(b, size, &gicd);
        if (err)
            printf("ERR %s\n", err);
        else
            printf("%#llx\n", (unsigned long long)gicd);
        free(b);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "gicr")) {
        uint64_t size, base = 0, len = 0;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        const char *err = mq8b_fdt_gicv3_redist(b, size, &base, &len);
        if (err)
            printf("ERR %s\n", err);
        else
            printf("%#llx+%#llx\n", (unsigned long long)base, (unsigned long long)len);
        free(b);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "gicrcover")) {
        uint64_t v[4];
        for (int i = 0; i < 4; ++i) v[i] = strtoull(argv[2 + i], NULL, 0);
        const char *err = mq8b_gicr_covers(v[0], v[1], v[2], v[3]);
        printf(err ? "ERR %s\n" : "OK\n", err);
        return 0;
    }
    if ((argc == 4 || argc == 5) && !strcmp(argv[1], "findreg")) {
        uint64_t size, base = 0;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        const char *err = mq8b_fdt_find_reg(b, size, argv[3], argc == 5 ? argv[4] : NULL, &base);
        if (err)
            printf("ERR %s\n", err);
        else
            printf("%#llx\n", (unsigned long long)base);
        free(b);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "dwc3")) {
        char buf[8];
        printf("%s %s\n", mq8b_dwc3_mode((uint32_t)num(argv[2])), mq8b_dwc3_speed((uint32_t)num(argv[3]), buf));
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "s2cr_bypass")) {
        uint32_t v;
        int changed = mq8b_s2cr_bypass((uint32_t)num(argv[2]), &v);
        printf("%#x %s\n", v, changed ? "changed" : "already");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "reserved")) {
        uint64_t size;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        struct mq8b_region r[64];
        size_t n = 0;
        const char *err = mq8b_fdt_reserved_memory(b, size, r, 64, &n);
        if (err) printf("ERR %s\n", err);
        else print_regions(r, n);
        free(b);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "subtract")) {
        static struct mq8b_region r[512], h[1024];
        size_t n = parse_regions(argv[2], r, 512), nh = parse_regions(argv[3], h, 1024);
        size_t got = mq8b_subtract_regions(r, n, 512, h, nh);
        if (got == (size_t)-1) printf("ERR too many regions\n");
        else print_regions(r, got);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "below")) { /* regions size align limit */
        struct mq8b_region r[16];
        size_t n = parse_regions(argv[2], r, 16);
        printf("%#llx\n", (unsigned long long)mq8b_place_below(r, n, num(argv[3]), num(argv[4]), num(argv[5])));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "rootcompat")) {
        uint64_t size;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        printf("%s\n", mq8b_fdt_root_compatible(b, size, argv[3]) ? "yes" : "no");
        free(b);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "time")) { /* EFI_TIME in hex, addend: the seconds, what the fixup writes */
        uint8_t t[16], cell[4] = {0};
        for (int i = 0; i < 16; ++i) {
            unsigned v;
            if (sscanf(argv[2] + 2 * i, "%2x", &v) != 1) return 2;
            t[i] = (uint8_t)v;
        }
        struct mq8b_runtime rt = {.unix_time = mq8b_unix_time(t)};
        struct {
            struct mq8b_bundle_header h;
            struct mq8b_fixup f;
        } b = {{.fixup_count = 1}, {.kind = MQ8B_FIX_UNIX_TIME, .width = 4, .addend = strtoull(argv[3], 0, 10)}};
        uint8_t *dest[1] = {cell};
        if (mq8b_apply_fixups((const uint8_t *)&b, dest, &rt)) return 1;
        printf("%llu %u\n", (unsigned long long)rt.unix_time,
               cell[0] | cell[1] << 8 | cell[2] << 16 | (unsigned)cell[3] << 24);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "fbmacos")) {
        printf("%s\n", mq8b_fb_for_macos((uint32_t)num(argv[2])) ? "yes" : "no");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "elgate")) {
        printf("%s\n", mq8b_el_gate_ok(num(argv[2])) ? "boot" : "stop");
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "usbroute")) {
        static uint32_t gr0[1024]; /* GR0 page as the stub reads it */
        uint32_t n = (uint32_t)(argc - 4);
        if (n > 128) return 2;
        gr0[0] = (uint32_t)num(argv[2]);
        gr0[0x20 / 4] = n; /* sIDR0.NUMSMRG */
        for (uint32_t i = 0; i < n; ++i) {
            char *colon = strchr(argv[4 + i], ':');
            if (!colon) return 2;
            *colon = 0;
            gr0[(0x800 + 4 * i) / 4] = (uint32_t)num(argv[4 + i]);
            gr0[(0xc00 + 4 * i) / 4] = (uint32_t)num(colon + 1);
        }
        static const char *const off[] = {"", "", "unmatched", "multiple", "reserved"};
        int32_t plan = mq8b_usb_route(gr0, (uint16_t)num(argv[3]));
        if (plan >= 0)
            printf("switch %d\n", plan);
        else if (plan == MQ8B_USB_READY)
            printf("ready\n");
        else
            printf("off %s\n", off[-plan]);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "smmu500")) {
        uint32_t smr[128], s2cr[128], n = (uint32_t)(argc - 4), kind = 0;
        int32_t index = 0;
        if (n > 128) return 2;
        for (uint32_t i = 0; i < n; ++i) {
            char *colon = strchr(argv[4 + i], ':');
            if (!colon) return 2;
            *colon = 0;
            smr[i] = (uint32_t)num(argv[4 + i]);
            s2cr[i] = (uint32_t)num(colon + 1);
        }
        const char *err = mq8b_smmu500_route((uint32_t)num(argv[2]), smr, s2cr, n, (uint16_t)num(argv[3]), &kind,
                                             &index);
        if (err)
            printf("ERR %s\n", err);
        else
            printf("%s %d\n", kind_name(kind), index);
        return 0;
    }
    if (argc == 6 && !strcmp(argv[1], "bar0")) {
        uint64_t cpu = 0;
        const int r = mq8b_bar0_cpu((uint32_t)num(argv[2]), (uint32_t)num(argv[3]), num(argv[4]), num(argv[5]), &cpu);
        if (r == MQ8B_BAR_MISMATCH)
            printf("mismatch\n");
        else
            printf("%s 0x%llx\n", r == MQ8B_BAR_OK ? "ok" : "corrected", (unsigned long long)cpu);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "gbpa_write")) {
        printf("0x%x\n", mq8b_gbpa_bypass_write((uint32_t)num(argv[2]), num(argv[3]) ? SMMU_GBPA_ABORT : 0u));
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "gbpa_took")) {
        const uint32_t abort = num(argv[4]) ? SMMU_GBPA_ABORT : 0u;
        printf("%s\n", mq8b_gbpa_took((uint32_t)num(argv[2]), (uint32_t)num(argv[3]), abort) ? "yes" : "no");
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "smmuv3")) {
        printf("%s\n", kind_name(mq8b_smmuv3_global((uint32_t)num(argv[2]), (uint32_t)num(argv[3]))));
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "gdsc")) {
        printf("%s\n", mq8b_gdsc_on((uint32_t)num(argv[2])) ? "on" : "off");
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "validate")) {
        uint64_t size;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        const char *err = mq8b_validate(b, size);
        printf(err ? "ERR %s\n" : "OK\n", err);
        free(b);
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "place")) {
        size_t n = (size_t)(argc - 5);
        struct mq8b_region *r = calloc(n ? n : 1, sizeof(*r));
        for (size_t i = 0; i < n; ++i) {
            char *colon = strchr(argv[5 + i], ':');
            if (!colon) return 2;
            *colon = 0;
            r[i].start = num(argv[5 + i]);
            r[i].size = num(colon + 1);
        }
        n = mq8b_merge_regions(r, n);
        uint64_t phys;
        if (mq8b_place(r, n, num(argv[2]), num(argv[3]), num(argv[4]), &phys) == 0)
            printf("0x%llx\n", (unsigned long long)phys);
        else
            printf("NONE\n");
        free(r);
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "fixfind")) {
        uint64_t size, offset = 0;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        uint32_t segment = 0;
        if (mq8b_validate(b, size) || !mq8b_fixup_find(b, (uint32_t)num(argv[3]), &segment, &offset))
            printf("none\n");
        else
            printf("%u %llu\n", segment, (unsigned long long)offset);
        free(b);
        return 0;
    }
    if ((argc == 11 || argc == 13) && !strcmp(argv[1], "fixup")) {
        uint64_t size;
        uint8_t *b = slurp(argv[2], &size);
        if (!b) return 2;
        const char *err = mq8b_validate(b, size);
        if (err) {
            printf("ERR %s\n", err);
            return 0;
        }
        struct mq8b_bundle_header h = mq8b_header(b);
        uint8_t *dest[MQ8B_MAX_SEGMENTS];
        for (uint32_t i = 0; i < h.segment_count; ++i) {
            struct mq8b_segment s = mq8b_segment_at(b, i);
            dest[i] = calloc(1, s.mem_size);
            memcpy(dest[i], b + s.file_offset, s.file_size);
        }
        struct mq8b_runtime rt = {num(argv[3]), num(argv[4]), num(argv[5]), num(argv[6]),
                                  num(argv[7]), num(argv[8]), num(argv[9]), num(argv[10]), 0, 0, 0, 0, 0, {{0}}, 0, 0, 0};
        if (argc == 13) {
            struct mq8b_nvme n = {.bar0 = num(argv[11]), .bar0_size = num(argv[12])};
            rt.nvme_bar0 = rt.nvme_bar0_size = 0x5a5a5a5a5a5a5a5aULL; /* must be overwritten either way */
            mq8b_rt_set_nvme(&rt, strcmp(argv[11], "none") ? &n : NULL);
        }
        err = mq8b_apply_fixups(b, dest, &rt);
        if (err) {
            printf("ERR %s\n", err);
            return 0;
        }
        for (uint32_t i = 0; i < h.segment_count; ++i) {
            struct mq8b_segment s = mq8b_segment_at(b, i);
            for (uint64_t j = 0; j < s.mem_size; ++j)
                printf("%02x", dest[i][j]);
            printf("\n");
            free(dest[i]);
        }
        free(b);
        return 0;
    }
    /* eth BAR0 BAR0_SIZE BAR4 BAR4_SIZE for function 0 then 1; a lone "none" stands for a missing function */
    if (argc >= 4 && !strcmp(argv[1], "eth")) {
        struct mq8b_eth fn[2] = {{0}, {0}};
        const struct mq8b_eth *p[2] = {NULL, NULL};
        int a = 2;
        for (int i = 0; i < 2; ++i) {
            if (a < argc && !strcmp(argv[a], "none")) {
                ++a;
                continue;
            }
            if (a + 4 > argc) return 2;
            fn[i] = (struct mq8b_eth){.bar0 = num(argv[a]), .bar0_size = num(argv[a + 1]), .bar4 = num(argv[a + 2]),
                                      .bar4_size = num(argv[a + 3]), .fn = (uint32_t)i};
            p[i] = &fn[i];
            a += 4;
        }
        struct mq8b_runtime rt;
        memset(&rt, 0x5a, sizeof rt); /* every eth value must be overwritten */
        mq8b_rt_set_eth(&rt, p[0], p[1]);
        for (uint32_t k = MQ8B_FIX_ETH0_BAR0; k <= MQ8B_FIX_ETH1_BAR4_SIZE; ++k)
            printf("%llx ", (unsigned long long)mq8b_fixup_value(k, &rt));
        printf("\n");
        return 0;
    }
    if (argc == 5 && !strcmp(argv[1], "wifi")) {
        struct mq8b_runtime rt = {.wifi_bar0 = num(argv[2]), .wifi_bar0_size = num(argv[3]), .wifi_dma = num(argv[4])};
        printf("%llx\n", (unsigned long long)mq8b_fixup_value(MQ8B_FIX_WIFI_DMA, &rt));
        printf("%llx %llx\n", (unsigned long long)mq8b_fixup_value(MQ8B_FIX_WIFI_BAR0, &rt),
               (unsigned long long)mq8b_fixup_value(MQ8B_FIX_WIFI_BAR0_SIZE, &rt));
        return 0;
    }
    if (argc == 12 && !strcmp(argv[1], "fb")) {
        struct mq8b_runtime rt = {.phys_base = num(argv[8]),
                                  .fb_base = num(argv[2]),
                                  .fb_size = num(argv[3]),
                                  .fb_stride = num(argv[4]),
                                  .fb_width = num(argv[5]),
                                  .fb_height = num(argv[6]),
                                  .fb_depth = num(argv[7])};
        const char *err = mq8b_fb_usable(&rt, num(argv[9]), num(argv[10]), num(argv[11]));
        printf(err ? "ERR %s\n" : "OK\n", err);
        return 0;
    }
    fprintf(stderr, "usage: see the header comment\n");
    return 2;
}
