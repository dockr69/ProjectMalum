#include "q8b_layout.h"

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
        if (f.kind < MQ8B_FIX_PHYS || f.kind > MQ8B_FIX_FB_PRESENT) return "unknown fixup kind";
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

static uint64_t fixup_value(uint32_t kind, const struct mq8b_runtime *rt) {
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
    default: /* MQ8B_FIX_FB_PRESENT; other kinds were rejected by mq8b_validate */
        return rt->fb_base != 0;
    }
}

const char *mq8b_apply_fixups(const uint8_t *bundle, uint8_t *const *seg_dest,
                              const struct mq8b_runtime *rt) {
    struct mq8b_bundle_header h = mq8b_header(bundle);
    for (uint32_t i = 0; i < h.fixup_count; ++i) {
        struct mq8b_fixup f = fixup_at(bundle, &h, i);
        uint64_t v;
        if (!add_ok(fixup_value(f.kind, rt), f.addend, &v)) return "fixup value overflows 64 bits";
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
