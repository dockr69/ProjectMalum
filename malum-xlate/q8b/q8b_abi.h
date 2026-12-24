/* Binary contracts between the Q8B packer (q8b_bundle.py), the UEFI loader and the EL2 stub.
 *
 * All fields are little-endian. q8b_bundle.py mirrors these layouts with struct formats, and
 * tests/test_q8b_loader.py checks both sides against each other; change them together and bump
 * the version. Offsets named *_offset are relative to phys_base unless stated otherwise.
 */
#ifndef MALUM_Q8B_ABI_H
#define MALUM_Q8B_ABI_H

#include <stdint.h>

#define MQ8B_BUNDLE_MAGIC 0x4238514dU  /* "MQ8B" */
#define MQ8B_HANDOFF_MAGIC 0x4838514dU /* "MQ8H" */
/* 2: handoff carries the GOP framebuffer; 3: APSS watchdog (G7), MPIDR layout; 4: GIC timer relay (G8);
 * 5: NVMe BAR0 fixups (G10), PCIe SMMUv3 mode; 6: USB gadget stream (apps_smmu S2CR bypass, DT dma flag);
 * 9: handoff carries the gpucc base for the stub's G11 report after ExitBootServices;
 * 10: TC956x Ethernet BAR fixups (G10).
 * Fixups 23 and 24 (MT7925 BAR0) came without a new version: only bundles with the Wi-Fi probe carry them, and an
 * older loader refuses those as an unknown fixup kind. */
#define MQ8B_ABI_VERSION 10U

enum {
    MQ8B_SEG_EL2_STUB = 1, /* loaded outside the managed range; load_offset must be 0 */
    MQ8B_SEG_MANAGED = 2,  /* copied to phys_base + load_offset */
};

/* A fixup writes `width` bytes (4 or 8) at segment + offset after the segment is copied. */
enum {
    MQ8B_FIX_PHYS = 1,      /* phys_base + addend */
    MQ8B_FIX_TIMEBASE = 2,  /* CNTFRQ_EL0 as read by the loader, + addend */
    MQ8B_FIX_FB_BASE = 3,   /* GOP framebuffer physical base (0 without GOP) */
    MQ8B_FIX_FB_SIZE = 4,   /* GOP framebuffer size in bytes */
    MQ8B_FIX_FB_STRIDE = 5, /* bytes per scanline */
    MQ8B_FIX_FB_WIDTH = 6,
    MQ8B_FIX_FB_HEIGHT = 7,
    MQ8B_FIX_FB_DEPTH = 8,   /* bits per pixel; GOP modes accepted by the loader are 32 bpp */
    MQ8B_FIX_FB_PRESENT = 9, /* 1 if a usable GOP framebuffer was found, else 0 */
    MQ8B_FIX_NVME_BAR0 = 10,      /* CPU physical base of the first UEFI-enumerated NVMe BAR0, 0 if none */
    MQ8B_FIX_NVME_BAR0_SIZE = 11, /* its size in bytes, 0 if none */
    MQ8B_FIX_USB_DMA = 12,        /* 1 when the gadget's stream reaches memory untranslated after the stub, else 0 */
    /* TC956x Ethernet function 0 and 1 (1179:0220) as UEFI enumerated them; all 0 for a missing function */
    MQ8B_FIX_ETH0_BAR0 = 13,
    MQ8B_FIX_ETH0_BAR0_SIZE = 14,
    MQ8B_FIX_ETH0_BAR4 = 15,
    MQ8B_FIX_ETH0_BAR4_SIZE = 16,
    MQ8B_FIX_ETH1_BAR0 = 17,
    MQ8B_FIX_ETH1_BAR0_SIZE = 18,
    MQ8B_FIX_ETH1_BAR4 = 19,
    MQ8B_FIX_ETH1_BAR4_SIZE = 20,
    MQ8B_FIX_AUDIO_BUF = 22, /* physical base of MQ8B_AUDIO_BUF_BYTES the audio DSP can address, 0 if none */
    MQ8B_FIX_UNIX_TIME = 21, /* the firmware's clock in UTC seconds, or the addend if that is later */
    /* MT7925 Wi-Fi BAR0 (14c3:7925). A bundle with these asks the loader to prove and hand over the card; 0 without one */
    MQ8B_FIX_WIFI_BAR0 = 23,
    MQ8B_FIX_WIFI_BAR0_SIZE = 24,
    MQ8B_FIX_WIFI_DMA = 25, /* base of MQ8B_WIFI_DMA_BYTES below 4 GiB, outside XNU's memory; 0 if none */
};

enum {
    MQ8B_CONSOLE_NONE = 0,
    MQ8B_CONSOLE_PL011 = 1,
    MQ8B_CONSOLE_GENI = 2, /* Qualcomm GENI SE already configured as a FIFO-mode UART by firmware */
};

/* What the EL2 stub does with the APSS watchdog (Qualcomm kpss-wdt layout, Linux qcom-wdt.c) right
 * after ExitBootServices. Gate G7. */
enum {
    MQ8B_WDT_NONE = 0,    /* not touched */
    MQ8B_WDT_REPORT = 1,  /* read and print WDT_EN/STS/BARK_TIME/BITE_TIME */
    MQ8B_WDT_DISABLE = 2, /* report, then WDT_EN = 0 as qcom_wdt_stop() does, and report WDT_EN again */
};

/* Whether the EL2 stub relays interrupts through the GICv3 virtual CPU interface (q8b_vgic.h), needed when
 * the GIC has two security states (GICD_CTLR.DS = 0, gate G8) and XNU's Group 0 timer FIQ cannot work. */
enum {
    MQ8B_RELAY_OFF = 0,
    MQ8B_RELAY_AUTO = 1,  /* on exactly when the loader reads DS = 0 at EL2 */
    MQ8B_RELAY_FORCE = 2, /* always on (QEMU tests of the relay; QEMU's GIC has DS = 1) */
};

/* What the EL2 stub does with the PCIe SMMUv3 (SC8280XP smmu@14f80000, "arm,smmu-v3") before XNU runs.
 * No hypervisor owns it at EL2, and XNU does not drive it, so DMA from PCIe devices passes only if it is in
 * global bypass (SMMU_CR0.SMMUEN = 0, SMMU_GBPA.ABORT = 0). Gate G9 reports the state in the probe. */
enum {
    MQ8B_PSMMU_NONE = 0,   /* not touched */
    MQ8B_PSMMU_LEAVE = 1,  /* report CR0/GBPA, change nothing */
    MQ8B_PSMMU_BYPASS = 2, /* report, then SMMUEN = 0 and GBPA.ABORT = 0 */
};

struct mq8b_bundle_header {
    uint32_t magic;
    uint32_t version;
    uint32_t header_size; /* sizeof(struct mq8b_bundle_header); segment table starts here */
    uint32_t segment_count;
    uint32_t fixup_count; /* fixup table follows the segment table */
    uint32_t console_kind;
    uint64_t console_base;
    uint64_t virt_base;           /* kernel VA that corresponds to phys_base */
    uint64_t phys_align;          /* phys_base must equal virt_base modulo this (power of two) */
    uint64_t mem_size;            /* bytes handed to XNU, starting at phys_base */
    uint64_t kernel_entry_offset; /* must fall inside a managed segment's file data */
    uint64_t boot_args_offset;    /* must fall inside a managed segment */
    uint32_t wdt_mode;            /* MQ8B_WDT_* */
    uint32_t cpu_aff_shift;       /* MPIDR of logical CPU n is n << shift: 8 (Q8B Aff1), 0 (QEMU) */
    uint64_t wdt_base;            /* APSS watchdog MMIO base; 0 exactly when wdt_mode is NONE */
    uint64_t gicr_base;           /* GICv3 redistributor region of the DT handed to XNU; 0 if relay is OFF */
    uint64_t gicr_size;
    uint32_t gic_relay;      /* MQ8B_RELAY_* */
    uint32_t pcie_smmu_mode; /* MQ8B_PSMMU_* */
    uint64_t pcie_smmu_base; /* SMMUv3 MMIO base, 64 KiB aligned; 0 exactly when pcie_smmu_mode is NONE */
    uint32_t usb_sid;        /* apps_smmu stream ID of the USB gadget's controller; 0: no gadget */
    uint32_t usb_reserved;   /* 0 */
};

struct mq8b_segment {
    uint32_t kind;
    uint32_t reserved; /* must be 0 */
    uint64_t file_offset;
    uint64_t file_size;
    uint64_t mem_size; /* >= file_size; the tail is zero-filled (file_size 0: a zeroed reservation) */
    uint64_t load_offset;
};

struct mq8b_fixup {
    uint32_t kind;
    uint16_t segment; /* index into the segment table */
    uint8_t width;    /* 4 or 8 */
    uint8_t reserved; /* must be 0 */
    uint64_t offset;  /* within the segment's mem_size */
    uint64_t addend;
};

/* Passed in x0 to the EL2 stub. Lives in the stub's allocation, outside the managed range. */
struct mq8b_handoff {
    uint32_t magic;
    uint32_t version;
    uint32_t console_kind;
    uint32_t reserved;
    uint64_t console_base;
    uint64_t kernel_entry_pa;
    uint64_t boot_args_pa;
    uint64_t phys_base;
    uint64_t mem_size;
    /* GOP framebuffer for the stub's text console (gate G6 fallback); fb_base 0 means none. The loader
     * passes it only if it is 32 bpp and lies outside the managed range and the stub (mq8b_fb_usable). */
    uint64_t fb_base;
    uint64_t fb_size;
    uint32_t fb_stride; /* bytes per scanline */
    uint32_t fb_width;
    uint32_t fb_height;
    uint32_t fb_reserved; /* 0 */
    uint64_t wdt_base;    /* copied from the bundle header */
    uint32_t wdt_mode;
    uint32_t cpu_aff_shift; /* copied from the bundle header */
    uint64_t gicr_base;     /* copied from the bundle header */
    uint64_t gicr_size;
    uint32_t gic_relay; /* resolved by the loader: 1 relay on, 0 off */
    uint32_t gic_ds;    /* 1 if the loader read GICD_CTLR.DS = 1 (Group 0 registers usable), else 0 */
    uint64_t pcie_smmu_base; /* copied from the bundle header */
    uint32_t pcie_smmu_mode;
    uint32_t pcie_smmu_reserved; /* 0 */
    /* USB gadget: apps_smmu from the firmware DTB and the gadget's stream ID (both 0 without a gadget, or when
     * the DTB has no apps_smmu and the loader set the dma cell itself). */
    uint64_t apps_smmu_base;
    uint32_t usb_sid;
    uint32_t usb_reserved; /* 0 */
    /* Address of the DT's /chosen/malum-usb dma cell (fixup 12, loaded as 0), else 0. The stub resolves the
     * stream's route in apps_smmu after ExitBootServices and sets the cell to 1 only once the stream bypasses. */
    uint64_t usb_dma_cell;
    /* Gate G11: "qcom,sc8280xp-gpucc" from the firmware DTB (only when it also has an Adreno node), else 0.
     * The stub reads the two GDSC words there after ExitBootServices, when it owns EL2. */
    uint64_t gpucc_base;
};

_Static_assert(sizeof(struct mq8b_bundle_header) == 128, "bundle header layout");
_Static_assert(sizeof(struct mq8b_segment) == 40, "segment layout");
_Static_assert(sizeof(struct mq8b_fixup) == 24, "fixup layout");
_Static_assert(sizeof(struct mq8b_handoff) == 176, "handoff layout");

#endif
