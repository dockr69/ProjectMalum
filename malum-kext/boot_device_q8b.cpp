/* boot_device.hpp's storage policy on the Q8B. The Pi 5 version reads the Pi firmware's FDT for the boot
 * partition; the Q8B boots through our UEFI loader, which names the root on the command line (rd=), and its
 * root is the NVMe. So a USB disk waits until IOFindBSDRoot has chosen root (it cannot take disk0 from the
 * NVMe), and no GPT entry is a recorded root. */
#include "boot_device.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::bootdev {

bool entry_is_recorded_root(const uint8_t *) noexcept { return false; }

bool publish_before_root(Transport transport, bool, bool, const char *name) noexcept {
    if (transport == Transport::Nvme) return true;
    klog("[Q8B-BOOT] %s: published after root is chosen (root is the NVMe)\n", name ? name : "disk");
    return false;
}

} // namespace ravyn::bootdev
