// SPDX-License-Identifier: MIT
#pragma once
/* What nvme_diag.hpp takes from the kernel. */

#include "nvme_dma.hpp"

namespace malum::nvme_diag {

inline constexpr auto kLog = [](const char *fmt, auto... args) noexcept { klog(fmt, args...); };

/* The cached mapping of a region's pages: a second one beside an uncached region's. */
inline constexpr auto kCached = [](const nvme_core::DmaRegion &r) noexcept -> const void * {
    return kpi_IOBufferMemoryDescriptor_getBytesNoCopy(r.desc);
};
inline constexpr auto kDrop = [](const nvme_core::DmaRegion &r) noexcept {
    cpu_cache_clean_inv(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(r.desc), r.size_bytes); /* ends in DSB SY */
};

} // namespace malum::nvme_diag
