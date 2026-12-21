#pragma once
/* Driver state that only a running driver needs goes on the kernel heap, not into the kext's RW region: that
 * region is a fixed 24 KiB slot in the kernelcache (build_malum_kext.py) shared by every driver's globals. */
#include <stddef.h>
#include <stdint.h>

#include "placement_new.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::kheap {

/* `n` value-initialized T in zeroed IOMallocData storage, never freed (drivers live as long as the kernel);
 * nullptr when the heap has no room. */
template <typename T> T *array(uint32_t n) noexcept {
    void *p = kpi_IOMallocData(sizeof(T) * n);
    if (!p) return nullptr;
    kpi_bzero(p, sizeof(T) * n);
    T *a = static_cast<T *>(p);
    for (uint32_t i = 0; i < n; ++i) new (&a[i]) T{};
    return a;
}

} // namespace ravyn::kheap
