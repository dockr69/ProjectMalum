#pragma once
/* Raspberry Pi 5 HDMI as a native macOS display: an IOMobileFramebufferLegacy subclass.
 *
 * Apple's IOMobileFramebufferLegacy implements the whole WindowServer protocol (IOMobileFramebufferUserClient,
 * swap queueing, notifications, power). A concrete display driver only supplies the hardware hooks, the way
 * Apple's own AppleParavirtDisplay does for virtual Macs: publish the display's attributes, take each queued
 * swap, put its surfaces on screen, and report completion. This file is that driver for the VideoCore HDMI
 * scanout buffer: layer 0 (WindowServer's composited frame) is copied to the scanout buffer and layer 1 (the
 * hardware cursor plane) is blended on top, once per HDMI vertical sync. */

#include <stdint.h>

namespace malum {
struct IOService;
struct IOLock;
} // namespace malum

namespace malum::display::iomfb {

struct Scanout {
    uint8_t *pixels; /* kernel mapping of the HDMI scanout buffer (BGRA8888, alpha ignored) */
    uint32_t width;
    uint32_t height;
    uint32_t stride;      /* bytes per row */
    uint32_t frame_bytes; /* stride * height */
    bool double_buffered; /* a second frame follows the first; flip() selects which one scans out */
    void (*flip)(uint32_t index) noexcept;
    IOLock *lock;         /* serialises scanout writes with the rest of the display code */
    uint32_t refresh_mhz; /* vertical refresh in millihertz (60000 for 60 Hz) */
    uint32_t width_cm, height_cm;
    const char *manufacturer;      /* EDID PNP id, e.g. "SHP" */
    const char *product_name;      /* EDID monitor name, may be empty */
    const uint8_t *edid;           /* 128-byte EDID base block, or null */
    bool (*wait_vsync)() noexcept; /* blocks until the next vertical blank; null: pace frames by the clock */
    bool (*blank)(bool off) noexcept; /* blanks or unblanks the output; null: no-op */
};

/* Create and attach the framebuffer service under `provider`, then start it on its own thread (start waits for
 * IOSurfaceRoot). Returns the service, or null if it could not be created. */
/* Registers the MalumHDMIFramebuffer OSMetaClass once (mod_load_begin/end); start calls it too. */
bool register_class() noexcept;
IOService *start(IOService *provider, const Scanout &scanout) noexcept;
#ifdef MALUM_Q8B
/* WindowServer's plug-in has the scanout buffer as GPU memory and shows its pictures, with the pointer, itself: swaps are
 * paced and reported, and nothing is copied. Without (it ended, or gave the buffer back) the copy is made again. */
void set_client_draws(bool on) noexcept;
#endif

} // namespace malum::display::iomfb
