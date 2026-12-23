/* PCIe SMMUv3 global bypass (Arm IHI 0070, SMMU_CR0/CR0ACK/GBPA), shared by the EL2 stub and the host tests.
 * No hypervisor owns this SMMU at EL2 and XNU does not drive it, so PCIe DMA reaches memory only in global
 * bypass: SMMUEN = 0 and GBPA.ABORT = 0. */
#ifndef Q8B_SMMUV3_H
#define Q8B_SMMUV3_H

#include <stdint.h>

#define SMMU_CR0 0x20U
#define SMMU_CR0ACK 0x24U
#define SMMU_GBPA 0x44U
#define SMMU_CR0_SMMUEN 1U
#define SMMU_GBPA_MEMATTR 0xfU
#define SMMU_GBPA_MTCFG (1U << 4)
#define SMMU_GBPA_ALLOCCFG (0xfU << 8)
#define SMMU_GBPA_SHCFG (3U << 12)
#define SMMU_GBPA_SHCFG_INCOMING (1U << 12)
#define SMMU_GBPA_SHCFG_OUTER (2U << 12) /* and 3: inner shareable */
#define SMMU_GBPA_ABORT (1U << 20)
#define SMMU_GBPA_UPDATE (1U << 31)

/* The GBPA write for global bypass (abort: SMMU_GBPA_ABORT for the QEMU negative control, else 0). Attributes the
 * firmware overrides with write-back memory (MTCFG = 1, MemAttr = 0b1111; the Q8B's BIOS leaves 0x10201f, outer
 * shareable) stay: they are what makes PCIe DMA snoop the CPU caches there. Any other setting becomes "use
 * incoming" (SHCFG = 01, MTCFG = 0, ALLOCCFG = 0), so a master keeps its own; PRIVCFG, INSTCFG and MemAttr (unused
 * with MTCFG = 0) stay as read. */
static inline uint32_t mq8b_gbpa_bypass_write(uint32_t gbpa, uint32_t abort) {
    const uint32_t shcfg = gbpa & SMMU_GBPA_SHCFG;
    if ((gbpa & SMMU_GBPA_MTCFG) && (gbpa & SMMU_GBPA_MEMATTR) == SMMU_GBPA_MEMATTR && shcfg >= SMMU_GBPA_SHCFG_OUTER)
        return (gbpa & ~SMMU_GBPA_ABORT) | abort | SMMU_GBPA_UPDATE;
    const uint32_t cleared =
        SMMU_GBPA_UPDATE | SMMU_GBPA_ABORT | SMMU_GBPA_SHCFG | SMMU_GBPA_MTCFG | SMMU_GBPA_ALLOCCFG;
    return (gbpa & ~cleared) | SMMU_GBPA_SHCFG_INCOMING | abort | SMMU_GBPA_UPDATE;
}

/* 1 when the readback shows the requested state: SMMUEN clear and ABORT as requested. A GBPA the
 * non-secure side cannot write reads back unchanged (UPDATE already 0), which this reports as 0. */
static inline int mq8b_gbpa_took(uint32_t cr0, uint32_t gbpa, uint32_t abort) {
    return !(cr0 & SMMU_CR0_SMMUEN) && (gbpa & SMMU_GBPA_ABORT) == abort;
}

#endif
