#pragma once
/* Clean-room BCM2712 PCIe1 x1 Root Complex binding for the NVMe core (`RavynPi5NVMe`) for Project Malum
 * (macOS 27.2.1 on Raspberry Pi 5).
 *
 * Uses BCM2712's hardware-verified 64 GiB inbound DMA setup (platform::configure_bcm2712_inbound_dma) and
 * explicit ARM64 cache maintenance on host block buffers; the queues, telemetry, TRIM and reset recovery
 * live in nvme_core.
 */

namespace ravyn::nvme {

bool register_nvme() noexcept;

} // namespace ravyn::nvme
