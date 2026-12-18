#pragma once
/* Q8B NVMe binding: the controller the UEFI loader enumerated (gate G10) and handed over as
 * /chosen/malum-nvme reg = <BAR0 base, size> (little-endian u64 pair). */

namespace ravyn::nvme_q8b {

/* Registers the block-storage OSMetaClasses (idempotent). The entry calls it before any stage registers a
 * service or loads a kext; register_nvme calls it again. */
bool register_classes() noexcept;

/* Starts nvme_core on that BAR0 and registers `MalumQ8BNVMe`. False, with a [Q8B-NVME] log line, when the
 * DeviceTree names no controller or bring-up fails. */
bool register_nvme() noexcept;

} // namespace ravyn::nvme_q8b
