// SPDX-License-Identifier: MIT
/* Host test: nvme_request_memory_driver.cpp for nvme_core.cpp, the NVMe driver of the boards without a driver of
 * their own. test_request_memory.py cuts its read/write path out. */

#include "fake_descriptors.hpp"
#if __has_include("request_memory.hpp")
#include "request_memory.hpp"
#endif

namespace malum {

constexpr uint64_t kDiskBytes = 8ULL << 20;
constexpr uint32_t kPrpPageSize = 4096u, kMaxPrpListEntries = 512u;
constexpr uint8_t kIoWrite = 1u, kIoRead = 2u;
uint8_t g_disk[kDiskBytes];
bool g_own_buffer;
uint64_t g_moved;

struct NvmeSqe {
    uint8_t opc;
    uint32_t nsid;
    uint64_t prp1, prp2;
    uint32_t cdw10, cdw11, cdw12;
};
struct PrpList {
    uint64_t phys = 1u;
    template <typename T> T *as() const { return reinterpret_cast<T *>(g_list); }
    static uint64_t g_list[512];
};
uint64_t PrpList::g_list[512];
struct NvmeDriver {
    struct {
        uint32_t sector_bytes = 512u, max_transfer_bytes = 256u * 1024u;
        uint64_t total_blocks = kDiskBytes / 512u;
    } info;
    bool online = true;
    bool buffer_held = false;
    const char *tag = "[TEST]";
    bool cache_maintenance = true;
    int lock = 0;
    void (*activity)() = nullptr;
    uint64_t read_ops = 0u, write_ops = 0u;
    PrpList prp_list_dma;
    uint64_t to_dma(uint64_t pa) const { return pa + 0x1000000000ULL; }
} g_drive;
NvmeDriver *g_nvme = &g_drive;

namespace platform {
struct ScopedIoLock {
    explicit ScopedIoLock(int &) {}
    ~ScopedIoLock() {}
};
void dsb_st() {}
} // namespace platform

/* The drive: walks the PRPs, page by page. It can fail a command, or fail it and not be stopped. */
enum class Drive { works, fails, held };
Drive g_behaves = Drive::works;
bool submit_io_cmd_locked(NvmeDriver &d, const NvmeSqe &cmd, uint64_t) {
    d.buffer_held = false;
    if (!d.online) return false;
    if (g_behaves != Drive::works) {
        if (g_behaves == Drive::held) {
            d.buffer_held = true;
            d.online = false;
        }
        return false;
    }
    uint8_t *medium = g_disk + cmd.cdw10 * 512ULL;
    uint64_t left = (cmd.cdw12 + 1ULL) * 512u, page = cmd.prp1 - 0x1000000000ULL;
    const uint64_t pages = (left + page % kPrpPageSize + kPrpPageSize - 1u) / kPrpPageSize;
    for (uint32_t n = 0u; left > 0u; ++n) {
        if (n == 1u && pages == 2u) page = cmd.prp2 - 0x1000000000ULL;
        if (n >= 1u && pages > 2u) page = d.prp_list_dma.g_list[n - 1u] - 0x1000000000ULL;
        uint64_t bytes = kPrpPageSize - page % kPrpPageSize;
        if (bytes > left) bytes = left;
        std::memcpy(cmd.opc == kIoRead ? fake::at(page) : medium,
                    cmd.opc == kIoRead ? medium : fake::at(page), bytes);
        medium += bytes;
        left -= bytes;
    }
    if (fake::g_buffers > 0) g_own_buffer = true;
    return true;
}

void completed(void *, void *, IOReturn status, uint64_t bytes) {
    CHECK(status == kIOReturnSuccess);
    g_moved = bytes;
}

#include "nvme_request.inc"

int g_completions;
IOReturn g_status;
void failed(void *, void *, IOReturn status, uint64_t bytes) {
    ++g_completions;
    g_status = status;
    g_moved = bytes;
}

/* A request that the drive does not carry out. completions: how often the caller hears of it. */
void refused(const char *name, fake::Type type, IODirection dir, Drive drive, int completions, int kept) {
    g_case = name;
    fake::Descriptor whole = fake::general(dir, 4096u, fake::kPhysBase, 4096u);
    fake::Descriptor wrapped = fake::wrap(type, {&whole}, 0u, 4096u);
    g_drive.online = true;
    g_behaves = drive;
    g_completions = 0;
    g_status = kIOReturnSuccess;
    fake::g_buffers = 0;
    IOStorageCompletion done{};
    done.action = failed;
    CHECK(blk_doAsyncReadWrite(nullptr, type == fake::Type::General ? whole.md() : wrapped.md(), 8u, 8u,
                               nullptr, &done) == kIOReturnSuccess);
    CHECK(g_completions == completions);
    if (completions) CHECK(g_status == kIOReturnIOError && g_moved == 0u);
    CHECK(fake::g_buffers == kept);
    g_behaves = Drive::works;
}

} // namespace malum

int main() {
    fake::every_type(
        g_disk, kDiskBytes, [](IOMemoryDescriptor *md, uint64_t block, uint64_t bytes, bool &direct) {
            IOStorageCompletion done{};
            done.action = completed;
            g_own_buffer = false;
            g_moved = 0u;
            CHECK(blk_doAsyncReadWrite(nullptr, md, block, bytes / 512u, nullptr, &done) == kIOReturnSuccess);
            direct = !g_own_buffer;
            return g_moved;
        });
    using fake::Type;
    refused("write fails", Type::General, kIODirectionOut, Drive::fails, 1, 0);
    refused("read fails", Type::General, kIODirectionIn, Drive::fails, 1, 0);
    /* The drive only reads a write's buffer. A read's buffer it may still write: the request stays open. */
    refused("write, drive not stopped", Type::General, kIODirectionOut, Drive::held, 1, 0);
    refused("read, drive not stopped", Type::General, kIODirectionIn, Drive::held, 0, 0);
    /* Through a buffer of the driver's own, that one is kept and the caller gets its error. */
    refused("bounced read fails", Type::Deblocker, kIODirectionIn, Drive::fails, 1, 0);
    refused("bounced read, drive not stopped", Type::Deblocker, kIODirectionIn, Drive::held, 1, 1);
    if (g_failures) return 1;
    std::puts("nvme core request memory: OK");
    return 0;
}
