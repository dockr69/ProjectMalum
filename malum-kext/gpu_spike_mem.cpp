/* The spike's memory: DMA chunks, the GPU SMMU (step 3) and the SQE image (step 5). */

#include "gpu_spike_state.hpp"

namespace malum::gpu_spike {

namespace {

constexpr uint32_t kPage = 0x1000;

uint64_t *smmu_alloc_table(void *ctx, uint64_t *phys) {
    State &s = *static_cast<State *>(ctx);
    Alloc a{};
    if (!alloc(s, kPage, a)) return nullptr;
    *phys = a.phys;
    return reinterpret_cast<uint64_t *>(a.cpu);
}
void smmu_free_table(void *, uint64_t) {} /* never: the spike frees nothing */
uint64_t *smmu_table_va(void *ctx, uint64_t phys) {
    return reinterpret_cast<uint64_t *>(cpu_of(*static_cast<State *>(ctx), phys));
}
int smmu_flush(void *ctx, int bank) {
    const State &s = *static_cast<State *>(ctx);
    const uint32_t cb = s.cb_base + uint32_t(bank) * s.page;
    s.e.wr(s.e.ctx, Win::Smmu, cb + kCbTlbiAll, 0);
    s.e.wr(s.e.ctx, Win::Smmu, cb + kCbTlbSync, 0);
    return poll(s.e, Win::Smmu, cb + kCbTlbStatus, 1u, 0u, 1, 10000) ? gpu_smmu::kOk : gpu_smmu::kTimeout;
}
void smmu_barrier(void *ctx) {
    const State &s = *static_cast<State *>(ctx);
    s.e.barrier(s.e.ctx);
}

void write_bank(const State &s, int bank, uint64_t ttbr0, uint64_t ttbr1) {
    gpu_smmu::BankWrite w[gpu_smmu::kBankWrites];
    const size_t n = gpu_smmu::bank_config(bank, gpu_smmu::Walk::NonCacheable, ttbr0, ttbr1, w, gpu_smmu::kBankWrites);
    const uint32_t cb = s.cb_base + uint32_t(bank) * s.page;
    for (size_t i = 0; i < n; ++i) {
        const uint32_t off = w[i].gr1 ? s.page + w[i].off : cb + w[i].off;
        s.e.wr(s.e.ctx, Win::Smmu, off, uint32_t(w[i].value));
        if (w[i].is64) s.e.wr(s.e.ctx, Win::Smmu, off + 4, uint32_t(w[i].value >> 32));
    }
}

} // namespace

/* Without a live SMMU the flush is skipped and succeeds: the stopped GPU caches no translation, and a client
 * freeing memory must still be able to finish. A table switch fails. */
int handoff_flush(void *ctx, int bank) noexcept {
    return static_cast<State *>(ctx)->smmu_down ? gpu_smmu::kOk : smmu_flush(ctx, bank);
}

int handoff_set_ttbr0(void *ctx, uint64_t table) noexcept {
    if (static_cast<State *>(ctx)->smmu_down) return kIo;
    const State &s = *static_cast<State *>(ctx);
    if (table == 0 || (table & ~gpu_smmu::kDescAddr) != 0) return gpu_smmu::kInval;
    const uint32_t cb = s.cb_base + uint32_t(kBankGpu) * s.page;
    s.e.barrier(s.e.ctx);
    s.e.wr(s.e.ctx, Win::Smmu, cb + kCbTtbr0, uint32_t(table)); /* ASID 0 in bits 63:48 */
    s.e.wr(s.e.ctx, Win::Smmu, cb + kCbTtbr0 + 4, uint32_t(table >> 32));
    return smmu_flush(ctx, kBankGpu);
}

void reset_for_replay(State &s) noexcept {
    s.replay = s.nallocs;
    s.ngmu = s.hfi_seq = 0;
    s.nallocs = 0;
    s.page = s.cb_base = s.num_smr = 0;
    s.smmu = gpu_smmu::Env{};
    s.gpu_user = s.gpu_kernel = s.gmu_root = gpu_smmu::Root{};
    s.sqe_iova = 0;
    s.ring = gpu_ring::Ring(nullptr, nullptr);
    s.memptrs = s.sentinel = nullptr;
}

void reset(State &s, const Env &e, const Firmware &fw) noexcept {
    s.e = e;
    s.fw = fw;
    s.replay = s.nsmr = 0;
    s.smmu_down = false;
    s.nallocs = s.ngmu = s.hfi_seq = 0;
    s.page = s.cb_base = s.num_smr = 0;
    s.smmu = gpu_smmu::Env{};
    s.gpu_user = s.gpu_kernel = s.gmu_root = gpu_smmu::Root{};
    s.sqe_iova = 0;
    s.ring = gpu_ring::Ring(nullptr, nullptr);
    s.memptrs = s.sentinel = nullptr;
}

bool alloc(State &s, uint32_t size, Alloc &out) noexcept {
    if (s.nallocs >= kMaxAllocs || size == 0) return false;
    size = (size + kPage - 1) & ~(kPage - 1);
    if (s.nallocs < s.replay) {
        /* the re-run asks in the same order for the same sizes; anything else is a bug, not a new allocation */
        const Alloc &a = s.allocs[s.nallocs];
        if (a.size != size) return false;
        volatile uint64_t *z = reinterpret_cast<volatile uint64_t *>(a.cpu); /* device memory: plain stores */
        for (uint32_t i = 0; i < size / 8; ++i) z[i] = 0;
        ++s.nallocs;
        out = a;
        return true;
    }
    uint64_t phys = 0;
    uint8_t *cpu = nullptr;
    if (!s.e.dma_alloc(s.e.ctx, size, &phys, &cpu) || !cpu || (phys & (kPage - 1))) return false;
    out = Alloc{phys, cpu, size};
    s.allocs[s.nallocs++] = out;
    return true;
}

uint8_t *cpu_of(const State &s, uint64_t phys) noexcept {
    for (uint32_t i = 0; i < s.nallocs; ++i) {
        const Alloc &a = s.allocs[i];
        if (phys >= a.phys && phys - a.phys < a.size) return a.cpu + (phys - a.phys);
    }
    return nullptr;
}

uint8_t *gmu_cpu(const State &s, uint32_t va, uint32_t len) noexcept {
    for (uint32_t i = 0; i < s.ngmu; ++i) {
        const GmuMap &m = s.gmu_maps[i];
        if (va >= m.va && va - m.va <= m.size && len <= m.size - (va - m.va)) return m.cpu + (va - m.va);
    }
    return nullptr;
}

bool poll(const Env &e, Win w, uint32_t off, uint32_t mask, uint32_t want, uint32_t poll_us,
          uint32_t total_us) noexcept {
    for (uint32_t t = 0;; t += poll_us) {
        if ((e.rd(e.ctx, w, off) & mask) == want) return true;
        if (t >= total_us) return false;
        e.delay_us(e.ctx, poll_us);
    }
}

/* Step 3: stage-1 tables for the GPU (bank 0: TTBR0 empty, TTBR1 kernel) and the GMU (bank 1), the three
 * stream matches, translation on. Firmware entries are left alone: only invalid SMRs are taken. */
int step_smmu(State &s) noexcept {
    const Env &e = s.e;
    const uint32_t cr0 = e.rd(e.ctx, Win::Smmu, kSmmuCr0), idr0 = e.rd(e.ctx, Win::Smmu, kSmmuIdr0),
                   idr1 = e.rd(e.ctx, Win::Smmu, kSmmuIdr1);
    e.log("[Q8B-GPU] step 3 SMMU sCR0=0x%08x IDR1=0x%08x\n", cr0, idr1);
    s.page = (idr1 & (1u << 31)) ? 0x10000u : 0x1000u;
    s.cb_base = (1u << (((idr1 >> 28) & 7u) + 1)) * s.page;
    s.num_smr = idr0 & 0xffu;
    const uint32_t num_cb = idr1 & 0xffu;
    if (s.page != 0x1000u || num_cb < 2 || s.num_smr < 3 || s.cb_base + 2 * s.page > 0x20000u) {
        e.log("[Q8B-GPU] step 3 failed: SMMU geometry not as expected (IDR0=0x%08x IDR1=0x%08x)\n", idr0, idr1);
        return kInval;
    }
    s.smmu = gpu_smmu::Env{&s, smmu_alloc_table, smmu_free_table, smmu_table_va, smmu_flush, smmu_barrier};
    if (gpu_smmu::root_new(s.smmu, s.gpu_user) != gpu_smmu::kOk ||
        gpu_smmu::root_new(s.smmu, s.gpu_kernel) != gpu_smmu::kOk ||
        gpu_smmu::root_new(s.smmu, s.gmu_root) != gpu_smmu::kOk) {
        e.log("[Q8B-GPU] step 3 failed: no memory for the page-table roots (%u allocations)\n", s.nallocs, 0);
        return kNoMem;
    }
    e.barrier(e.ctx);
    write_bank(s, kBankGpu, s.gpu_user.phys, s.gpu_kernel.phys);
    write_bank(s, kBankGmu, s.gmu_root.phys, 0);

    struct Match {
        uint32_t sid;
        int bank;
    };
    constexpr Match kMatches[] = {{0x0, kBankGpu}, {0x1, kBankGpu}, {0x5, kBankGmu}};
    uint32_t next = 0;
    const bool again = s.nsmr == 3; /* a recovery: our own matches, whether CX lost them or not */
    for (uint32_t i = 0; i < 3; ++i) {
        const Match &m = kMatches[i];
        if (again) next = s.smr[i];
        while (!again && next < s.num_smr && (e.rd(e.ctx, Win::Smmu, kSmmuSmr + 4 * next) & kSmrValid)) ++next;
        if (next >= s.num_smr) {
            e.log("[Q8B-GPU] step 3 failed: no free stream-match register for SID 0x%x (%u in use)\n", m.sid,
                  s.num_smr);
            return kInval;
        }
        e.wr(e.ctx, Win::Smmu, kSmmuS2cr + 4 * next, uint32_t(m.bank)); /* translate through the bank */
        e.wr(e.ctx, Win::Smmu, kSmmuSmr + 4 * next, kSmrValid | kSidMask << 16 | m.sid);
        e.log("[Q8B-GPU] step 3 SID 0x%x -> SMR %u\n", m.sid, next);
        s.smr[i] = next++;
    }
    s.nsmr = 3;
    if (cr0 & kCr0ClientPd) e.wr(e.ctx, Win::Smmu, kSmmuCr0, cr0 & ~kCr0ClientPd);
    constexpr int kBanks[] = {kBankGpu, kBankGmu};
    for (int bank : kBanks)
        if (smmu_flush(&s, bank) != gpu_smmu::kOk) {
            e.log("[Q8B-GPU] step 3 failed: TLB sync of bank %u did not complete in 10 ms\n", uint32_t(bank), 0);
            return kTimeout;
        }
    return kOk;
}

/* Step 5: the SQE microcode without its version word (a6xx_ucode_load copies fw + 4) in a buffer the CP reads
 * through the kernel half; CP_SQE_INSTR_BASE is written with hw_init (step 7). */
int step_sqe(State &s) noexcept {
    const uint32_t len = uint32_t(s.fw.sqe_len) - 4;
    Alloc a{};
    if (!alloc(s, len, a)) {
        s.e.log("[Q8B-GPU] step 5 failed: no memory for the SQE image (%u bytes)\n", len, 0);
        return kNoMem;
    }
    for (uint32_t i = 0; i < len; i += 4) {
        uint32_t w = 0;
        for (uint32_t k = 0; k < 4; ++k) w |= uint32_t(s.fw.sqe[4 + i + k]) << (8 * k);
        *reinterpret_cast<volatile uint32_t *>(a.cpu + i) = w; /* word stores: the CPU view is device memory */
    }
    s.e.barrier(s.e.ctx);
    /* Read-only but NOT privileged: CP_APRIV_CNTL (0x6e) raises ring fetch, PM4 accesses and the RPTR shadow,
     * not the SQE's own instruction fetch. Upstream maps it the same way (adreno_fw_create_bo, no MAP_PRIV). */
    const int rc = gpu_smmu::map(s.smmu, s.gpu_kernel, kBankGpu, true, kSqeIova, a.phys, a.size,
                                 gpu_smmu::kPermReadOnly);
    if (rc != gpu_smmu::kOk) {
        s.e.log("[Q8B-GPU] step 5 failed: mapping the SQE image (err %d)\n", uint32_t(rc), 0);
        return rc;
    }
    s.sqe_iova = kSqeIova;
    s.e.log("[Q8B-GPU] step 5 SQE image %u bytes, IOVA low word 0x%08x (kernel half, bit 48)\n", len,
            uint32_t(kSqeIova));
    return kOk;
}

void smmu_report(const State &s, uint32_t step) noexcept {
    if (s.cb_base == 0) return; /* step 3 never ran: the banks are not ours */
    const Env &e = s.e;
    for (uint32_t bank = 0; bank < 2; ++bank) {
        const uint32_t cb = s.cb_base + bank * s.page;
        const uint32_t fsr = e.rd(e.ctx, Win::Smmu, cb + kCbFsr);
        if (step) e.log("[Q8B-GPU] step %u SMMU bank %u", step, bank);
        else e.log("[Q8B-GPU] hang: SMMU bank %u", bank, 0);
        e.log(" FSR=0x%08x", fsr, 0);
        if (fsr == 0) {
            e.log(" (no fault)\n", 0, 0);
            continue;
        }
        e.log(" FAR=0x%08x", e.rd(e.ctx, Win::Smmu, cb + kCbFar + 4), 0);
        e.log("_%08x", e.rd(e.ctx, Win::Smmu, cb + kCbFar), 0);
        e.log(" FSYNR0=0x%08x\n", e.rd(e.ctx, Win::Smmu, cb + kCbFsynr0), 0);
    }
}

} // namespace malum::gpu_spike
