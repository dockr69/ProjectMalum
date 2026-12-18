/* Radxa Dragon Q8B (SC8280XP) driver entry for macOS 27.2.1 (vma2), hooked at bsd_init's call to
 * _IOFindBSDRoot like the Pi 5 suite. It does nothing unless the bundle sets boot-arg malum_q8b=1
 * (malum-xlate/q8b/make_bundle.py --kext), then always proceeds into _IOFindBSDRoot.
 */

#include "display_q8b.hpp"
#include "nvme_q8b.hpp"
#include "vma2_kpi.hpp"

extern "C" int malum_q8b_before_find_bsd_root(char *rootName, unsigned int rootNameSize, uint32_t *rootDev,
                                              uint32_t *flags) {
    static bool s_initialized = false;
    if (!s_initialized) {
        s_initialized = true;
        int is_q8b = 0;
        if (kpi_PE_parse_boot_argn("malum_q8b", &is_q8b, sizeof(is_q8b)) && is_q8b == 1) {
            ravyn::klog("[MALUM-Q8B] SC8280XP driver suite starting\n");
            /* Every OSMetaClass first, before any stage registers a service, loads a kext or resets a
             * controller: see nvme_core::register_block_classes for the lock-order race this avoids. */
            const bool classes =
                ravyn::nvme_q8b::register_classes() && ravyn::display_q8b::register_classes();
            ravyn::klog("[MALUM-Q8B] OSMetaClasses registered (ok=%u)\n", classes ? 1u : 0u);
            ravyn::klog("[MALUM-Q8B] Stage 3a: GOP framebuffer display...\n");
            const bool display = ravyn::display_q8b::register_display();
            ravyn::klog("[MALUM-Q8B] Stage 2: NVMe on the BAR0 UEFI enumerated...\n");
            const bool nvme = ravyn::nvme_q8b::register_nvme();
            ravyn::klog("[MALUM-Q8B] bring-up complete (display=%u nvme=%u) -> entering IOFindBSDRoot\n",
                        display ? 1u : 0u, nvme ? 1u : 0u);
        }
    }
    return kpi_IOFindBSDRoot(rootName, rootNameSize, rootDev, flags);
}
