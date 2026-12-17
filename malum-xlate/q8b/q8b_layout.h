/* Bundle validation, physical placement and fixup application for the Q8B UEFI loader.
 * Free of UEFI and libc dependencies so the host tests can run the exact same code.
 */
#ifndef MALUM_Q8B_LAYOUT_H
#define MALUM_Q8B_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "q8b_abi.h"

#define MQ8B_MAX_SEGMENTS 16U
#define MQ8B_MAX_FIXUPS 4096U
#define MQ8B_MAX_EL2_BYTES (16ULL << 20)
#define MQ8B_XNU_PAGE 0x4000ULL

struct mq8b_region {
    uint64_t start;
    uint64_t size;
};

/* Values the loader measures at run time; fixups read them by kind. */
struct mq8b_runtime {
    uint64_t phys_base;
    uint64_t timebase;
    uint64_t fb_base;
    uint64_t fb_size;
    uint64_t fb_stride;
    uint64_t fb_width;
    uint64_t fb_height;
    uint64_t fb_depth;
};

/* Returns NULL if `bundle` is a well-formed bundle of `size` bytes, else a static description of the
 * first violation. Every later accessor assumes a bundle that passed this check. */
const char *mq8b_validate(const uint8_t *bundle, uint64_t size);

struct mq8b_bundle_header mq8b_header(const uint8_t *bundle);
struct mq8b_segment mq8b_segment_at(const uint8_t *bundle, uint32_t index);

/* Sorts regions by start and merges overlapping or adjacent ones in place; returns the new count. */
size_t mq8b_merge_regions(struct mq8b_region *regions, size_t count);

/* Lowest phys_base inside one region such that phys_base == virt_base (mod align) and
 * [phys_base, phys_base + mem_size) fits in that region. `align` must be a power of two.
 * Returns 0 and stores the result, or -1 if no region fits. */
int mq8b_place(const struct mq8b_region *regions, size_t count, uint64_t mem_size, uint64_t align,
               uint64_t virt_base, uint64_t *phys_base);

/* Applies every fixup. seg_dest[i] is where segment i was copied (mem_size bytes). Returns NULL on
 * success or a static description of the failure (a value too wide for a 4-byte fixup). */
const char *mq8b_apply_fixups(const uint8_t *bundle, uint8_t *const *seg_dest, const struct mq8b_runtime *rt);

/* Returns NULL if rt's GOP framebuffer can carry the EL2 stub's text console: 32 bpp, geometry that fits
 * fb_size and 32-bit fields, and no overlap with [phys_base, phys_base + mem_size) or with the stub's
 * allocation [stub_pa, stub_pa + stub_bytes). Else a static reason; the loader then passes no framebuffer. */
const char *mq8b_fb_usable(const struct mq8b_runtime *rt, uint64_t mem_size, uint64_t stub_pa,
                           uint64_t stub_bytes);

/* Finds the first node compatible with "arm,gic-v3" in a flattened device tree of `size` bytes and stores
 * the CPU physical address of its first reg entry (the distributor). Every ancestor's ranges must be empty
 * or identity, so the reg address is the physical one. Returns NULL on success or a static reason. */
const char *mq8b_fdt_gicv3_dist(const uint8_t *fdt, uint64_t size, uint64_t *gicd);

#endif
