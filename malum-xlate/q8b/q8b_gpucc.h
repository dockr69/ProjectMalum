/* Gate G11, SC8280XP GPU clock controller (Linux drivers/clk/qcom/gpucc-sc8280xp.c): GDSC registers as offsets
 * from "qcom,sc8280xp-gpucc". Linux gdsc.c reads a domain with gds_hw_ctrl (CX) from there, else from GDSCR.
 * Header-only, so the EL2 stub (after ExitBootServices) and the loader's probe share the decode. */
#ifndef MALUM_Q8B_GPUCC_H
#define MALUM_Q8B_GPUCC_H

#include <stdint.h>

#define MQ8B_GPUCC_CX_GDSCR 0x106cU
#define MQ8B_GPUCC_CX_GDS_HW_CTRL 0x1540U
#define MQ8B_GPUCC_GX_GDSCR 0x100cU

/* 1 when a GDSC status word has PWR_ON (bit 31) set (Linux gdsc.c PWR_ON_MASK), else 0. */
static inline uint32_t mq8b_gdsc_on(uint32_t status) {
    return status >> 31;
}

#endif
