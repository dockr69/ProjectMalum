/* apps_smmu (Arm SMMUv2, MMU-500) stream matching and S2CR bypass for the USB gadget's stream, shared by the EL2
 * stub, the loader's gate G9 report (q8b_layout.c mq8b_smmu500_route) and the host tests. The stub resolves the
 * route after ExitBootServices: before it the loader may run at EL1 under the firmware's hypervisor, which owns
 * the SMMU. Position-free: no tables of pointers. */
#ifndef Q8B_SMMU500_H
#define Q8B_SMMU500_H

#include <stdint.h>

#define SMMU500_GR0_SMR(n) (0x800U + 4U * (n))
#define SMMU500_GR0_S2CR(n) (0xc00U + 4U * (n))
#define SMMU500_SCR0_CLIENTPD (1U << 0)
#define SMMU500_SCR0_EXIDENABLE (1U << 3)
#define SMMU500_SCR0_USFCFG (1U << 10)
#define SMMU500_SMR_VALID (1U << 31)
#define SMMU500_S2CR_EXIDVALID (1U << 10)
#define SMMU500_S2CR_TYPE_SHIFT 16
#define SMMU500_S2CR_TYPE_MASK (3U << SMMU500_S2CR_TYPE_SHIFT)
#define SMMU500_S2CR_TYPE_BYPASS (1U << SMMU500_S2CR_TYPE_SHIFT)

/* The S2CR value with TYPE = bypass and every other field (CBNDX, EXIDVALID, attributes) as read. Returns 1
 * when that changes the value, 0 when the group already bypasses. */
static inline int mq8b_s2cr_bypass(uint32_t s2cr, uint32_t *out) {
    *out = (s2cr & ~SMMU500_S2CR_TYPE_MASK) | SMMU500_S2CR_TYPE_BYPASS;
    return *out != s2cr;
}

/* Whether the stream-match group (smr, s2cr) takes `sid`. With sCR0.EXIDENABLE an SMR's ID is bits 15:0, its
 * mask bits 31:16, and its validity S2CR.EXIDVALID; otherwise 15 bits each and SMR.VALID. */
static inline int mq8b_smr_matches(uint32_t scr0, uint32_t smr, uint32_t s2cr, uint16_t sid) {
    int ext = (scr0 & SMMU500_SCR0_EXIDENABLE) != 0;
    uint32_t id_mask = ext ? 0xffffU : 0x7fffU;
    int valid = ext ? (s2cr & SMMU500_S2CR_EXIDVALID) != 0 : (smr & SMMU500_SMR_VALID) != 0;
    uint32_t id = smr & id_mask, mask = (smr >> 16) & id_mask;
    return valid && !((sid ^ id) & id_mask & ~mask);
}

/* The USB gadget's DMA route, read from apps_smmu's GR0 page: the SMR index whose S2CR the stub switches to bypass
 * (it translates or faults), MQ8B_USB_READY when the stream already bypasses (sCR0.CLIENTPD, a bypass S2CR, or no
 * match with USFCFG clear), or why no S2CR write can give it a bypass route. */
enum { MQ8B_USB_READY = -1, MQ8B_USB_UNMATCHED = -2, MQ8B_USB_MULTIPLE = -3, MQ8B_USB_RESERVED = -4 };
static inline int32_t mq8b_usb_route(const volatile uint32_t *gr0, uint16_t sid) {
    uint32_t scr0 = gr0[0];
    if (scr0 & SMMU500_SCR0_CLIENTPD) return MQ8B_USB_READY;
    uint32_t count = gr0[0x20U / 4U] & 0xffU; /* sIDR0.NUMSMRG */
    if (count > 128U) count = 128U;
    int32_t index = -1;
    for (uint32_t i = 0; i < count; ++i) {
        if (!mq8b_smr_matches(scr0, gr0[SMMU500_GR0_SMR(i) / 4U], gr0[SMMU500_GR0_S2CR(i) / 4U], sid)) continue;
        if (index >= 0) return MQ8B_USB_MULTIPLE;
        index = (int32_t)i;
    }
    if (index < 0) return (scr0 & SMMU500_SCR0_USFCFG) ? MQ8B_USB_UNMATCHED : MQ8B_USB_READY;
    uint32_t type = (gr0[SMMU500_GR0_S2CR((uint32_t)index) / 4U] >> SMMU500_S2CR_TYPE_SHIFT) & 3U;
    if (type == 3U) return MQ8B_USB_RESERVED;
    return type == 1U ? MQ8B_USB_READY : index;
}

#endif
