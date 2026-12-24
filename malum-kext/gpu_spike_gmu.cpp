/* Step 4: GMU memory, RSCC start, firmware load, boot, HFI start, GX power (spec "Sequence", steps 5-7).
 * The register lists are gpu_gmu_boot's (PDDRMmsm X13s values, audited); this file only orders and bounds them. */

#include "gpu_gmu.hpp"
#include "gpu_gmu_boot.hpp"
#include "gpu_spike_state.hpp"

namespace malum::gpu_spike {

namespace {

constexpr uint32_t gmu_off(uint32_t word) { return (word - 0x1a800) * 4; }
constexpr uint32_t kRsccControlReq = gmu_off(0x23b07), kRsccControlAck = gmu_off(0x23b08);
constexpr uint32_t kRsccSeqBusyDrv0 = 0x0101 * 4, kRscStatus0Drv0 = 0x0004 * 4; /* in the RSCC window */
constexpr uint32_t kCxFalnextIntf = gmu_off(0x1f8f1), kCxFalIntf = gmu_off(0x1f8f0);
constexpr uint32_t kHost2GmuIntrSet = gmu_off(0x1f994), kGmu2HostIntrInfo = gmu_off(0x1f992),
                   kGmu2HostIntrClr = gmu_off(0x1f991);
constexpr uint32_t kItcmOff = gmu_off(gmu::kItcmWindowWord), kDtcmOff = gmu_off(gmu::kDtcmWindowWord);
constexpr uint32_t kGxGdscr = 0x100c, kPwrOn = 1u << 31;
constexpr size_t kMaxBlocks = 64;

Win win_of(gmu::Win w) {
    switch (w) {
    case gmu::Win::Gpu:
        return Win::Gpu;
    case gmu::Win::Rscc:
        return Win::Rscc;
    case gmu::Win::Pdc:
        return Win::Pdc;
    case gmu::Win::Gmu:
        break;
    }
    return Win::Gmu;
}

void apply(const Env &e, const gmu::Write *w, size_t n) {
    for (size_t i = 0; i < n; ++i) e.wr(e.ctx, win_of(w[i].win), w[i].off, w[i].value);
}

/* Payload word i of a block (little-endian, zero past its size). */
uint32_t payload_word(const Firmware &fw, const gmu::Block &b, uint32_t i) {
    uint32_t w = 0;
    for (uint32_t k = 0; k < 4; ++k) {
        const uint32_t at = 4 * i + k;
        if (at < b.size) w |= uint32_t(fw.gmu[b.payload + at]) << (8 * k);
    }
    return w;
}

/* Every gmu::kRanges entry backed by DMA chunks, mapped privileged in the GMU bank. */
int back_ranges(State &s) {
    for (const gmu::Range &r : gmu::kRanges) {
        for (uint32_t done = 0; done < r.size;) {
            const uint32_t len = r.size - done < kChunk ? r.size - done : kChunk;
            Alloc a{};
            if (!alloc(s, len, a) || s.ngmu >= kMaxAllocs) {
                s.e.log("[Q8B-GPU] step 4 failed: no memory for GMU range 0x%08x (+0x%x)\n", r.va, done);
                return kNoMem;
            }
            const int rc = gpu_smmu::map(s.smmu, s.gmu_root, kBankGmu, false, r.va + done, a.phys, a.size,
                                         gpu_smmu::kPermPriv);
            if (rc != gpu_smmu::kOk) {
                s.e.log("[Q8B-GPU] step 4 failed: mapping GMU address 0x%08x (err %d)\n", r.va + done, uint32_t(rc));
                return rc;
            }
            s.gmu_maps[s.ngmu++] = GmuMap{r.va + done, len, a.cpu};
            done += len;
        }
    }
    return kOk;
}

int load_firmware(State &s) {
    const Env &e = s.e;
    gmu::Block blocks[kMaxBlocks];
    size_t n = 0;
    if (gmu::parse_image(s.fw.gmu, s.fw.gmu_len, blocks, kMaxBlocks, &n) != gmu::kOk) return kInval; /* checked in step 0 */
    for (size_t i = 0; i < n; ++i) {
        const gmu::Block &b = blocks[i];
        const uint32_t words = (b.size + 3) / 4;
        if (b.dest == gmu::Dest::Itcm || b.dest == gmu::Dest::Dtcm) {
            const uint32_t base = b.dest == gmu::Dest::Itcm ? kItcmOff + b.va : kDtcmOff + (b.va - gmu::kDtcmBase);
            for (uint32_t k = 0; k < words; ++k) e.wr(e.ctx, Win::Gmu, base + 4 * k, payload_word(s.fw, b, k));
        } else if (b.dest == gmu::Dest::Memory) {
            uint8_t *dst = gmu_cpu(s, b.va, words * 4);
            if (!dst) {
                e.log("[Q8B-GPU] step 4 failed: firmware block at GMU 0x%08x (%u bytes) has no memory\n", b.va, b.size);
                return kInval;
            }
            for (uint32_t k = 0; k < words; ++k)
                reinterpret_cast<volatile uint32_t *>(dst)[k] = payload_word(s.fw, b, k);
        }
    }
    e.barrier(e.ctx);
    e.log("[Q8B-GPU] step 4 firmware: %u blocks loaded\n", uint32_t(n), 0);
    return kOk;
}

void hfi_barrier(void *ctx) {
    const State &s = *static_cast<State *>(ctx);
    s.e.barrier(s.e.ctx);
}
void hfi_doorbell(void *ctx) {
    const State &s = *static_cast<State *>(ctx);
    s.e.wr(s.e.ctx, Win::Gmu, kHost2GmuIntrSet, 1);
}
bool hfi_pending(void *ctx) {
    const State &s = *static_cast<State *>(ctx);
    return (s.e.rd(s.e.ctx, Win::Gmu, kGmu2HostIntrInfo) & 1u) != 0;
}
void hfi_clear(void *ctx) {
    const State &s = *static_cast<State *>(ctx);
    s.e.wr(s.e.ctx, Win::Gmu, kGmu2HostIntrClr, 1);
}
void hfi_delay(void *ctx, uint32_t us) {
    const State &s = *static_cast<State *>(ctx);
    s.e.delay_us(s.e.ctx, us);
}

int send(State &s, uint32_t *hfi, const gmu::Msg &m) {
    const gmu::HfiEnv h{&s, hfi_barrier, hfi_doorbell, hfi_pending, hfi_clear, hfi_delay};
    const int rc = gmu::hfi_send(h, hfi, s.hfi_seq, m.id, m.payload, m.n);
    if (rc != gmu::kOk) s.e.log("[Q8B-GPU] step 4 failed: HFI message %u (err %d)\n", m.id, uint32_t(rc));
    return rc;
}

} // namespace

int handoff_clock(void *ctx, bool low) noexcept {
    State &s = *static_cast<State *>(ctx);
    uint32_t *hfi = reinterpret_cast<uint32_t *>(gmu_cpu(s, gmu::kHfiTable, gmu::kHfiWords * 4));
    if (!hfi || s.smmu_down) return kInval;
    return send(s, hfi, low ? gmu::kVoteIdle : gmu::kVote) == gmu::kOk ? kOk : kIo;
}

int step_gmu(State &s) noexcept {
    const Env &e = s.e;
    if (int rc = back_ranges(s); rc != kOk) return rc;
    uint32_t *hfi = reinterpret_cast<uint32_t *>(gmu_cpu(s, gmu::kHfiTable, gmu::kHfiWords * 4));
    if (!hfi) {
        e.log("[Q8B-GPU] step 4 failed: HFI table 0x%08x not in GMU memory\n", gmu::kHfiTable, 0);
        return kInval;
    }

    /* a6xx_gmu_rpmh_init: the sequencer's program first (without it nothing answers the request below), and once
     * to sleep, which ends in the state the start expects */
    apply(e, gmu::kRscc, gmu::kRsccWrites);
    e.barrier(e.ctx);
    e.wr(e.ctx, Win::Gmu, kRsccControlReq, 1);
    if (!poll(e, Win::Rscc, kRscStatus0Drv0, 1u << 16, 1u << 16, 100, 10000))
        e.log("[Q8B-GPU] step 4: the GPU RSC did not go to sleep (status 0x%08x)\n",
              e.rd(e.ctx, Win::Rscc, kRscStatus0Drv0), 0); /* Linux goes on, too */
    e.wr(e.ctx, Win::Gmu, kRsccControlReq, 0);

    /* a6xx_rpmh_start (spec 5.3) */
    e.wr(e.ctx, Win::Gmu, kCxFalnextIntf, 1);
    e.wr(e.ctx, Win::Gmu, kCxFalIntf, 1);
    e.wr(e.ctx, Win::Gmu, kRsccControlReq, 1u << 1);
    if (!poll(e, Win::Gmu, kRsccControlAck, 1u << 1, 1u << 1, 100, 10000) ||
        !poll(e, Win::Rscc, kRsccSeqBusyDrv0, ~0u, 0, 100, 10000)) {
        e.log("[Q8B-GPU] step 4 failed: RSCC start (ack 0x%08x, seq busy 0x%08x)\n",
              e.rd(e.ctx, Win::Gmu, kRsccControlAck), e.rd(e.ctx, Win::Rscc, kRsccSeqBusyDrv0));
        return kTimeout;
    }
    e.wr(e.ctx, Win::Gmu, kRsccControlReq, 0);

    if (int rc = load_firmware(s); rc != kOk) return rc;
    gmu::hfi_table_init(hfi);
    e.barrier(e.ctx);
    apply(e, gmu::kBoot, gmu::kBootWrites); /* ends with the CM3 reset pulse */
    if (!poll(e, Win::Gmu, gmu::kFwInitResultOff, 0x1ffu, gmu::kFwInitDone, gmu::kFwInitBudget.poll_us,
              gmu::kFwInitBudget.total_us)) {
        e.log("[Q8B-GPU] step 4 failed: CM3_FW_INIT_RESULT=0x%08x, not 0x100 within 100 ms\n",
              e.rd(e.ctx, Win::Gmu, gmu::kFwInitResultOff), 0);
        return kTimeout;
    }
    e.log("[Q8B-GPU] step 4 GMU firmware running\n", 0, 0);

    e.wr(e.ctx, Win::Gmu, gmu::kHfiCtrlInitOff, 1);
    if (!poll(e, Win::Gmu, gmu::kHfiCtrlStatusOff, 1u, 1u, gmu::kHfiStatusBudget.poll_us,
              gmu::kHfiStatusBudget.total_us)) {
        e.log("[Q8B-GPU] step 4 failed: HFI_CTRL_STATUS=0x%08x, no init within 10 ms\n",
              e.rd(e.ctx, Win::Gmu, gmu::kHfiCtrlStatusOff), 0);
        return kTimeout;
    }
    for (const gmu::Msg &m : gmu::kInit)
        if (int rc = send(s, hfi, m); rc != gmu::kOk) return rc == gmu::kTimeout ? kTimeout : kIo;
    apply(e, gmu::kAfterInit, 2);
    if (int rc = send(s, hfi, gmu::kVote); rc != gmu::kOk) return rc == gmu::kTimeout ? kTimeout : kIo;
    apply(e, gmu::kScache, 2);

    /* GPU OOB: the GMU firmware powers GX (spec step 7) */
    e.wr(e.ctx, Win::Gmu, kHost2GmuIntrSet, gmu::kOobGpuRequest);
    if (!poll(e, Win::Gmu, kGmu2HostIntrInfo, gmu::kOobGpuGranted, gmu::kOobGpuGranted, gmu::kOobBudget.poll_us,
              gmu::kOobBudget.total_us)) {
        e.log("[Q8B-GPU] step 4 failed: GPU OOB not granted (GMU2HOST_INTR_INFO=0x%08x)\n",
              e.rd(e.ctx, Win::Gmu, kGmu2HostIntrInfo), 0);
        return kTimeout;
    }
    e.wr(e.ctx, Win::Gmu, kGmu2HostIntrClr, gmu::kOobGpuRelease);
    const uint32_t gx = e.rd(e.ctx, Win::Gpucc, kGxGdscr);
    if (!(gx & kPwrOn)) {
        /* no GPU register may be read with GX off: stop here */
        e.log("[Q8B-GPU] step 4 failed: GX GDSCR=0x%08x still off after the OOB grant\n", gx, 0);
        return kIo;
    }
    e.log("[Q8B-GPU] step 4 GX on (GDSCR=0x%08x), %u HFI messages acknowledged\n", gx, s.hfi_seq);
    return kOk;
}

} // namespace malum::gpu_spike
