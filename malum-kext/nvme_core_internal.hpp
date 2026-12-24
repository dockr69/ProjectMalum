#pragma once
/* What the translation units of nvme_core share: register, queue and driver layout, and the calls between the
 * controller (nvme_core.cpp), the block device (nvme_block.cpp) and the boot check (nvme_coherency.cpp). */

#include "nvme_core.hpp"
#include "nvme_dma.hpp"
#include "nvme_parallel.hpp"
#include "vma2_kpi.hpp"

namespace malum::nvme_core {

/* NVMe Controller Registers (BAR0) */
inline constexpr uint32_t kRegCapLo = 0x0000u;
inline constexpr uint32_t kRegCapHi = 0x0004u;
inline constexpr uint32_t kRegVs = 0x0008u;
inline constexpr uint32_t kRegIntms = 0x000Cu;
inline constexpr uint32_t kRegCc = 0x0014u;
inline constexpr uint32_t kRegCsts = 0x001Cu;
inline constexpr uint32_t kRegAqa = 0x0024u;
inline constexpr uint32_t kRegAsqLo = 0x0028u;
inline constexpr uint32_t kRegAsqHi = 0x002Cu;
inline constexpr uint32_t kRegAcqLo = 0x0030u;
inline constexpr uint32_t kRegAcqHi = 0x0034u;
inline constexpr uint32_t kRegDoorbellBase = 0x1000u;

/* NVMe Opcodes */
inline constexpr uint8_t kAdminCreateIoSq = 0x01u;
inline constexpr uint8_t kAdminGetLogPage = 0x02u;
inline constexpr uint8_t kAdminCreateIoCq = 0x05u;
inline constexpr uint8_t kAdminIdentify = 0x06u;
inline constexpr uint8_t kAdminSetFeatures = 0x09u;

inline constexpr uint8_t kIoFlush = 0x00u;
inline constexpr uint8_t kIoWrite = 0x01u;
inline constexpr uint8_t kIoRead = 0x02u;
inline constexpr uint8_t kIoDsm = 0x09u;

inline constexpr uint32_t kAdminQDepth = 32u;
inline constexpr uint32_t kIoQDepth = 64u;
inline constexpr uint32_t kPrpPageSize = 4096u;
inline constexpr uint32_t kMaxPrpListEntries = 512u;
inline constexpr uint32_t kBlkInstanceSize = 0x400u;
inline constexpr uint32_t kProvInstanceSize = 0x200u;
/* kIOReturnNotResponding, inside the driver only: the drive may still access this request's buffer. */
inline constexpr IOReturn kBufferHeld = static_cast<IOReturn>(0xe00002edU);

struct alignas(64) NvmeSqe {
    uint8_t opc;
    uint8_t flags;
    uint16_t cid;
    uint32_t nsid;
    uint64_t rsvd2;
    uint64_t mptr;
    uint64_t prp1;
    uint64_t prp2;
    uint32_t cdw10;
    uint32_t cdw11;
    uint32_t cdw12;
    uint32_t cdw13;
    uint32_t cdw14;
    uint32_t cdw15;
};
static_assert(sizeof(NvmeSqe) == 64u, "NVMe SQE must be 64 bytes");

struct alignas(16) NvmeCqe {
    uint32_t dw0;
    uint32_t dw1;
    uint16_t sq_head;
    uint16_t sq_id;
    uint16_t cid;
    uint16_t status;
};
static_assert(sizeof(NvmeCqe) == 16u, "NVMe CQE must be 16 bytes");

struct NvmeDsmRange {
    uint32_t cattr;
    uint32_t nlb;
    uint64_t slba;
};
static_assert(sizeof(NvmeDsmRange) == 16u, "NVMe DSM range must be 16 bytes");

struct QueuePair {
    DmaRegion sq_dma;
    DmaRegion cq_dma;
    uint32_t depth;
    uint16_t qid;
    uint16_t sq_tail;
    uint16_t cq_head;
    uint16_t next_cid;
    uint8_t cq_phase;
};

struct NvmeDriver {
    bool online;
    bool needs_reset; /* a command timed out or completed out of order: queues are out of sync */
    bool may_write;   /* CSTS.RDY did not clear: the controller may still access what it was given */
    bool buffer_held; /* the last I/O command failed and may_write: its buffer must stay as it is */
    QueuePair *late_q; /* a command on it was not answered: look at its rings again after the reset */
    IOLock *lock;
    MmioRegion bar0;
    platform::dma_addr_t (*to_dma)(platform::phys_addr_t) noexcept;
    bool cache_maintenance;
    bool coherent_dma; /* rings, PRP list and scratch page are cacheable (nvme_dma.hpp) */
    const char *tag;
    void (*activity)() noexcept;
    uint32_t db_stride_bytes;
    uint32_t timeout_ms;
    QueuePair admin_q;
    QueuePair io_q;
    DmaRegion scratch_dma;
    DmaRegion prp_list_dma;
    bool parallel; /* the I/O queue is nvme_core_parallel.cpp's: nothing else may use it */
    DmaRegion slot_pages; /* a page for each command in flight */
    nvme::parallel::State<NvmeSqe> io;
    ControllerInfo info;
    uint64_t read_ops;
    uint64_t write_ops;
    uint64_t trim_ops;
    uint64_t io_errors;
    uint32_t resets;
    uint32_t rtd3e_us; /* Identify Controller RTD3E: worst-case shutdown latency, 0 = not reported */
};

extern NvmeDriver *g_nvme; /* the one controller, set once it is online */

/* One command on q, polled. dw0_out: the completion's first dword. */
bool submit_sync_cmd(NvmeDriver &d, QueuePair &q, NvmeSqe cmd, uint64_t timeout_us,
                     uint32_t *dw0_out = nullptr) noexcept;
bool stop_controller(NvmeDriver &d) noexcept;
bool alloc_memory(NvmeDriver &d) noexcept; /* everything the drive is pointed at */
void release_memory(NvmeDriver &d) noexcept;
bool fall_back_to_uncached(NvmeDriver &d) noexcept;
bool enable_controller_and_create_ioq(NvmeDriver &d) noexcept;
bool ready_for_io_locked(NvmeDriver &d) noexcept;
bool nvme_recover_controller_locked(NvmeDriver &d) noexcept;
/* A command into q's ring, and its doorbell. */
void put_command(NvmeDriver &d, QueuePair &q, const NvmeSqe &cmd) noexcept;
void ring_cq_doorbell(NvmeDriver &d, const QueuePair &q) noexcept;
bool submit_io_cmd_locked(NvmeDriver &d, const NvmeSqe &cmd, uint64_t timeout_us) noexcept;
/* The block path below the request-memory check (nvme_block.cpp). moved: what is done by the end. */
IOReturn direct_rw(NvmeDriver &d, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks, bool is_write,
                   uint64_t &moved) noexcept;
/* A read or write command with its PRPs; `list` is a page for them, which the drive knows as list_dma. False if the
 * range or the memory cannot be described. */
bool build_rw(const NvmeDriver &d, IOMemoryDescriptor *md, uint64_t md_offset, uint64_t lba, uint32_t nblocks,
              bool is_write, volatile uint64_t *list, uint64_t list_dma, NvmeSqe &io) noexcept;

/* nvme_core_parallel.cpp. start_parallel: before the block device is published; sets d.parallel if it can be. */
void start_parallel(NvmeDriver &d) noexcept;
IOReturn parallel_rw(NvmeDriver &d, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks, bool is_write,
                     uint64_t &moved) noexcept;
/* A command without data (bytes 0), or with up to a page to or from the drive. */
bool parallel_command(NvmeDriver &d, NvmeSqe cmd, const void *out, void *in, uint32_t bytes) noexcept;
bool parallel_drain(NvmeDriver &d, uint64_t timeout_us) noexcept;

} // namespace malum::nvme_core
