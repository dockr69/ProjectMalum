#pragma once
/* Placement new for the freestanding kext target (aarch64-none-elf ships no <new>); host builds use <new>. */
#if __has_include(<new>)
#include <new>
#else
#include <stddef.h>
inline void *operator new(size_t, void *p) noexcept { return p; }
inline void operator delete(void *, void *) noexcept {}
#endif
