/* Bundle validation, physical placement and fixup application for the Q8B UEFI loader.
 * Free of UEFI and libc dependencies so the host tests can run the exact same code.
 */
#ifndef MALUM_Q8B_LAYOUT_H
#define MALUM_Q8B_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "q8b_abi.h"
#include "q8b_gpucc.h"

#define MQ8B_MAX_SEGMENTS 16U
#define MQ8B_MAX_FIXUPS 4096U
#define MQ8B_MAX_EL2_BYTES (16ULL << 20)
#define MQ8B_XNU_PAGE 0x4000ULL
/* The audio DSP's sample buffer: one page of XNU's, so that nothing else is mapped with it. The DSP's addresses have
 * 32 bits of memory and the stream index above them (Linux q6apm-dai.c), and XNU's memory starts at 5 GiB. */
#define MQ8B_AUDIO_BUF_BYTES MQ8B_XNU_PAGE
/* DMA rings and buffers of the MT7925, which addresses 32 bits (mt7925_dma.hpp kPoolBytes) */
#define MQ8B_WIFI_DMA_BYTES 0x40000ULL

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
    uint64_t nvme_bar0, nvme_bar0_size; /* set through mq8b_rt_set_nvme */
    uint64_t usb_dma; /* MQ8B_FIX_USB_DMA: 1 when the gadget's stream will bypass apps_smmu */
    uint64_t audio_buf; /* MQ8B_FIX_AUDIO_BUF */
    uint64_t unix_time; /* UEFI GetTime in UTC seconds, 0 if it has none */
    uint64_t eth[2][4]; /* per TC956x function: BAR0, BAR0 size, BAR4, BAR4 size (mq8b_rt_set_eth) */
    uint64_t wifi_bar0, wifi_bar0_size, wifi_dma; /* MT7925 (g10_wifi_inventory) */
};

/* UTC seconds since 1970 for a UEFI EFI_TIME (16 bytes, little-endian; an unspecified time zone counts as UTC), 0 if
 * it is no valid date from 1970 on. */
uint64_t mq8b_unix_time(const uint8_t t[16]);

/* An NVMe controller (class 01/08/02) as UEFI enumerated it (gate G10). bar0 is a CPU physical address. */
struct mq8b_nvme {
    uint64_t bar0, bar0_size;
    uint32_t seg, bus, dev, fn;
    uint16_t vendor, device;
};

/* Records the controller handed to XNU; with first == NULL both NVMe fixup values are 0. */
void mq8b_rt_set_nvme(struct mq8b_runtime *rt, const struct mq8b_nvme *first);

/* A TC956x Ethernet function (1179:0220) as UEFI enumerated it (gate G10); BARs are CPU physical addresses. */
struct mq8b_eth {
    uint64_t bar0, bar0_size, bar4, bar4_size;
    uint32_t seg, bus, dev, fn;
};

/* Records functions 0 and 1 for fixups 13..20; a NULL function gives zeros. */
void mq8b_rt_set_eth(struct mq8b_runtime *rt, const struct mq8b_eth *fn0, const struct mq8b_eth *fn1);

/* The highest `align`-aligned address of `size` free bytes that end at or below `limit`, or 0. */
uint64_t mq8b_place_below(const struct mq8b_region *regions, size_t count, uint64_t size, uint64_t align,
                          uint64_t limit);

/* The value a fixup of `kind` (before its addend) gets from rt. */
uint64_t mq8b_fixup_value(uint32_t kind, const struct mq8b_runtime *rt);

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
/* The segment and offset of the first fixup of `kind`; 0 if the bundle has none. */
int mq8b_fixup_find(const uint8_t *bundle, uint32_t kind, uint32_t *segment, uint64_t *offset);
const char *mq8b_apply_fixups(const uint8_t *bundle, uint8_t *const *seg_dest, const struct mq8b_runtime *rt);

/* Returns NULL if rt's GOP framebuffer can carry the EL2 stub's text console: 32 bpp, geometry that fits
 * fb_size and 32-bit fields, and no overlap with [phys_base, phys_base + mem_size) or with the stub's
 * allocation [stub_pa, stub_pa + stub_bytes). Else a static reason; the loader then passes no framebuffer. */
const char *mq8b_fb_usable(const struct mq8b_runtime *rt, uint64_t mem_size, uint64_t stub_pa,
                           uint64_t stub_bytes);

/* 1 if a GOP framebuffer of this EFI pixel format may become the macOS display: only BGRX
 * (PixelBlueGreenRedReserved8BitPerColor), because the kext and WindowServer write BGRA. An RGBX buffer would
 * show red and blue swapped; the loader keeps it for the stub's grey screen console only. */
int mq8b_fb_for_macos(uint32_t pixel_format);

/* Finds the first node compatible with `compatible` and not with `exclude` (NULL: no exclusion) in a
 * flattened device tree of `size` bytes and stores the CPU physical address of its first reg entry. Every
 * ancestor's ranges must be empty or identity, so the reg address is the physical one. Returns NULL on
 * success or a static reason, MQ8B_FDT_NOT_FOUND when no node matches. */
#define MQ8B_FDT_NOT_FOUND "no node with that compatible"
const char *mq8b_fdt_find_reg(const uint8_t *fdt, uint64_t size, const char *compatible, const char *exclude,
                              uint64_t *base);

/* mq8b_fdt_find_reg for "arm,gic-v3": the distributor (gate G8). */
/* Every reg entry of the /reserved-memory children (dynamic ones without reg are skipped), in the cell sizes
 * of /reserved-memory. NULL on success with *count entries in out, else the reason. */
const char *mq8b_fdt_reserved_memory(const uint8_t *fdt, uint64_t size, struct mq8b_region *out, size_t cap,
                                     size_t *count);

/* Removes every hole, widened to whole 4 KiB pages, from regions (count of cap entries used); returns the new
 * count, sorted and merged, or (size_t)-1 if splitting needs more than cap entries. */
size_t mq8b_subtract_regions(struct mq8b_region *regions, size_t count, size_t cap, const struct mq8b_region *holes,
                             size_t nholes);

/* 1 if the FDT's root node lists `compatible` (a whole string) in its compatible property, else 0. */
int mq8b_fdt_root_compatible(const uint8_t *fdt, uint64_t size, const char *compatible);
const char *mq8b_fdt_gicv3_dist(const uint8_t *fdt, uint64_t size, uint64_t *gicd);
/* The GICv3 redistributor range: the second reg entry of the arm,gic-v3 node (Linux arm,gic-v3 binding). */
const char *mq8b_fdt_gicv3_redist(const uint8_t *fdt, uint64_t size, uint64_t *base, uint64_t *len);
/* NULL if [base, base + len) lies inside [fw_base, fw_base + fw_len), else why not. The stub's GIC relay writes the
 * bundle's range, so it must be the GIC the firmware describes. */
const char *mq8b_gicr_covers(uint64_t fw_base, uint64_t fw_len, uint64_t base, uint64_t len);

/* Gate G9: where an SMMU sends a stream's DMA. */
enum { MQ8B_SMMU_TRANSLATE = 0, MQ8B_SMMU_BYPASS = 1, MQ8B_SMMU_FAULT = 2 };

/* Arm SMMUv2 (MMU-500) stream matching for `sid`, from sCR0 and `count` SMR/S2CR pairs as read. Stores the
 * route in *kind and the matching SMR in *index, or -1 when no SMR matches (the kind then follows
 * sCR0.USFCFG) or sCR0.CLIENTPD bypasses every stream. With sCR0.EXIDENABLE an SMR's ID is bits 15:0, its
 * mask bits 31:16, and its validity S2CR.EXIDVALID. Returns NULL, or a static reason when the stream matches
 * several SMRs or the S2CR type is reserved. */
const char *mq8b_smmu500_route(uint32_t scr0, const uint32_t *smr, const uint32_t *s2cr, uint32_t count,
                               uint16_t sid, uint32_t *kind, int32_t *index);

/* Gate G1 before ExitBootServices: EL2, or EL1 under the firmware's hypervisor, which hands EL2 over at
 * ExitBootServices (Radxa: BIOS Hypervisor Override = Enabled). The loader checks EL2 again after it. */
int mq8b_el_gate_ok(uint64_t current_el);

/* Gate G12, DWC3 (Linux drivers/usb/dwc3/core.h): GCTL.PRTCAPDIR (bits 13:12) as "unset", "host", "device" or
 * "otg"; DSTS.CONNECTSPD (bits 2:0) as "hs", "fs", "ss", "ssp", else "speed<n>". */
#define MQ8B_DWC3_GSNPSID 0xc120U
#define MQ8B_DWC3_GCTL 0xc110U
#define MQ8B_DWC3_DSTS 0xc70cU
#define MQ8B_QSCRATCH_HS_PHY_CTRL 0x10U
#define MQ8B_QSCRATCH_SS_PHY_CTRL 0x30U
const char *mq8b_dwc3_mode(uint32_t gctl);
const char *mq8b_dwc3_speed(uint32_t dsts, char buf[8]);

/* Arm SMMUv3 global state: SMMUEN gives TRANSLATE (per-stream STEs decide), else GBPA.ABORT gives FAULT,
 * else BYPASS. */
uint32_t mq8b_smmuv3_global(uint32_t cr0, uint32_t gbpa);

/* Gate G10: BAR0's CPU address. cfg_lo/cfg_hi are config dwords 0x10/0x14 (cfg_hi only counts for a 64-bit
 * memory BAR); range_min and xlat come from GetBarAttributes. UEFI 2.7 defines host = device - xlat. */
enum { MQ8B_BAR_OK = 0, MQ8B_BAR_CORRECTED = 1, MQ8B_BAR_MISMATCH = -1 };
int mq8b_bar0_cpu(uint32_t cfg_lo, uint32_t cfg_hi, uint64_t range_min, uint64_t xlat, uint64_t *cpu);

#endif
