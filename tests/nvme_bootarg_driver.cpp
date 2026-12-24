// SPDX-License-Identifier: MIT
/* Host test: the Q8B's NVMe uses cacheable rings unless boot-arg malum_nvme_uncached says otherwise. It compiles
 * the binding's own coherent_dma_wanted (cut out of nvme_q8b.cpp by test_nvme_coherency.py). */

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace {

int g_value = -1; /* the boot-arg's value, -1: absent */
bool kpi_PE_parse_boot_argn(const char *name, void *out, int size) {
    if (std::strcmp(name, "malum_nvme_uncached") != 0 || g_value < 0 || size != 4) return false;
    const uint32_t value = static_cast<uint32_t>(g_value);
    std::memcpy(out, &value, sizeof(value));
    return true;
}

#include "nvme_bootarg.inc"

} // namespace

int main() {
    bool ok = coherent_dma_wanted();
    g_value = 0;
    ok = ok && coherent_dma_wanted();
    g_value = 1;
    ok = ok && !coherent_dma_wanted();
    if (!ok) {
        std::fprintf(stderr, "FAIL: boot-arg malum_nvme_uncached\n");
        return 1;
    }
    std::puts("nvme boot-arg: OK");
    return 0;
}
