#pragma once
/* DeviceTree properties the Q8B UEFI loader fills in (malum-xlate/q8b/q8b_dt.py: /chosen/malum-*), read
 * through the IORegistry DeviceTree plane: XNU frees the flattened tree once IOKit has copied it. */

#include "vma2_kpi.hpp"

namespace ravyn::q8b_devtree {

/* Copies property `name` of node `path` (e.g. "/chosen/malum-nvme") into `out` if it is OSData of exactly
 * `size` bytes; false if the node or property is missing or has another type or size. */
inline bool read_property(const char *path, const char *name, void *out, uint32_t size) noexcept {
    void *entry = kpi_IORegistryEntry_fromPath(path, kpi_gIODTPlane, nullptr, nullptr, nullptr);
    if (!entry) return false;
    const OSObject *prop = kpi_IORegistryEntry_getProperty(entry, name);
    const OSObject *data = prop ? kpi_OSMetaClassBase_safeMetaCast(prop, &kpi_gMetaClass_OSData) : nullptr;
    const bool ok = data && kpi_OSData_getLength(data) == size;
    if (ok) mem_copy(out, kpi_OSData_getBytesNoCopy(data), size);
    kpi_OSObject_release(static_cast<const OSObject *>(entry));
    return ok;
}

} // namespace ravyn::q8b_devtree
