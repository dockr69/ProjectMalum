#pragma once
#include <arm_neon.h>
#include <stddef.h>
#include <stdint.h>

/* Copies from and to memory that may be mapped uncached. memcpy() reads and writes the ends of a range unaligned,
 * which faults in device memory; here every access on that side has its natural alignment, and most are 64 bytes. */

static inline void malum_copy_from_slow(void *to, const void *from, size_t bytes) {
    uint8_t *d = to;
    const uint8_t *s = from;
    while (bytes && ((uintptr_t)s & 15)) {
        if (!((uintptr_t)s & 3) && bytes >= 4) {
            const uint32_t word = *(const volatile uint32_t *)s;
            __builtin_memcpy(d, &word, 4);
            s += 4, d += 4, bytes -= 4;
        } else {
            *d++ = *(const volatile uint8_t *)s++, --bytes;
        }
    }
    for (; bytes >= 64; bytes -= 64, s += 64, d += 64)
        vst1q_u8_x4(d, vld1q_u8_x4(s));
    for (; bytes >= 16; bytes -= 16, s += 16, d += 16)
        vst1q_u8(d, vld1q_u8(s));
    for (; bytes >= 4; bytes -= 4, s += 4, d += 4) {
        const uint32_t word = *(const volatile uint32_t *)s;
        __builtin_memcpy(d, &word, 4);
    }
    while (bytes--)
        *d++ = *(const volatile uint8_t *)s++;
}

static inline void malum_copy_to_slow(void *to, const void *from, size_t bytes) {
    uint8_t *d = to;
    const uint8_t *s = from;
    while (bytes && ((uintptr_t)d & 15)) {
        if (!((uintptr_t)d & 3) && bytes >= 4) {
            uint32_t word;
            __builtin_memcpy(&word, s, 4);
            *(volatile uint32_t *)d = word;
            s += 4, d += 4, bytes -= 4;
        } else {
            *(volatile uint8_t *)d++ = *s++, --bytes;
        }
    }
    for (; bytes >= 64; bytes -= 64, s += 64, d += 64)
        vst1q_u8_x4(d, vld1q_u8_x4(s));
    for (; bytes >= 16; bytes -= 16, s += 16, d += 16)
        vst1q_u8(d, vld1q_u8(s));
    for (; bytes >= 4; bytes -= 4, s += 4, d += 4) {
        uint32_t word;
        __builtin_memcpy(&word, s, 4);
        *(volatile uint32_t *)d = word;
    }
    while (bytes--)
        *(volatile uint8_t *)d++ = *s++;
}
