/* The firmware's GOP framebuffer: mode choice and what the loader hands to XNU. */
#include "efi_gop.h"

#include "efi_out.h"

static const efi_guid kGopGuid = {
    0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};

void gop_prefer_1080p(void) {
    efi_gop *gop;
    if (g_bs->locate_protocol(&kGopGuid, 0, (void **)&gop)) return;
    const uint32_t count = gop->mode->max_mode, old = gop->mode->mode;
    const int larger = gop->mode->info->horizontal_resolution > 1920;
    uint32_t pick = old;
    out("[Q8B] GOP modes:");
    for (uint32_t i = 0; i < count && i < 64; ++i) {
        efi_gop_mode_info *info = 0;
        uint64_t size = 0;
        if (gop->query_mode(gop, i, &size, &info) || !info) continue;
        out(" ");
        out_dec(info->horizontal_resolution);
        out("x");
        out_dec(info->vertical_resolution);
        if (larger && pick == old && info->horizontal_resolution == 1920 && info->vertical_resolution == 1080 &&
            (info->pixel_format == EFI_PIXEL_RGBX_8BPC || info->pixel_format == EFI_PIXEL_BGRX_8BPC))
            pick = i;
        g_bs->free_pool(info);
    }
    out("\n");
    if (pick == old) return;
    const efi_status st = gop->set_mode(gop, pick);
    if (st) {
        out_status("GOP: switching to 1920x1080", st);
        if (gop->mode->mode != old) (void)gop->set_mode(gop, old);
    }
}

void query_gop(struct framebuffer *fb) {
    efi_gop *gop;
    *fb = (struct framebuffer){0};
    efi_status st = g_bs->locate_protocol(&kGopGuid, 0, (void **)&gop);
    if (st) {
        out("[Q8B] GOP: none (no firmware framebuffer)\n");
        return;
    }
    const efi_gop_mode_info *info = gop->mode->info;
    out("[Q8B] GOP: ");
    out_dec(info->horizontal_resolution);
    out("x");
    out_dec(info->vertical_resolution);
    out(" stride=");
    out_dec(info->pixels_per_scan_line);
    out(" format=");
    out_dec(info->pixel_format);
    out_kv(" base=", gop->mode->frame_buffer_base);
    out_kv(" size=", gop->mode->frame_buffer_size);
    if (info->pixel_format != EFI_PIXEL_RGBX_8BPC && info->pixel_format != EFI_PIXEL_BGRX_8BPC) {
        out(" (not a 32-bpp direct format; not passed on)\n");
        return;
    }
    out("\n");
    fb->base = gop->mode->frame_buffer_base;
    fb->size = gop->mode->frame_buffer_size;
    fb->stride = (uint64_t)info->pixels_per_scan_line * 4;
    fb->width = info->horizontal_resolution;
    fb->height = info->vertical_resolution;
    fb->depth = 32;
    fb->pixel_format = info->pixel_format;
}

void gop_clear(void) {
    efi_gop *gop;
    uint32_t black = 0;
    if (g_bs->locate_protocol(&kGopGuid, 0, (void **)&gop) || !gop->blt) return;
    (void)gop->blt(gop, &black, 0, 0, 0, 0, 0, gop->mode->info->horizontal_resolution,
                   gop->mode->info->vertical_resolution, 0);
}
