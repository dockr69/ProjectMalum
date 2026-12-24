#pragma once
/* NVMe controller core shared by the board bindings (see nvme_core.cpp). One controller per kext: the
 * IOBlockStorageDevice thunks carry no context pointer, so the core owns a single instance. */

#include <stdint.h>

#include "malum_platform.hpp"

namespace malum::nvme_core {

struct SmartHealth {
    bool valid;
    uint8_t critical_warning;
    uint16_t temperature_k;
    uint8_t avail_spare;
    uint8_t avail_spare_thresh;
    uint8_t pct_used;
    uint64_t data_units_read;
    uint64_t data_units_written;
    uint64_t power_cycles;
    uint64_t power_on_hours;
    uint64_t media_errors;
};

struct ControllerInfo {
    bool online;
    uint8_t pcie_gen;
    uint8_t pcie_width;
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t nvme_version;
    uint32_t sector_bytes;
    uint64_t total_blocks;
    uint32_t max_transfer_bytes;
    uint32_t hmpre_pages;
    uint32_t hmmin_pages;
    bool supports_trim;
    bool supports_vwc;
    char model[41];
    char serial[21];
    char firmware[9];
    SmartHealth smart;
};

struct Hw {
    MmioRegion bar0; /* mapped by the binding, at least the registers and the first two doorbell pairs */
    platform::dma_addr_t (*to_dma)(platform::phys_addr_t phys) noexcept; /* CPU physical -> bus address */
    bool cache_maintenance;      /* clean+invalidate block buffers around DMA: the device does not snoop */
    bool coherent_dma;           /* the drive snoops the CPU caches: rings and scratch page cacheable */
    const char *tag;             /* log prefix, e.g. "[PI5-NVME]" */
    void (*activity)() noexcept; /* per-request activity hook (an LED), or nullptr */
};

/* What the binding knows about the PCIe function; the core reads nothing from config space. */
struct Identity {
    uint8_t pcie_gen, pcie_width; /* 0 when the binding cannot read the link */
    uint16_t vendor_id, device_id;
};

struct BlockNames {
    const char *controller_class, *device_class; /* IORegistry class names */
    const char *product_fallback, *info;         /* block-device strings when Identify gives no model */
};

/* Brings the controller up: a controller the firmware left enabled is reset first (CC.EN = 0, CSTS.RDY = 0
 * within CAP.TO), then admin and I/O queues, Identify and SMART. Every wait is bounded; a failure is logged
 * with hw.tag and frees what was allocated. Returns true if online (also when already started). */
bool start(const Hw &hw, const Identity &id) noexcept;

/* Publishes the started controller as an IOService provider with an IOBlockStorageDevice child. */
bool register_block_device(const BlockNames &names) noexcept;

/* Registers the controller and device OSMetaClasses (once; register_block_device calls it too), under
 * the kext lock (mod_load_begin/end in vma2_kpi.hpp, which explains the lock-order deadlock it prevents). */
bool register_block_classes(const BlockNames &names) noexcept;

/* Reads logical block `lba` through the I/O queue into the core's scratch page and copies up to out_bytes
 * of it (bring-up checks; block I/O goes through the IOBlockStorageDevice). */
bool read_block(uint64_t lba, uint8_t *out, uint32_t out_bytes) noexcept;

#ifdef MALUM_Q8B
/* Is the drive's DMA coherent with the CPU caches? Reads LBA 1 into cached memory whose lines are dirty and compares
 * it with the scratch page; if that fails, turns cache maintenance on and tries again. With Hw::coherent_dma it then
 * has the drive read an SQ entry and a PRP list that were only written to the caches, and on any failure goes back
 * to uncached memory. False (nothing may use the drive then) if the data is still wrong. Before
 * register_block_device. */
bool check_dma_coherency() noexcept;
#endif

bool is_online() noexcept;

/* Before power goes away (halt, restart, the thermal guard's power-off): takes the controller offline under its
 * lock (block I/O runs synchronously under that lock, so nothing is in flight once it is held; later requests
 * fail fast), then the normal shutdown notification CC.SHN = 01b and a wait for CSTS.SHST = 10b, so a volatile
 * write cache reaches the flash. The limit is RTD3E clamped to 1-10 s (5 s unreported, quiesce_policy.hpp),
 * capped at `max_ms` when non-zero. True only for a confirmed shutdown. */
bool shutdown_notify(uint32_t max_ms) noexcept;
void query_info(ControllerInfo &out) noexcept;
bool trim_range(uint64_t start_lba, uint32_t block_count) noexcept;

} // namespace malum::nvme_core
