/* DSP liveness probe (q8b_adsp_probe.hpp). Maps SMEM (reserved memory the loader keeps out of the managed range,
 * gate G5) and polls the SMP2P "ready" bit of the ADSP and CDSP for up to 10 s, logging every change. Read-only:
 * nothing in SMEM or any register is written. With malum_adsp_link=1 as well and the ADSP alive, it then opens the
 * audio link (q8b_adsp_link.hpp): that writes SMEM items 478/479, TCSR mutex 3 and the IPCC doorbell. */
#include "q8b_adsp_probe.hpp"
#include "q8b_adsp_link.hpp"
#include "q8b_smem.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_adsp_probe {

namespace {

using namespace malum::q8b_smem;

MmioRegion g_smem;

uint32_t rd(void *, uint32_t off) { return g_smem.rd32(off); }

constexpr uint32_t kPollMs = 500, kPolls = 20;

MmioRegion g_mutex, g_ipcc;
namespace link = malum::q8b_adsp_link;
link::Link g_link;  // ~5.5 KiB with function pointers: static; its receive buffers come from the data heap

uint32_t link_rd(void *, link::Reg r) {
    return r == link::Reg::kMutex ? g_mutex.rd32(0) : g_ipcc.rd32(link::kIpccSendId);
}
void link_wr(void *, link::Reg r, uint32_t v) {
    if (r == link::Reg::kMutex)
        g_mutex.wr32(0, v);
    else
        g_ipcc.wr32(link::kIpccSendId, v);
}
void link_delay(void *, uint32_t us) { kpi_IODelay(us); }

/* Polls the link every 50 ms for up to 10 s (the ADSP's doorbells are not wired to an interrupt yet); asks the APM
 * again after 1 s without an answer. Logs every stage change. */
void run_link() noexcept {
    if (!g_mutex.map(link::kMutexPhys, 0x1000) || !g_ipcc.map(link::kIpccPhys, 0x1000)) {
        klog("[Q8B-ADSP] link: mapping the TCSR mutex or IPCC failed\n");
        return;
    }
    if (!g_link.intents) g_link.intents = static_cast<uint8_t *>(kpi_IOMallocData(link::kIntentBytesTotal));
    if (!g_link.intents) {
        klog("[Q8B-ADSP] link: no memory for the receive buffers\n");
        return;
    }
    const link::Hw hw{g_smem.raw(), kSize, nullptr, link_rd, link_wr, link_delay};
    link::Stage s = link::start(g_link, hw), last = link::Stage::kIdle;
    constexpr uint32_t kTickMs = 50, kTicks = 200, kAnswerTicks = 20;
    uint32_t waiting = 0;
    for (uint32_t i = 0;; ++i) {
        if (s != last) {
            klog("[Q8B-ADSP] link at %u ms: %s (rc %d, doorbells %u)\n", i * kTickMs, link::stage_name(s),
                 g_link.last_rc, g_link.doorbells);
            last = s;
            waiting = 0;
        }
        if (link::finished(s) || i == kTicks) break;
        kpi_IOSleep(kTickMs);
        s = link::poll(g_link);
        if (s == link::Stage::kWaitApm && ++waiting == kAnswerTicks) {
            waiting = 0;
            s = link::apm_timeout(g_link);
        }
    }
    klog("[Q8B-ADSP] link done: %s; GLINK rx %u tx %u, APM queries %u answers %u errors %u status %u, unknown opens: %s\n",
         link::stage_name(s), g_link.glink.rx_messages, g_link.glink.tx_messages, g_link.spf.queries,
         g_link.spf.answers, g_link.spf.errors, g_link.spf.last_status,
         g_link.glink.unknown_names[0] ? g_link.glink.unknown_names : "none");
}

void report(const DspSpec &d, const Dsp &s, uint32_t ms) {
    klog("[Q8B-ADSP] %s at %u ms: %s (slave-kernel 0x%08x%s%s)\n", d.name, ms, state_name(s.state), s.value,
         (s.value & kBitReady) ? " ready" : "", (s.value & kBitHandover) ? " handover" : "");
}

} // namespace

link::Link *ready_link() noexcept { return g_link.stage == link::Stage::kReady ? &g_link : nullptr; }

void run_if_requested() noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_adsp_probe", &on, sizeof(on)) || on != 1) return;
    if (!g_smem.map(kPhys, kSize)) {
        klog("[Q8B-ADSP] mapping SMEM failed: probe skipped\n");
        return;
    }
    const Mem m{nullptr, kSize, rd};
    Part p{};
    if (find_partition(m, kAdsp.host, p))
        klog("[Q8B-ADSP] SMEM partition for adsp at +0x%x size 0x%x%s\n", p.base, p.size, p.global ? " (global)" : "");
    const DspSpec dsps[] = {kAdsp, kCdsp};
    Dsp last[2] = {{State::kNoTable, 0xffffffffu, false}, {State::kNoTable, 0xffffffffu, false}};
    for (uint32_t i = 0; i <= kPolls; ++i) {
        bool all_done = true;
        for (uint32_t k = 0; k < 2; ++k) {
            const Dsp s = probe(m, dsps[k]);
            if (s.state != last[k].state || s.value != last[k].value) report(dsps[k], s, i * kPollMs);
            last[k] = s;
            all_done &= s.state == State::kReady || s.state == State::kFatal;
        }
        if (all_done) break;
        if (i < kPolls) kpi_IOSleep(kPollMs);
    }
    klog("[Q8B-ADSP] probe done: adsp %s, cdsp %s\n", last[0].state == State::kReady ? "alive" : "NOT up",
         last[1].state == State::kReady ? "alive" : "not up");
    int link_on = 0;
    if (!kpi_PE_parse_boot_argn("malum_adsp_link", &link_on, sizeof(link_on)) || link_on != 1) return;
    if (last[0].state != State::kReady) {
        klog("[Q8B-ADSP] link skipped: the ADSP is not up\n");
        return;
    }
    run_link();
}

} // namespace malum::q8b_adsp_probe
