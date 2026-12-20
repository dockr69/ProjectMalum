/* malum_msm on the board: opens MalumA690Accelerator through IOKit (macOS user space). */
#ifndef MALUM_MSM_IOKIT_H
#define MALUM_MSM_IOKIT_H

#include "malum_msm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NULL when the accelerator is missing or refuses the connection. */
struct malum_msm *malum_msm_open_iokit(void);
/* Unmaps, destroys `d` and closes the connection (the kernel then frees its buffers). */
void malum_msm_close_iokit(struct malum_msm *d);

#ifdef __cplusplus
}
#endif

#endif
