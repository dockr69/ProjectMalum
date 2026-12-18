#pragma once
/* Q8B display (Stage 3a): the GOP framebuffer the UEFI loader found, handed over as /chosen/malum-fb
 * (malum-xlate/q8b/q8b_dt.py), becomes the scanout of the IOMobileFramebufferLegacy service in iomfb_pi5. */

namespace ravyn::display_q8b {

/* Registers the display provider, Apple's IOBootFramebuffer and the IOMobileFramebuffer service on the GOP
 * buffer. False, with a [Q8B-DISP] log line and nothing registered, when there is no usable GOP buffer (none,
 * not 32 bpp, stride below width * 4, or smaller than stride * height). */
bool register_display() noexcept;

/* Registers the display's OSMetaClasses (the provider and iomfb's framebuffer class), once. The entry calls
 * it before any stage registers a service or loads a kext (see nvme_core::register_block_classes). */
bool register_classes() noexcept;

} // namespace ravyn::display_q8b
