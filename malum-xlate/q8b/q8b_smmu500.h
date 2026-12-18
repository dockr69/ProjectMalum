/* apps_smmu (Arm SMMUv2, MMU-500) S2CR bypass for the USB gadget's stream, shared by the EL2 stub and the host
 * tests. The loader finds the stream's SMR (mq8b_smmu500_route, gate G9); the stub rewrites that group's S2CR
 * after ExitBootServices so the controller's DMA addresses are physical (spec: Bring-up and loader). */
#ifndef Q8B_SMMU500_H
#define Q8B_SMMU500_H

#include <stdint.h>

#define SMMU500_GR0_S2CR(n) (0xc00U + 4U * (n))
#define SMMU500_S2CR_TYPE_SHIFT 16
#define SMMU500_S2CR_TYPE_MASK (3U << SMMU500_S2CR_TYPE_SHIFT)
#define SMMU500_S2CR_TYPE_BYPASS (1U << SMMU500_S2CR_TYPE_SHIFT)

/* The S2CR value with TYPE = bypass and every other field (CBNDX, EXIDVALID, attributes) as read. Returns 1
 * when that changes the value, 0 when the group already bypasses. */
static inline int mq8b_s2cr_bypass(uint32_t s2cr, uint32_t *out) {
    *out = (s2cr & ~SMMU500_S2CR_TYPE_MASK) | SMMU500_S2CR_TYPE_BYPASS;
    return *out != s2cr;
}

#endif
