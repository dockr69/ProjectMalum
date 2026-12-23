/* The firmware's GOP framebuffer (efi_gop.c), which macOS draws into. */
#ifndef MALUM_Q8B_EFI_GOP_H
#define MALUM_Q8B_EFI_GOP_H

#include "efi.h"

struct framebuffer {
    uint64_t base, size, stride, width, height, depth;
    uint32_t pixel_format; /* EFI_PIXEL_RGBX_8BPC or EFI_PIXEL_BGRX_8BPC when base != 0 */
};

/* A CPU draws the desktop, and 4K has four times the pixels of 1080p: switch a larger mode to 1920x1080 if the
 * firmware offers it. Any failure leaves the present mode. */
void gop_prefer_1080p(void);
void query_gop(struct framebuffer *fb);

#endif
