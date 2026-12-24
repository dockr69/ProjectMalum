// SPDX-License-Identifier: MIT
#pragma once
/* The screen as a GPU buffer (the id kScreenSurface in place of an IOSurface's): who gets it, and how large it is.
 * KPI-free; gpu_a690_accel.cpp reads /chosen/malum-fb and makes the memory descriptor. */
#include <stdint.h>

namespace malum::a690screen {

/* Only while the boot-arg is set, and only for the compositor (and root, for tests): whoever has the buffer draws
 * over everything on the display. */
constexpr bool may_import(bool boot_on, uint32_t uid, const char *name) noexcept {
    if (!boot_on) return false;
    if (uid == 0u) return true;
    if (uid != 88u) return false;
    const char *expected = "WindowServer";
    while (*expected && *name == *expected)
        ++expected, ++name;
    return *expected == 0 && *name == 0;
}

/* The bytes of the firmware's framebuffer: its whole rows of 32-bit pixels. 0: not one the GPU can be given. */
constexpr uint64_t bytes(uint64_t phys, uint64_t size, uint32_t width, uint32_t height, uint32_t stride,
                         uint32_t depth) noexcept {
    const uint64_t need = uint64_t(stride) * height;
    if (phys == 0 || (phys & 0xfffu) != 0 || depth != 32u || width == 0 || height == 0) return 0;
    if (stride % 4u != 0 || stride / 4u < width || need > size) return 0;
    return need;
}

} // namespace malum::a690screen
