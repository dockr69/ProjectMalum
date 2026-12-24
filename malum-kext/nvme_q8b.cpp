/* Q8B NVMe binding for nvme_core.
 *
 * UEFI trained the PCIe link, assigned BAR0 and (in the loader) enabled memory decode and bus mastering, so
 * this binding touches no root-complex register and no config space. The SC8280XP PCIe nodes are
 * dma-coherent and the loader-era SMMUv3 is put in bypass by the EL2 stub, so bus address = CPU physical
 * address. The stub keeps the firmware's write-back, outer shareable override in the SMMU, which makes the
 * drive's DMA snoop the CPU caches (q8b_smmuv3.h): no cache maintenance, rings and PRP list in cacheable memory,
 * both directions checked before the disk is published. Boot-arg malum_nvme_uncached=1 puts them back into
 * uncached memory. Completions are polled (no MSI through the ITS yet).
 */

#include "nvme_q8b.hpp"
#include "nvme_core.hpp"
#include "q8b_devtree.hpp"
#include "q8b_pcie.hpp"
#include "vma2_kpi.hpp"

namespace malum::nvme_q8b {

namespace {

constexpr nvme_core::BlockNames kNames{"MalumQ8BNVMeController", "MalumQ8BNVMe", "NVMe", "Q8B PCIe NVMe"};

constexpr uint64_t kMinBar0Bytes = 0x2000u; /* registers + doorbells of the admin and one I/O queue */
constexpr uint64_t kMaxMapBytes = 0x10000u;

platform::dma_addr_t identity_dma(platform::phys_addr_t phys) noexcept {
    return phys;
}

bool coherent_dma_wanted() noexcept {
    uint32_t uncached = 0u;
    return !kpi_PE_parse_boot_argn("malum_nvme_uncached", &uncached, sizeof(uncached)) || uncached == 0u;
}

void log_lba1_signature() noexcept {
    uint8_t lba1[16] = {};
    if (!nvme_core::read_block(1u, lba1, sizeof(lba1))) {
        klog("[Q8B-NVME] LBA1 read failed\n");
        return;
    }
    static const char kGpt[8] = {'E', 'F', 'I', ' ', 'P', 'A', 'R', 'T'};
    bool gpt = true;
    for (uint32_t i = 0; i < sizeof(kGpt); ++i)
        gpt = gpt && lba1[i] == static_cast<uint8_t>(kGpt[i]);
    if (gpt) {
        klog("[Q8B-NVME] LBA1 signature \"EFI PART\"\n");
    } else {
        klog("[Q8B-NVME] LBA1 starts %02x %02x %02x %02x %02x %02x %02x %02x (no GPT)\n", lba1[0], lba1[1],
             lba1[2], lba1[3], lba1[4], lba1[5], lba1[6], lba1[7]);
    }
}

} // namespace

bool register_classes() noexcept {
    return nvme_core::register_block_classes(kNames);
}

bool register_nvme() noexcept {
    if (nvme_core::is_online()) return true;
    uint64_t reg[2] = {};
    if (!q8b_devtree::read_property("/chosen/malum-nvme", "reg", reg, sizeof(reg)) || reg[0] == 0u ||
        reg[1] == 0u) {
        klog("[Q8B-NVME] no NVMe in the DeviceTree\n");
        return false;
    }
    if (reg[1] < kMinBar0Bytes || (reg[0] & 0xFFFu) != 0u) {
        klog("[Q8B-NVME] BAR0 0x%llx size 0x%llx is unusable\n", reg[0], reg[1]);
        return false;
    }
    if (!q8b_pcie::reachable("[Q8B-NVME]", reg[0])) return false;
    if (!register_classes()) {
        klog("[Q8B-NVME] OSMetaClass registration failed\n");
        return false;
    }
    nvme_core::Hw hw{};
    if (!hw.bar0.map(reg[0], static_cast<size_t>(reg[1] < kMaxMapBytes ? reg[1] : kMaxMapBytes))) {
        klog("[Q8B-NVME] Failed to map BAR0 @ 0x%llx\n", reg[0]);
        return false;
    }
    hw.to_dma = identity_dma;
    hw.cache_maintenance = false;
    hw.coherent_dma = coherent_dma_wanted();
    hw.tag = "[Q8B-NVME]";
    klog("[Q8B-NVME] BAR0 0x%llx size 0x%llx from the loader\n", reg[0], reg[1]);
    if (!nvme_core::start(hw, nvme_core::Identity{})) return false;
    if (!nvme_core::check_dma_coherency()) {
        klog("[Q8B-NVME] the disk is not published: its data cannot be trusted\n");
        return false;
    }
    if (!nvme_core::register_block_device(kNames)) {
        klog("[Q8B-NVME] block device registration failed\n");
        return false;
    }
    klog("[Q8B-NVME] block device MalumQ8BNVMe registered\n");
    log_lba1_signature();
    return true;
}

} // namespace malum::nvme_q8b
