/* Apps side of the Q8B audio DSP link (q8b_adsp_link.hpp). */
#include "q8b_adsp_link.hpp"

#include "qcom_unixnu/QcomSmp2p.h"

namespace malum::q8b_adsp_link {

namespace {

bool lock(const Hw &hw) noexcept {
    for (uint32_t i = 0; i < kMutexTries; ++i) {
        hw.wr32(hw.ctx, Reg::kMutex, kAppsProcId);
        if (hw.rd32(hw.ctx, Reg::kMutex) == kAppsProcId) return true;
        if (hw.delay_us) hw.delay_us(hw.ctx, 10);
    }
    return false;
}

void unlock(const Hw &hw) noexcept { hw.wr32(hw.ctx, Reg::kMutex, 0); }

/* Makes the item if it is not there yet; true when it exists afterwards. */
bool make(Link &l, uint16_t item, uint32_t bytes) noexcept {
    if (!lock(l.hw)) {
        l.stage = Stage::kMutexBusy;
        return false;
    }
    const int rc = qcom_smem_alloc(&l.smem, &l.part, item, bytes);
    unlock(l.hw);
    if (rc != QcomSmemOk && rc != QcomSmemExists) {
        l.last_rc = rc;
        l.stage = Stage::kAllocFailed;
        return false;
    }
    return true;
}

/* The item's data, only when it holds at least min_bytes. */
volatile uint8_t *item(Link &l, uint16_t id, uint32_t min_bytes, uint32_t *bytes) noexcept {
    uint32_t at = 0, len = 0;
    const int rc = qcom_smem_find(&l.smem, &l.part, id, &at, &len);
    if (rc != QcomSmemOk || len < min_bytes) {
        l.last_rc = rc;
        return nullptr;
    }
    if (bytes) *bytes = len;
    return l.hw.smem + at;
}

/* What the DSP's SMP2P item says, checked before anything is written; 0: no answer to it can be given. */
uint32_t smp2p_answer_word(const volatile uint32_t *in) noexcept {
    const uint32_t version = in[1] & 0xff;
    if (in[0] != QCOM_SMP2P_MAGIC || version < 1 || version > 2 || in[2] != kAdspPid) return 0;  // pids: ADSP -> apps
    return version | ((in[1] >> 8) & QCOM_SMP2P_FEATURE_SSR_ACK) << 8;
}

void kick(void *ctx) {
    Link &l = *static_cast<Link *>(ctx);
    l.hw.wr32(l.hw.ctx, Reg::kIpccSend, kDoorbell);
    ++l.doorbells;
}

void on_state(void *ctx, QcomGlinkChannel *, int up) { static_cast<Link *>(ctx)->channel_up = up ? 1 : 0; }

void on_receive(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    Link &l = *static_cast<Link *>(ctx);
    if (l.stage == Stage::kReady) {
        if (l.packet) l.packet(l.packet_ctx, data, length);
        return;
    }
    switch (gpr_spf_receive(&l.spf, data, length)) {
    case SpfIsReady:
        l.stage = Stage::kReady;
        break;
    case SpfError:
        l.stage = l.spf.state == SpfGaveUp ? Stage::kApmGaveUp : Stage::kApmRefused;
        break;
    case SpfDone:
        l.stage = Stage::kApmGaveUp;
        break;
    default:
        break;
    }
}

} // namespace

Smp2p smp2p_open(Link &l, const Hw &hw) noexcept {
    l.hw = hw;
    l.stage = Stage::kIdle;
    l.smem = QcomSmem{hw.smem, hw.smem_size};
    if (qcom_smem_partition(&l.smem, QCOM_SMEM_HOST_APPS, kAdspPid, &l.part) != QcomSmemOk) return Smp2p::kNoPartition;
    volatile uint8_t *in = item(l, kItemSmp2pIn, QCOM_SMP2P_ITEM_BYTES, nullptr);
    if (!in) return Smp2p::kNoDspItem;
    const uint32_t word = smp2p_answer_word(reinterpret_cast<volatile uint32_t *>(in));
    if (!word) return Smp2p::kBadDspItem;
    if (!make(l, kItemSmp2pOut, QCOM_SMP2P_ITEM_BYTES))
        return l.stage == Stage::kMutexBusy ? Smp2p::kMutexBusy : Smp2p::kAllocFailed;
    volatile uint8_t *out = item(l, kItemSmp2pOut, QCOM_SMP2P_ITEM_BYTES, nullptr);
    if (!out) return Smp2p::kAllocFailed;
    QcomSmp2p s;
    auto *w = reinterpret_cast<volatile uint32_t *>(out);
    qcom_smp2p_init_out(&s, w, 0, kAdspPid);
    qcom_smp2p_add_entry(&s, "master-kernel");
    w[1] = word;  // the DSP's version, and only features both have
    hw.wr32(hw.ctx, Reg::kIpccSend, kSmp2pDoorbell);
    return Smp2p::kSent;
}

const char *smp2p_name(Smp2p s) noexcept {
    switch (s) {
    case Smp2p::kSent: return "item 429 written, ADSP rung";
    case Smp2p::kNoPartition: return "no SMEM partition shared with the ADSP";
    case Smp2p::kNoDspItem: return "the ADSP has no SMP2P item 443";
    case Smp2p::kBadDspItem: return "item 443 has no magic, version or pids to answer";
    case Smp2p::kMutexBusy: return "SMEM mutex held by another processor";
    case Smp2p::kAllocFailed: return "item 429 not made";
    }
    return "?";
}

bool finished(Stage s) noexcept {
    return s != Stage::kWaitRxFifo && s != Stage::kWaitChannel && s != Stage::kWaitApm;
}

Stage start(Link &l, const Hw &hw) noexcept {
    l.hw = hw;
    l.stage = Stage::kIdle;
    if (!l.intents) return l.stage = Stage::kAllocFailed;
    l.smem = QcomSmem{hw.smem, hw.smem_size};
    l.last_rc = qcom_smem_partition(&l.smem, QCOM_SMEM_HOST_APPS, kAdspPid, &l.part);
    if (l.last_rc != QcomSmemOk) return l.stage = Stage::kNoPartition;
    if (!make(l, kItemDesc, kDescBytes) || !make(l, kItemTx, kTxFifoBytes)) return l.stage;
    uint32_t tx_bytes = 0;
    volatile uint8_t *desc = item(l, kItemDesc, kDescBytes, nullptr);
    volatile uint8_t *tx = item(l, kItemTx, kTxFifoBytes, &tx_bytes);
    if (!desc || !tx) return l.stage = Stage::kAllocFailed;
    auto *d = reinterpret_cast<volatile uint32_t *>(desc);
    const QcomGlinkFifo txf{&d[1], &d[0], tx, tx_bytes, 0};
    const QcomGlinkFifo rxf{&d[3], &d[2], nullptr, 0, 0};
    qcom_glink_init(&l.glink, txf, rxf, kick, &l);
    static constexpr QcomGlinkClient kClient{on_state, on_receive};
    l.gpr = qcom_glink_channel(&l.glink, "adsp_apps", kIntentBytes, kIntents, l.intents, &kClient, &l, 0);
    gpr_spf_init(&l.spf, GPR_PORT_APM, kApmQueries);
    l.channel_up = 0;
    return l.stage = l.gpr ? Stage::kWaitRxFifo : Stage::kAllocFailed;
}

Stage poll(Link &l) noexcept {
    if (finished(l.stage)) return l.stage;
    if (l.stage == Stage::kWaitRxFifo) {
        uint32_t bytes = 0;
        volatile uint8_t *rx = item(l, kItemRx, 64, &bytes);
        if (!rx) return l.stage;
        qcom_glink_set_rx(&l.glink, rx, bytes);
        l.stage = Stage::kWaitChannel;
    }
    const int rc = qcom_glink_poll(&l.glink);
    if (rc == QcomGlinkCorrupt) {
        l.last_rc = rc;
        return l.stage = Stage::kLinkCorrupt;
    }
    if (finished(l.stage)) return l.stage;  // an answer arrived during the poll
    if (!l.channel_up) return l.stage = Stage::kWaitChannel;
    uint8_t query[GPR_HEADER_BYTES];
    const uint32_t n = gpr_spf_next(&l.spf, query);
    if (n) {
        const int sent = qcom_glink_send(&l.glink, l.gpr, query, n);
        if (sent != QcomGlinkOk) {
            l.spf.state = SpfIdle;  // not out yet: ask again on the next poll
            --l.spf.queries;
            --l.spf.token;
        }
    }
    if (l.spf.state == SpfGaveUp) return l.stage = Stage::kApmGaveUp;
    return l.stage = Stage::kWaitApm;
}

Stage service(Link &l) noexcept {
    if (l.stage != Stage::kReady) return l.stage;
    const int rc = qcom_glink_poll(&l.glink);
    if (rc == QcomGlinkCorrupt || !l.channel_up) {
        l.last_rc = rc;
        l.stage = Stage::kLinkCorrupt;
    }
    return l.stage;
}

int send(Link &l, const uint8_t *data, uint32_t length) noexcept {
    if (l.stage != Stage::kReady || !l.channel_up) return QcomGlinkNotOpen;
    return qcom_glink_send(&l.glink, l.gpr, data, length);
}

Stage apm_timeout(Link &l) noexcept {
    if (l.stage != Stage::kWaitApm) return l.stage;
    if (gpr_spf_timeout(&l.spf) == SpfDone) l.stage = Stage::kApmGaveUp;
    return l.stage;
}

const char *stage_name(Stage s) noexcept {
    switch (s) {
    case Stage::kIdle: return "idle";
    case Stage::kNoPartition: return "no SMEM partition shared with the ADSP";
    case Stage::kMutexBusy: return "SMEM mutex held by another processor";
    case Stage::kAllocFailed: return "GLINK items 478/479 not made";
    case Stage::kWaitRxFifo: return "waiting for the ADSP's FIFO (item 480)";
    case Stage::kWaitChannel: return "GLINK up, waiting for adsp_apps";
    case Stage::kWaitApm: return "adsp_apps open, asking the APM";
    case Stage::kReady: return "APM ready";
    case Stage::kApmRefused: return "APM refused the query";
    case Stage::kApmGaveUp: return "APM never ready";
    case Stage::kLinkCorrupt: return "GLINK FIFO corrupt or channel closed, link stopped";
    }
    return "?";
}

} // namespace malum::q8b_adsp_link
