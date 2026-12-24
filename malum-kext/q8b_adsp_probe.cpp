/* DSP liveness probe (q8b_adsp_probe.hpp). Maps SMEM (reserved memory the loader keeps out of the managed range,
 * gate G5), logs the DSPs' SMP2P items and crash reasons and polls the SMP2P "ready" bit of the ADSP and CDSP for up
 * to 10 s, logging every change. With malum_adsp_probe=1 alone nothing in SMEM or any register is written.
 * malum_adsp_smp2p=1, implied by malum_adsp_link=1, gives a waiting ADSP the apps side of SMP2P first (item 429,
 * TCSR mutex 3, IPCC). With malum_adsp_link=1 and the ADSP alive the probe then opens the audio link
 * (q8b_adsp_link.hpp): SMEM items 478/479 and the same mutex and doorbell. */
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

bool map_link_registers() noexcept {
    if (g_mutex.valid() && g_ipcc.valid()) return true;
    if (g_mutex.map(link::kMutexPhys, 0x1000) && g_ipcc.map(link::kIpccPhys, 0x1000)) return true;
    klog("[Q8B-ADSP] link: mapping the TCSR mutex or IPCC failed\n");
    return false;
}

link::Hw link_hw() noexcept { return {g_smem.raw(), kSize, nullptr, link_rd, link_wr, link_delay}; }

/* Both registers are named before the first access: an unclocked block would hang the bus. */
void open_smp2p() noexcept {
    if (!map_link_registers()) return;
    klog("[Q8B-ADSP] smp2p: writing item 429 under TCSR mutex 3 (0x%llx), then ringing IPCC 0x%llx\n",
         static_cast<unsigned long long>(link::kMutexPhys),
         static_cast<unsigned long long>(link::kIpccPhys + link::kIpccSendId));
    const link::Smp2p r = link::smp2p_open(g_link, link_hw());
    klog("[Q8B-ADSP] smp2p: %s\n", link::smp2p_name(r));
}

void describe(const Mem &m, const DspSpec &d) noexcept {
    Smp2pView v;
    if (read_smp2p(m, d, v)) {
        klog("[Q8B-ADSP] %s smp2p item: version %u features 0x%x, pids %u to %u, %u of %u entries, flags 0x%x\n",
             d.name, v.version, v.features, v.local_pid, v.remote_pid, v.valid, v.total, v.flags);
        for (uint32_t i = 0; i < v.valid; ++i)
            klog("[Q8B-ADSP] %s smp2p entry \"%s\" 0x%08x\n", d.name, v.entry[i].name, v.entry[i].value);
    }
    char why[96];
    if (read_crash_reason(m, d, why, sizeof(why)))
        klog("[Q8B-ADSP] %s crash reason: %s\n", d.name, why);
    else
        klog("[Q8B-ADSP] %s: no crash reason in SMEM\n", d.name);
}

/* Polls the link every 50 ms for up to 10 s (the ADSP's doorbells are not wired to an interrupt yet); asks the APM
 * again after 1 s without an answer. Logs every stage change. */
void run_link() noexcept {
    if (!map_link_registers()) return;
    if (!g_link.intents) g_link.intents = static_cast<uint8_t *>(kpi_IOMallocData(link::kIntentBytesTotal));
    if (!g_link.intents) {
        klog("[Q8B-ADSP] link: no memory for the receive buffers\n");
        return;
    }
    link::Stage s = link::start(g_link, link_hw()), last = link::Stage::kIdle;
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
    int link_on = 0, smp2p_on = 0;
    (void)kpi_PE_parse_boot_argn("malum_adsp_link", &link_on, sizeof(link_on));
    (void)kpi_PE_parse_boot_argn("malum_adsp_smp2p", &smp2p_on, sizeof(smp2p_on));
    for (const DspSpec &d : dsps) describe(m, d);
    const State first = probe(m, kAdsp).state;
    if ((smp2p_on == 1 || link_on == 1) && (first == State::kNoEntry || first == State::kNotReady)) open_smp2p();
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
    for (const DspSpec &d : dsps) describe(m, d);  // as they are after the wait
    if (link_on != 1) return;
    if (last[0].state != State::kReady) {
        klog("[Q8B-ADSP] link skipped: the ADSP is not up\n");
        return;
    }
    run_link();
}

} // namespace malum::q8b_adsp_probe
