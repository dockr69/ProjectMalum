/* nvme_core with many commands in flight (nvme_parallel.hpp), once the block device is published. Only with coherent
 * DMA: then no cache maintenance is needed around a command. Everything before that, and all of it with the boot-arg
 * malum_nvme_serial=1, runs one command at a time in nvme_core.cpp. */

#include "nvme_core_internal.hpp"
#include "nvme_diag.hpp"
#include "nvme_diag_kernel.hpp"

namespace malum::nvme_core {

namespace {

struct Env {
    using Sqe = NvmeSqe;
    using Cqe = NvmeCqe;
    NvmeDriver &d;

    void lock() noexcept { kpi_IOLockLock(d.lock); }
    void unlock() noexcept { kpi_IOLockUnlock(d.lock); }
    /* The wait is queued before the lock is dropped, so a wakeup sent under the lock is never lost. */
    void unlock_and_sleep(void *channel) noexcept {
        uint64_t now_abs = 0ULL, delta_abs = 0ULL;
        kpi_clock_get_uptime(&now_abs);
        kpi_nanoseconds_to_absolutetime(1000000ULL, &delta_abs);
        const int w = kpi_assert_wait_deadline(channel, kThreadUnint, now_abs + delta_abs);
        kpi_IOLockUnlock(d.lock);
        if (w == kThreadWaiting) (void)kpi_thread_block(nullptr);
    }
    void wake(void *channel) noexcept { (void)kpi_thread_wakeup_prim(channel, true, kThreadAwakened); }
    void pause() noexcept {
        for (int i = 0; i < 32; ++i)
            __asm__ volatile("yield" ::: "memory");
    }
    uint64_t now_us() const noexcept { return now_usec(); }
    void barrier() const noexcept { platform::dsb_ld(); }

    uint32_t depth() const noexcept { return d.io_q.depth; }
    void put(const NvmeSqe &cmd) noexcept { put_command(d, d.io_q, cmd); }
    volatile NvmeCqe *completions() const noexcept { return d.io_q.cq_dma.as<volatile NvmeCqe>(); }
    uint16_t &head() noexcept { return d.io_q.cq_head; }
    uint8_t &expected_phase() noexcept { return d.io_q.cq_phase; }
    void consumed() noexcept {
        platform::dsb_ld(); /* the entries are read before the drive may write their slots again */
        ring_cq_doorbell(d, d.io_q);
    }
    bool online() const noexcept { return d.online; }
    bool needs_reset() const noexcept { return d.needs_reset; }
    void ask_reset() noexcept {
        ++d.io_errors;
        d.needs_reset = true;
    }
    /* Offline already means it is being shut down: it is only stopped then. */
    void recover() noexcept {
        if (d.online)
            (void)nvme_recover_controller_locked(d);
        else
            (void)stop_controller(d);
    }
    bool may_write() const noexcept { return d.may_write; }
    bool fatal() const noexcept { return (d.bar0.rd32(kRegCsts) & (1u << 1)) != 0u; }
    void timed_out(const NvmeSqe &cmd, uint64_t us) noexcept {
        ++d.io_errors;
        nvme_diag::timeout<NvmeCqe>(d, d.io_q, cmd, static_cast<uint32_t>(us / 1000u), d.bar0.rd32(kRegCsts),
                                    nvme_diag::kLog, [](uint32_t delay) noexcept { kpi_IODelay(delay); });
        d.late_q = &d.io_q;
    }
    void refused(const NvmeSqe &cmd, uint16_t status) noexcept {
        ++d.io_errors;
        nvme_diag::answer(d, d.io_q, cmd, cmd.cid, status, d.bar0.rd32(kRegCsts), nvme_diag::kLog);
    }
};

using Engine = nvme::parallel::Engine<Env>;

uint8_t *slot_page(const NvmeDriver &d, int i) noexcept {
    return d.slot_pages.as<uint8_t>() + static_cast<size_t>(i) * kPrpPageSize;
}
uint64_t slot_page_dma(const NvmeDriver &d, int i) noexcept {
    return d.to_dma(d.slot_pages.phys + static_cast<uint64_t>(i) * kPrpPageSize);
}

} // namespace

void start_parallel(NvmeDriver &d) noexcept {
    uint32_t serial = 0u, pollers = 1u;
    if (kpi_PE_parse_boot_argn("malum_nvme_serial", &serial, sizeof(serial)) && serial != 0u) {
        klog("%s one command at a time (malum_nvme_serial)\n", d.tag);
        return;
    }
    if (!d.coherent_dma || d.cache_maintenance || d.parallel) return;
    if (!d.slot_pages.alloc(nvme::parallel::kSlots * kPrpPageSize, kPrpPageSize, true)) {
        klog("%s no memory for parallel commands: one at a time\n", d.tag);
        return;
    }
    (void)kpi_PE_parse_boot_argn("malum_nvme_pollers", &pollers, sizeof(pollers));
    d.io.poller_max = pollers < 1u ? 1u : pollers > nvme::parallel::kSlots ? nvme::parallel::kSlots : pollers;
    d.parallel = true;
    klog("%s up to %u commands in flight, %u waiter(s) poll\n", d.tag, nvme::parallel::kSlots, d.io.poller_max);
}

IOReturn parallel_rw(NvmeDriver &d, IOMemoryDescriptor *buffer, uint64_t block, uint64_t nblks, bool is_write,
                     uint64_t &moved) noexcept {
    const uint64_t sb = d.info.sector_bytes, first = moved / sb;
    if (first >= nblks) return kIOReturnSuccess;
    Env env{d};
    const nvme::parallel::Moved m = Engine(env, d.io).transfer(
        nblks - first, d.info.max_transfer_bytes / sb, is_write,
        [&](int i, uint64_t at, uint64_t n, NvmeSqe &cmd) noexcept {
            const uint64_t from = first + at;
            return build_rw(d, buffer, from * sb, block + from, static_cast<uint32_t>(n), is_write,
                            reinterpret_cast<volatile uint64_t *>(slot_page(d, i)), slot_page_dma(d, i), cmd)
                       ? 0
                       : 1;
        });
    moved += m.done * sb;
    __atomic_add_fetch(is_write ? &d.write_ops : &d.read_ops, 1ULL, __ATOMIC_RELAXED);
    if (m.end == nvme::parallel::End::kHeld) return kBufferHeld;
    return m.end == nvme::parallel::End::kOk ? kIOReturnSuccess : kIOReturnIOError;
}

/* One command that moves at most a page of the driver's own. */
bool parallel_command(NvmeDriver &d, NvmeSqe cmd, const void *out, void *in, uint32_t bytes) noexcept {
    if (bytes > kPrpPageSize) return false;
    Env env{d};
    return Engine(env, d.io).run(
        [&](int i, NvmeSqe &sqe) noexcept {
            sqe = cmd;
            if (!bytes) return;
            if (out) mem_copy(slot_page(d, i), out, bytes);
            sqe.prp1 = slot_page_dma(d, i);
        },
        [&](int i) noexcept {
            if (in) mem_copy(in, slot_page(d, i), bytes);
        });
}

bool parallel_drain(NvmeDriver &d, uint64_t timeout_us) noexcept {
    Env env{d};
    return Engine(env, d.io).drain(timeout_us);
}

} // namespace malum::nvme_core
