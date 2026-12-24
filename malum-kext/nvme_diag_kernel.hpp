// SPDX-License-Identifier: MIT
#pragma once
/* What nvme_diag.hpp takes from the kernel. */

#include "malum_platform.hpp"

namespace malum::nvme_diag {

inline constexpr auto kLog = [](const char *fmt, auto... args) noexcept { klog(fmt, args...); };

/* The cached mapping that an UncachedDmaRegion's pages have as well. */
inline constexpr auto kCached = [](const platform::UncachedDmaRegion &r) noexcept -> const void * {
    return kpi_IOBufferMemoryDescriptor_getBytesNoCopy(r.desc);
};
inline constexpr auto kDrop = [](const platform::UncachedDmaRegion &r) noexcept {
    cpu_cache_clean_inv(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(r.desc), r.size_bytes); /* ends in DSB SY */
};

} // namespace malum::nvme_diag
