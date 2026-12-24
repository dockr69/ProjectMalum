#include "q8b_layout.h"
#include "q8b_smmu500.h"

static void copy_bytes(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--)
        *d++ = *s++;
}

/* a + b without wrapping; returns 0 on overflow. */
static int add_ok(uint64_t a, uint64_t b, uint64_t *out) {
    if (a > UINT64_MAX - b) return 0;
    *out = a + b;
    return 1;
}

static int is_pow2(uint64_t v) {
    return v != 0 && (v & (v - 1)) == 0;
}

struct mq8b_bundle_header mq8b_header(const uint8_t *bundle) {
    struct mq8b_bundle_header h;
    copy_bytes(&h, bundle, sizeof(h));
    return h;
}

struct mq8b_segment mq8b_segment_at(const uint8_t *bundle, uint32_t index) {
    struct mq8b_segment s;
    copy_bytes(&s, bundle + sizeof(struct mq8b_bundle_header) + (uint64_t)index * sizeof(s), sizeof(s));
    return s;
}

static struct mq8b_fixup fixup_at(const uint8_t *bundle, const struct mq8b_bundle_header *h, uint32_t index) {
    struct mq8b_fixup f;
    uint64_t off =
        sizeof(*h) + (uint64_t)h->segment_count * sizeof(struct mq8b_segment) + (uint64_t)index * sizeof(f);
    copy_bytes(&f, bundle + off, sizeof(f));
    return f;
}

static const char *check_segments(const uint8_t *bundle, uint64_t size, const struct mq8b_bundle_header *h) {
    uint32_t el2_count = 0;
    for (uint32_t i = 0; i < h->segment_count; ++i) {
        struct mq8b_segment s = mq8b_segment_at(bundle, i);
        uint64_t file_end, load_end;
        if (s.reserved != 0) return "segment reserved field is not zero";
        if (s.mem_size == 0) return "segment is empty";
        if (!add_ok(s.file_offset, s.file_size, &file_end) || file_end > size)
            return "segment data lies outside the bundle";
        if (s.mem_size < s.file_size) return "segment mem_size is smaller than file_size";
        if (s.kind == MQ8B_SEG_EL2_STUB) {
            if (++el2_count > 1) return "more than one EL2 stub segment";
            if (s.file_size == 0) return "EL2 stub segment has no data";
            if (s.load_offset != 0) return "EL2 stub segment has a load_offset";
            if (s.mem_size > MQ8B_MAX_EL2_BYTES) return "EL2 stub segment is too large";
            continue;
        }
        if (s.kind != MQ8B_SEG_MANAGED) return "unknown segment kind";
        if (s.load_offset & 0xfffULL) return "managed segment is not 4 KiB aligned";
        if (!add_ok(s.load_offset, s.mem_size, &load_end) || load_end > h->mem_size)
            return "managed segment extends past mem_size";
        for (uint32_t j = 0; j < i; ++j) {
            struct mq8b_segment o = mq8b_segment_at(bundle, j);
            if (o.kind != MQ8B_SEG_MANAGED) continue;
            if (s.load_offset < o.load_offset + o.mem_size && o.load_offset < load_end)
                return "managed segments overlap";
        }
    }
    if (el2_count != 1) return "bundle has no EL2 stub segment";
    return 0;
}

/* Nonzero if [off, off + len) lies inside a managed segment's first `use_file ? file_size : mem_size` bytes. */
static int in_managed(const uint8_t *bundle, const struct mq8b_bundle_header *h, uint64_t off, uint64_t len,
                      int use_file) {
    for (uint32_t i = 0; i < h->segment_count; ++i) {
        struct mq8b_segment s = mq8b_segment_at(bundle, i);
        if (s.kind != MQ8B_SEG_MANAGED) continue;
        uint64_t limit = use_file ? s.file_size : s.mem_size;
        if (off >= s.load_offset && off - s.load_offset <= limit && len <= limit - (off - s.load_offset))
            return 1;
    }
    return 0;
}

const char *mq8b_validate(const uint8_t *bundle, uint64_t size) {
    if (size < sizeof(struct mq8b_bundle_header)) return "bundle is smaller than its header";
    struct mq8b_bundle_header h = mq8b_header(bundle);
    if (h.magic != MQ8B_BUNDLE_MAGIC) return "bad bundle magic";
    if (h.version != MQ8B_ABI_VERSION) return "unsupported bundle version";
    if (h.header_size != sizeof(h)) return "unexpected bundle header size";
    if (h.segment_count == 0 || h.segment_count > MQ8B_MAX_SEGMENTS) return "bad segment count";
    if (h.fixup_count > MQ8B_MAX_FIXUPS) return "too many fixups";
    uint64_t tables = sizeof(h) + (uint64_t)h.segment_count * sizeof(struct mq8b_segment) +
                      (uint64_t)h.fixup_count * sizeof(struct mq8b_fixup);
    if (tables > size) return "segment or fixup table lies outside the bundle";
    if (h.console_kind > MQ8B_CONSOLE_GENI) return "unknown console kind";
    if (h.console_kind != MQ8B_CONSOLE_NONE && h.console_base == 0) return "console has no base address";
    if (h.wdt_mode > MQ8B_WDT_DISABLE) return "unknown watchdog mode";
    if (h.cpu_aff_shift != 0 && h.cpu_aff_shift != 8) return "unsupported MPIDR affinity shift";
    if ((h.wdt_mode == MQ8B_WDT_NONE) != (h.wdt_base == 0) || (h.wdt_base & 0xfffULL))
        return "watchdog base does not match its mode";
    if (h.gic_relay > MQ8B_RELAY_FORCE) return "unknown GIC relay mode";
    if ((h.gic_relay == MQ8B_RELAY_OFF) != (h.gicr_base == 0) || (h.gicr_base == 0) != (h.gicr_size == 0) ||
        (h.gicr_base & 0xffffULL) || (h.gicr_size % 0x20000ULL) || h.gicr_size > 0x10000000ULL ||
        h.gicr_base + h.gicr_size < h.gicr_base)
        return "GIC redistributor region does not match the relay mode";
    if (h.pcie_smmu_mode > MQ8B_PSMMU_BYPASS) return "unknown PCIe SMMU mode";
    if ((h.pcie_smmu_mode == MQ8B_PSMMU_NONE) != (h.pcie_smmu_base == 0) || (h.pcie_smmu_base & 0xffffULL))
        return "PCIe SMMU base does not match its mode";
    if (h.usb_sid > 0xffffU || h.usb_reserved != 0) return "USB gadget stream ID is not a 16-bit SID";
    if (!is_pow2(h.phys_align) || h.phys_align < MQ8B_XNU_PAGE)
        return "phys_align is not a power of two >= 16 KiB";
    if (h.mem_size == 0 || (h.mem_size % MQ8B_XNU_PAGE) != 0)
        return "mem_size is not a nonzero multiple of 16 KiB";

    const char *err = check_segments(bundle, size, &h);
    if (err) return err;
    if ((h.kernel_entry_offset & 3ULL) || !in_managed(bundle, &h, h.kernel_entry_offset, 4, 1))
        return "kernel entry is not inside managed segment data";
    if ((h.boot_args_offset & 7ULL) || !in_managed(bundle, &h, h.boot_args_offset, 8, 0))
        return "boot_args is not inside a managed segment";

    for (uint32_t i = 0; i < h.fixup_count; ++i) {
        struct mq8b_fixup f = fixup_at(bundle, &h, i);
        if (f.kind < MQ8B_FIX_PHYS || f.kind > MQ8B_FIX_WIFI_DMA) return "unknown fixup kind";
        if (f.segment >= h.segment_count) return "fixup names a missing segment";
        if (f.width != 4 && f.width != 8) return "fixup width is not 4 or 8";
        if (f.reserved != 0) return "fixup reserved field is not zero";
        struct mq8b_segment s = mq8b_segment_at(bundle, f.segment);
        if (f.offset > s.mem_size || f.width > s.mem_size - f.offset) return "fixup lies outside its segment";
    }
    return 0;
}

size_t mq8b_merge_regions(struct mq8b_region *r, size_t count) {
    for (size_t i = 1; i < count; ++i) {
        struct mq8b_region key = r[i];
        size_t j = i;
        while (j > 0 && r[j - 1].start > key.start) {
            r[j] = r[j - 1];
            --j;
        }
        r[j] = key;
    }
    size_t out = 0;
    for (size_t i = 0; i < count; ++i) {
        if (r[i].size == 0 || r[i].start > UINT64_MAX - r[i].size) continue;
        if (out > 0) {
            struct mq8b_region *last = &r[out - 1];
            uint64_t last_end = last->start + last->size;
            if (r[i].start <= last_end) {
                uint64_t end = r[i].start + r[i].size;
                if (end > last_end) last->size = end - last->start;
                continue;
            }
        }
        r[out++] = r[i];
    }
    return out;
}

size_t mq8b_subtract_regions(struct mq8b_region *r, size_t count, size_t cap, const struct mq8b_region *holes,
                             size_t nholes) {
    for (size_t h = 0; h < nholes; ++h) {
        if (holes[h].size == 0 || holes[h].start > UINT64_MAX - holes[h].size - 0xfff) continue;
        uint64_t lo = holes[h].start & ~0xfffULL, hi = (holes[h].start + holes[h].size + 0xfff) & ~0xfffULL;
        for (size_t i = 0; i < count;) {
            uint64_t start = r[i].start, end = start + r[i].size;
            if (hi <= start || lo >= end) {
                ++i;
                continue;
            }
            if (lo > start && hi < end) { /* hole in the middle: keep the head here, append the tail */
                if (count == cap) return (size_t)-1;
                r[count++] = (struct mq8b_region){.start = hi, .size = end - hi};
                r[i++].size = lo - start;
            } else if (lo > start) {
                r[i++].size = lo - start;
            } else if (hi < end) {
                r[i++] = (struct mq8b_region){.start = hi, .size = end - hi};
            } else {
                r[i] = r[--count]; /* swallowed; re-examine the entry moved here */
            }
        }
    }
    return mq8b_merge_regions(r, count);
}

int mq8b_place(const struct mq8b_region *regions, size_t count, uint64_t mem_size, uint64_t align,
               uint64_t virt_base, uint64_t *phys_base) {
    if (!is_pow2(align) || mem_size == 0) return -1;
    for (size_t i = 0; i < count; ++i) {
        uint64_t start = regions[i].start, end, p, p_end;
        if (!add_ok(start, regions[i].size, &end)) continue;
        if (!add_ok(start, (virt_base - start) & (align - 1), &p)) continue;
        if (!add_ok(p, mem_size, &p_end) || p_end > end) continue;
        *phys_base = p;
        return 0;
    }
    return -1;
}

uint64_t mq8b_place_below(const struct mq8b_region *regions, size_t count, uint64_t size, uint64_t align,
                          uint64_t limit) {
    uint64_t best = 0;
    if (!is_pow2(align) || size == 0) return 0;
    for (size_t i = 0; i < count; ++i) {
        uint64_t end;
        if (!add_ok(regions[i].start, regions[i].size, &end)) continue;
        if (end > limit) end = limit;
        if (end < size) continue;
        const uint64_t p = (end - size) & ~(align - 1);
        if (p >= regions[i].start && p > best) best = p;
    }
    return best;
}

uint64_t mq8b_fixup_value(uint32_t kind, const struct mq8b_runtime *rt) {
    if (kind >= MQ8B_FIX_ETH0_BAR0 && kind <= MQ8B_FIX_ETH1_BAR4_SIZE)
        return rt->eth[(kind - MQ8B_FIX_ETH0_BAR0) / 4][(kind - MQ8B_FIX_ETH0_BAR0) % 4];
    switch (kind) {
    case MQ8B_FIX_PHYS:
        return rt->phys_base;
    case MQ8B_FIX_TIMEBASE:
        return rt->timebase;
    case MQ8B_FIX_FB_BASE:
        return rt->fb_base;
    case MQ8B_FIX_FB_SIZE:
        return rt->fb_size;
    case MQ8B_FIX_FB_STRIDE:
        return rt->fb_stride;
    case MQ8B_FIX_FB_WIDTH:
        return rt->fb_width;
    case MQ8B_FIX_FB_HEIGHT:
        return rt->fb_height;
    case MQ8B_FIX_FB_DEPTH:
        return rt->fb_depth;
    case MQ8B_FIX_NVME_BAR0:
        return rt->nvme_bar0;
    case MQ8B_FIX_NVME_BAR0_SIZE:
        return rt->nvme_bar0_size;
    case MQ8B_FIX_USB_DMA:
        return rt->usb_dma;
    case MQ8B_FIX_WIFI_BAR0:
        return rt->wifi_bar0;
    case MQ8B_FIX_WIFI_BAR0_SIZE:
        return rt->wifi_bar0_size;
    case MQ8B_FIX_WIFI_DMA:
        return rt->wifi_dma;
    case MQ8B_FIX_AUDIO_BUF:
        return rt->audio_buf;
    default: /* MQ8B_FIX_FB_PRESENT; other kinds were rejected by mq8b_validate */
        return rt->fb_base != 0;
    }
}

void mq8b_rt_set_nvme(struct mq8b_runtime *rt, const struct mq8b_nvme *first) {
    rt->nvme_bar0 = first ? first->bar0 : 0;
    rt->nvme_bar0_size = first ? first->bar0_size : 0;
}

void mq8b_rt_set_eth(struct mq8b_runtime *rt, const struct mq8b_eth *fn0, const struct mq8b_eth *fn1) {
    const struct mq8b_eth *fn[2] = {fn0, fn1};
    for (int i = 0; i < 2; ++i) {
        rt->eth[i][0] = fn[i] ? fn[i]->bar0 : 0;
        rt->eth[i][1] = fn[i] ? fn[i]->bar0_size : 0;
        rt->eth[i][2] = fn[i] ? fn[i]->bar4 : 0;
        rt->eth[i][3] = fn[i] ? fn[i]->bar4_size : 0;
    }
}

int mq8b_fixup_find(const uint8_t *bundle, uint32_t kind, uint32_t *segment, uint64_t *offset) {
    struct mq8b_bundle_header h = mq8b_header(bundle);
    for (uint32_t i = 0; i < h.fixup_count; ++i) {
        struct mq8b_fixup f = fixup_at(bundle, &h, i);
        if (f.kind != kind) continue;
        *segment = f.segment;
        *offset = f.offset;
        return 1;
    }
    return 0;
}

uint64_t mq8b_unix_time(const uint8_t t[16]) {
    static const uint16_t before[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const uint32_t year = t[0] | (uint32_t)t[1] << 8, month = t[2], day = t[3];
    if (year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31 || t[4] > 23 || t[5] > 59 ||
        t[6] > 59)
        return 0;
    const uint32_t past = year - 1; /* full years, for the leap days in them */
    const int leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    const uint64_t leap_days = (past / 4 - past / 100 + past / 400) - (1969 / 4 - 1969 / 100 + 1969 / 400);
    const uint64_t days = (year - 1970) * 365ULL + leap_days +
                          before[month - 1] + (leap && month > 2) + day - 1;
    const uint64_t s = days * 86400 + t[4] * 3600ULL + t[5] * 60ULL + t[6];
    const int zone = (int16_t)(t[12] | t[13] << 8); /* minutes to add for UTC; 0x7ff = unspecified */
    if (zone < -1440 || zone > 1440) return s;
    const int64_t utc = (int64_t)s + zone * 60;
    return utc < 0 ? 0 : (uint64_t)utc;
}

const char *mq8b_apply_fixups(const uint8_t *bundle, uint8_t *const *seg_dest,
                              const struct mq8b_runtime *rt) {
    struct mq8b_bundle_header h = mq8b_header(bundle);
    for (uint32_t i = 0; i < h.fixup_count; ++i) {
        struct mq8b_fixup f = fixup_at(bundle, &h, i);
        uint64_t v;
        if (f.kind == MQ8B_FIX_UNIX_TIME)
            v = rt->unix_time > f.addend ? rt->unix_time : f.addend;
        else if (!add_ok(mq8b_fixup_value(f.kind, rt), f.addend, &v))
            return "fixup value overflows 64 bits";
        if (f.width == 4 && v > 0xffffffffULL) return "fixup value does not fit in 4 bytes";
        uint8_t *dst = seg_dest[f.segment] + f.offset;
        for (uint8_t b = 0; b < f.width; ++b)
            dst[b] = (uint8_t)(v >> (8 * b));
    }
    return 0;
}

static int overlaps(uint64_t a, uint64_t a_size, uint64_t b, uint64_t b_size) {
    return a < b + b_size && b < a + a_size;
}

int mq8b_fb_for_macos(uint32_t pixel_format) {
    return pixel_format == 1u; /* EFI_PIXEL_BGRX_8BPC */
}

const char *mq8b_fb_usable(const struct mq8b_runtime *rt, uint64_t mem_size, uint64_t stub_pa,
                           uint64_t stub_bytes) {
    if (rt->fb_base == 0) return "no framebuffer";
    if (rt->fb_depth != 32) return "not 32 bpp";
    if (rt->fb_width == 0 || rt->fb_height == 0 || rt->fb_width > UINT32_MAX / 4 ||
        rt->fb_height > UINT32_MAX || rt->fb_stride > UINT32_MAX || (rt->fb_stride & 3) ||
        rt->fb_stride / 4 < rt->fb_width)
        return "bad geometry";
    if ((rt->fb_base & 3) || rt->fb_size == 0 || rt->fb_base > UINT64_MAX - rt->fb_size)
        return "bad base or size";
    if (rt->fb_height > rt->fb_size / rt->fb_stride) return "geometry exceeds the framebuffer size";
    if (overlaps(rt->fb_base, rt->fb_size, rt->phys_base, mem_size)) return "overlaps the managed range";
    if (overlaps(rt->fb_base, rt->fb_size, stub_pa, stub_bytes)) return "overlaps the EL2 stub";
    return NULL;
}

/* --- flattened device tree: locate a node's registers (gates G8, G9) --- */

#define FDT_MAGIC 0xd00dfeedU
#define FDT_BEGIN_NODE 1U
#define FDT_END_NODE 2U
#define FDT_PROP 3U
#define FDT_NOP 4U
#define FDT_END 9U
#define FDT_MAX_DEPTH 16

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* Reads `cells` (1 or 2) big-endian cells; returns -1 for other widths. */
static int fdt_cells(const uint8_t *p, uint32_t cells, uint64_t *v) {
    if (cells == 1)
        *v = be32(p);
    else if (cells == 2)
        *v = (uint64_t)be32(p) << 32 | be32(p + 4);
    else
        return -1;
    return 0;
}

static int str_eq(const uint8_t *s, uint64_t avail, const char *lit) {
    uint64_t i = 0;
    for (; lit[i]; ++i)
        if (i >= avail || s[i] != (uint8_t)lit[i]) return 0;
    return i < avail && s[i] == 0;
}

static int stringlist_has(const uint8_t *v, uint32_t len, const char *lit) {
    uint32_t i = 0;
    while (i < len) {
        if (str_eq(v + i, len - i, lit)) return 1;
        while (i < len && v[i])
            ++i;
        ++i;
    }
    return 0;
}

struct fdt_node {
    uint32_t addr_cells, size_cells; /* for this node's children */
    const uint8_t *ranges, *reg;
    uint32_t ranges_len, reg_len;
    int match, identity; /* identity: this node's own address space maps 1:1 to the CPU's */
};

/* Whether node n's ranges translate child addresses to identical parent addresses. */
static int fdt_ranges_identity(const struct fdt_node *n, const struct fdt_node *parent) {
    if (!n->ranges || n->ranges_len == 0) return n->ranges != NULL;
    if (n->addr_cells > 2 || parent->addr_cells > 2 || n->size_cells > 2) return 0;
    uint32_t entry = (n->addr_cells + parent->addr_cells + n->size_cells) * 4U;
    if (entry == 0 || n->ranges_len % entry) return 0;
    for (uint32_t off = 0; off < n->ranges_len; off += entry) {
        uint64_t child, par;
        if (fdt_cells(n->ranges + off, n->addr_cells, &child) ||
            fdt_cells(n->ranges + off + n->addr_cells * 4U, parent->addr_cells, &par) || child != par)
            return 0;
    }
    return 1;
}

struct fdt_errors {
    const char *none, *behind_ranges, *no_reg;
};

/* reg entry `index` (address, and its size when len is not NULL) of the first node matching compatible. */
static const char *fdt_find_reg_at(const uint8_t *fdt, uint64_t size, const char *compatible, const char *exclude,
                                   const struct fdt_errors *e, uint32_t index, uint64_t *base, uint64_t *len) {
    if (!fdt || size < 40 || be32(fdt) != FDT_MAGIC) return "not an FDT";
    uint64_t total = be32(fdt + 4), so = be32(fdt + 8), str = be32(fdt + 12);
    uint64_t str_size = be32(fdt + 32), so_size = be32(fdt + 36);
    if (total > size || so % 4 || so + so_size > total || str + str_size > total)
        return "FDT header out of bounds";
    struct fdt_node nodes[FDT_MAX_DEPTH + 1];
    nodes[0] = (struct fdt_node){.addr_cells = 2, .size_cells = 1, .identity = 1};
    uint32_t depth = 0;
    uint64_t pos = so, end = so + so_size;
    while (pos + 4 <= end) {
        uint32_t tok = be32(fdt + pos);
        pos += 4;
        if (tok == FDT_BEGIN_NODE) {
            if (depth == FDT_MAX_DEPTH) return "FDT nested too deeply";
            if (depth > 0) {
                struct fdt_node *p = &nodes[depth];
                p->identity =
                    nodes[depth - 1].identity && (depth == 1 || fdt_ranges_identity(p, &nodes[depth - 1]));
            }
            while (pos < end && fdt[pos])
                ++pos;
            if (pos >= end) return "FDT node name runs past the structure block";
            pos = (pos + 4) & ~3ULL;
            nodes[++depth] = (struct fdt_node){.addr_cells = 2, .size_cells = 1};
        } else if (tok == FDT_PROP) {
            if (depth == 0 || pos + 8 > end) return "FDT property outside a node";
            uint32_t len = be32(fdt + pos), name = be32(fdt + pos + 4);
            pos += 8;
            if (len > end - pos || name >= str_size) return "FDT property out of bounds";
            const uint8_t *v = fdt + pos, *nm = fdt + str + name;
            uint64_t nm_avail = str_size - name;
            struct fdt_node *n = &nodes[depth];
            if (str_eq(nm, nm_avail, "#address-cells") && len == 4)
                n->addr_cells = be32(v);
            else if (str_eq(nm, nm_avail, "#size-cells") && len == 4)
                n->size_cells = be32(v);
            else if (str_eq(nm, nm_avail, "ranges"))
                n->ranges = v, n->ranges_len = len;
            else if (str_eq(nm, nm_avail, "reg"))
                n->reg = v, n->reg_len = len;
            else if (str_eq(nm, nm_avail, "compatible"))
                n->match = stringlist_has(v, len, compatible) && !(exclude && stringlist_has(v, len, exclude));
            pos = (pos + len + 3) & ~3ULL;
        } else if (tok == FDT_END_NODE) {
            if (depth == 0) return "unbalanced FDT end node";
            struct fdt_node *n = &nodes[depth], *parent = &nodes[depth - 1];
            /* children of node `parent` live in its address space; identity was set when the first child began */
            int parent_identity = depth == 1 || parent->identity;
            if (n->match) {
                if (!parent_identity) return e->behind_ranges;
                const uint32_t ac = parent->addr_cells, sc = parent->size_cells;
                const uint64_t entry = (uint64_t)(ac + sc) * 4U, at = entry * index;
                if (!n->reg || n->reg_len < at + (len ? entry : ac * 4U) || fdt_cells(n->reg + at, ac, base) ||
                    (len && fdt_cells(n->reg + at + ac * 4U, sc, len)))
                    return e->no_reg;
                return NULL;
            }
            --depth;
        } else if (tok == FDT_END) {
            break;
        } else if (tok != FDT_NOP) {
            return "unknown FDT token";
        }
    }
    return e->none;
}

static const char *fdt_find_reg(const uint8_t *fdt, uint64_t size, const char *compatible, const char *exclude,
                                const struct fdt_errors *e, uint64_t *base) {
    return fdt_find_reg_at(fdt, size, compatible, exclude, e, 0, base, NULL);
}

const char *mq8b_fdt_find_reg(const uint8_t *fdt, uint64_t size, const char *compatible, const char *exclude,
                              uint64_t *base) {
    static const struct fdt_errors e = {MQ8B_FDT_NOT_FOUND, "node sits behind a non-identity ranges",
                                        "node has no usable reg"};
    return fdt_find_reg(fdt, size, compatible, exclude, &e, base);
}

const char *mq8b_fdt_reserved_memory(const uint8_t *fdt, uint64_t size, struct mq8b_region *out, size_t cap,
                                     size_t *count) {
    *count = 0;
    if (!fdt || size < 40 || be32(fdt) != FDT_MAGIC) return "not an FDT";
    uint64_t total = be32(fdt + 4), so = be32(fdt + 8), str = be32(fdt + 12);
    uint64_t str_size = be32(fdt + 32), so_size = be32(fdt + 36);
    if (total > size || so % 4 || so + so_size > total || str + str_size > total) return "FDT header out of bounds";
    uint32_t depth = 0, in_rsv = 0, ac = 2, sc = 1;
    uint64_t pos = so, end = so + so_size;
    while (pos + 4 <= end) {
        uint32_t tok = be32(fdt + pos);
        pos += 4;
        if (tok == FDT_BEGIN_NODE) {
            uint64_t name = pos;
            while (pos < end && fdt[pos])
                ++pos;
            if (pos >= end) return "FDT node name runs past the structure block";
            ++depth;
            if (depth == 2 && str_eq(fdt + name, pos + 1 - name, "reserved-memory")) in_rsv = 1, ac = 2, sc = 1;
            pos = (pos + 4) & ~3ULL;
        } else if (tok == FDT_PROP) {
            if (depth == 0 || pos + 8 > end) return "FDT property outside a node";
            uint32_t len = be32(fdt + pos), name = be32(fdt + pos + 4);
            pos += 8;
            if (len > end - pos || name >= str_size) return "FDT property out of bounds";
            const uint8_t *v = fdt + pos, *nm = fdt + str + name;
            uint64_t nm_avail = str_size - name;
            if (in_rsv && depth == 2 && len == 4 && str_eq(nm, nm_avail, "#address-cells")) ac = be32(v);
            if (in_rsv && depth == 2 && len == 4 && str_eq(nm, nm_avail, "#size-cells")) sc = be32(v);
            if (in_rsv && depth == 3 && str_eq(nm, nm_avail, "reg")) {
                uint32_t entry = (ac + sc) * 4;
                if (ac < 1 || ac > 2 || sc < 1 || sc > 2 || len == 0 || len % entry)
                    return "/reserved-memory reg is malformed";
                for (uint32_t off = 0; off < len; off += entry) {
                    if (*count == cap) return "too many /reserved-memory regions";
                    struct mq8b_region *r = &out[(*count)++];
                    fdt_cells(v + off, ac, &r->start);
                    fdt_cells(v + off + ac * 4, sc, &r->size);
                }
            }
            pos = (pos + len + 3) & ~3ULL;
        } else if (tok == FDT_END_NODE) {
            if (depth == 0) return "unbalanced FDT end node";
            if (depth == 2) in_rsv = 0;
            --depth;
        } else if (tok == FDT_END) {
            break;
        } else if (tok != FDT_NOP) {
            return "unknown FDT token";
        }
    }
    return NULL;
}

int mq8b_fdt_root_compatible(const uint8_t *fdt, uint64_t size, const char *compatible) {
    if (!fdt || size < 40 || be32(fdt) != FDT_MAGIC) return 0;
    uint64_t total = be32(fdt + 4), so = be32(fdt + 8), str = be32(fdt + 12);
    uint64_t str_size = be32(fdt + 32), so_size = be32(fdt + 36);
    if (total > size || so % 4 || so + so_size > total || str + str_size > total) return 0;
    uint64_t pos = so, end = so + so_size;
    if (pos + 4 > end || be32(fdt + pos) != FDT_BEGIN_NODE) return 0;
    for (pos += 4; pos < end && fdt[pos]; ++pos) {
    }
    pos = (pos + 4) & ~3ULL;
    while (pos + 4 <= end) { /* the root's own properties come before its first child */
        uint32_t tok = be32(fdt + pos);
        pos += 4;
        if (tok == FDT_NOP) continue;
        if (tok != FDT_PROP || pos + 8 > end) return 0;
        uint32_t len = be32(fdt + pos), name = be32(fdt + pos + 4);
        pos += 8;
        if (len > end - pos || name >= str_size) return 0;
        if (str_eq(fdt + str + name, str_size - name, "compatible")) return stringlist_has(fdt + pos, len, compatible);
        pos = (pos + len + 3) & ~3ULL;
    }
    return 0;
}

const char *mq8b_fdt_gicv3_dist(const uint8_t *fdt, uint64_t size, uint64_t *gicd) {
    static const struct fdt_errors e = {"no arm,gic-v3 node", "GICv3 node sits behind a non-identity ranges",
                                        "GICv3 node has no usable reg"};
    return fdt_find_reg(fdt, size, "arm,gic-v3", NULL, &e, gicd);
}

const char *mq8b_fdt_gicv3_redist(const uint8_t *fdt, uint64_t size, uint64_t *base, uint64_t *len) {
    static const struct fdt_errors e = {"no arm,gic-v3 node", "GICv3 node sits behind a non-identity ranges",
                                        "GICv3 node has no redistributor reg"};
    return fdt_find_reg_at(fdt, size, "arm,gic-v3", NULL, &e, 1, base, len);
}

const char *mq8b_gicr_covers(uint64_t fw_base, uint64_t fw_len, uint64_t base, uint64_t len) {
    if (!fw_len || !len) return "empty GICR range";
    if (fw_base + fw_len < fw_base || base + len < base || base < fw_base || base + len > fw_base + fw_len)
        return "the bundle's GICR range is not inside the firmware's";
    return NULL;
}

/* --- SMMU state (gate G9) --- */

#define SMMUV3_CR0_SMMUEN (1U << 0)
#define SMMUV3_GBPA_ABORT (1U << 20)

const char *mq8b_smmu500_route(uint32_t scr0, const uint32_t *smr, const uint32_t *s2cr, uint32_t count,
                               uint16_t sid, uint32_t *kind, int32_t *index) {
    *index = -1;
    if (scr0 & SMMU500_SCR0_CLIENTPD) {
        *kind = MQ8B_SMMU_BYPASS;
        return NULL;
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!mq8b_smr_matches(scr0, smr[i], s2cr[i], sid)) continue;
        if (*index >= 0) return "stream matches more than one SMR";
        *index = (int32_t)i;
    }
    if (*index < 0) {
        *kind = (scr0 & SMMU500_SCR0_USFCFG) ? MQ8B_SMMU_FAULT : MQ8B_SMMU_BYPASS;
        return NULL;
    }
    uint32_t type = (s2cr[*index] >> 16) & 3U;
    if (type == 3) return "S2CR TYPE is reserved";
    *kind = type; /* 0 translate, 1 bypass, 2 fault: the MQ8B_SMMU_* values */
    return NULL;
}

int mq8b_el_gate_ok(uint64_t current_el) {
    return current_el == 1 || current_el == 2;
}

const char *mq8b_dwc3_mode(uint32_t gctl) {
    static const char *const modes[] = {"unset", "host", "device", "otg"};
    return modes[(gctl >> 12) & 3U];
}

const char *mq8b_dwc3_speed(uint32_t dsts, char buf[8]) {
    static const char *const names[] = {"hs", "fs", 0, 0, "ss", "ssp", 0, 0};
    uint32_t spd = dsts & 7U;
    if (names[spd]) return names[spd];
    const char *p = "speed";
    for (int i = 0; i < 5; ++i)
        buf[i] = p[i];
    buf[5] = (char)('0' + spd);
    buf[6] = 0;
    return buf;
}

int mq8b_bar0_cpu(uint32_t cfg_lo, uint32_t cfg_hi, uint64_t range_min, uint64_t xlat, uint64_t *cpu) {
    if (cfg_lo & 1u) return MQ8B_BAR_MISMATCH; /* an I/O BAR */
    const uint64_t device = ((cfg_lo & 6u) == 4u ? (uint64_t)cfg_hi << 32 : 0) | (cfg_lo & ~0xfu);
    *cpu = device - xlat;
    if (range_min == *cpu) return MQ8B_BAR_OK;
    /* a pre-2.7 firmware reports the device address in AddrRangeMin */
    return xlat && range_min == device ? MQ8B_BAR_CORRECTED : MQ8B_BAR_MISMATCH;
}

uint32_t mq8b_smmuv3_global(uint32_t cr0, uint32_t gbpa) {
    if (cr0 & SMMUV3_CR0_SMMUEN) return MQ8B_SMMU_TRANSLATE;
    return (gbpa & SMMUV3_GBPA_ABORT) ? MQ8B_SMMU_FAULT : MQ8B_SMMU_BYPASS;
}
