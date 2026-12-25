/* Kernel side of the Q8B's HDMI audio (q8b_audio_kext.hpp): memory, the thread that runs q8b_audio_out, and the
 * hardware interface of hdmi_audio_internal.hpp that the shared engine calls. The engine sees a link that is ready
 * while the DSP plays: it joins and leaves without waiting, and runs on its software clock in between.
 *
 * Nothing here is ever freed. The DSP may read the PCM buffer for as long as Player.ring_mapped is true, which
 * after a lost answer is for good. */
#include "q8b_audio_kext.hpp"

#include "hdmi_audio_internal.hpp"
#include "q8b_adsp_probe.hpp"
#include "q8b_audio_check.hpp"
#include "q8b_audio_out.hpp"
#include "q8b_devtree.hpp"
#include "q8b_dp_audio.hpp"
#include "vma2_kpi.hpp"

namespace malum::q8b_audio {

namespace {

static_assert(kRingFrames == hdmi_audio::kRingFrames && kOffsetFrames == hdmi_audio::kSampleOffsetFrames);
static_assert(kRingFrames >= 4 * kOffsetFrames);

constexpr uint32_t kStepMs = 2, kIdleMs = 100;
constexpr uint64_t kSecNs = 1000 * kMs;  // one second; the dp2 join line and the fill() stats publish at most this often
static_assert(kSecNs == 1000000000ULL, "the observability period is one second");

Output g_out;  // with callbacks, so static and not on the data heap (build_malum_kext.py: RW2)
bool g_prepared = false;   // written before the engine or the thread exists
uint64_t g_joined_at = 0;  // Mach time; engine work loop only

uint64_t to_ns(uint64_t mach) noexcept {
    uint64_t ns = 0;
    kpi_absolutetime_to_nanoseconds(mach, &ns);
    return ns;
}

/* The memory the DSP reads (/chosen/malum-audio). Mapped as device memory, where only aligned accesses of plain size
 * are safe: q8b_audio_out works on a copy in normal memory, and this hands the finished part over, word by word. */
MmioRegion g_buffer;

void hand_over(void *, const void *at, uint32_t bytes) noexcept {
    const uint32_t from = static_cast<uint32_t>(static_cast<const uint8_t *>(at) -
                                                reinterpret_cast<const uint8_t *>(g_out.pcm));
    const auto *src = static_cast<const volatile uint32_t *>(at);
    auto *dst = reinterpret_cast<volatile uint32_t *>(g_buffer.raw() + from);
    for (uint32_t i = 0; i < bytes / 4; ++i) dst[i] = src[i];
    __asm__ volatile("dsb sy" ::: "memory");
}

namespace check = malum::q8b_audio_check;

MmioRegion g_dp;     // DP controller 2's link registers; mapped only when display_on() said so
MmioRegion g_intf;   // INTF_6 of the DPU, which feeds that controller; likewise
MmioRegion g_gcc, g_dispcc;
uint32_t g_refresh_mhz = 0;  // measured; audio thread only

constexpr uint64_t kGccDisp = check::kGcc + 0x27000, kIntf6 = 0x0ae3b000;
constexpr uint32_t kCountEnable = 0x0a8, kFrameCount = 0x0ac, kIntfStatus = 0x26c;  // Linux dpu_hw_intf.c

/* DP controller 2 has power and clocks. Logs each register right after its read: if the board stops here, the
 * last line names the register before the one that did it. */
bool display_on() noexcept {
    if (!g_gcc.map(kGccDisp, 0x100) || !g_dispcc.map(check::kDispcc0, check::kDispccWindow)) {
        klog("[Q8B-AUDIO] mapping the clock controllers failed\n");
        return false;
    }
    const check::Bus bus{nullptr,
                         [](void *, uint64_t phys) {
                             return phys >= check::kDispcc0 ? g_dispcc.rd32(static_cast<uint32_t>(phys - check::kDispcc0))
                                                            : g_gcc.rd32(static_cast<uint32_t>(phys - kGccDisp));
                         },
                         [](void *, const check::Power &p, uint32_t v, bool on) {
                             klog("[Q8B-AUDIO] check: %s 0x%08x %s\n", p.name, v, on ? "on" : "OFF");
                             kpi_IOSleep(20);  // let the line out before the next read
                         }};
    if (const check::Power *off = check::first_off(bus)) {
        klog("[Q8B-AUDIO] check: display not usable, %s is off: the TV stays silent\n", off->name);
        return false;
    }
    return true;
}

uint32_t dp_rd(void *, uint32_t off) { return g_dp.rd32(off); }
void dp_wr(void *, uint32_t off, uint32_t v) { g_dp.wr32(off, v); }

void measure_refresh() noexcept {
    if (!g_intf.valid()) return;
    const uint64_t t0 = to_ns(kpi_mach_absolute_time());
    const uint32_t f0 = g_intf.rd32(kFrameCount);
    kpi_IOSleep(500);
    const uint32_t f1 = g_intf.rd32(kFrameCount);
    g_refresh_mhz = check::refresh_mhz(f0, f1, to_ns(kpi_mach_absolute_time()) - t0);
    klog("[Q8B-AUDIO] picture: %u.%u Hz measured (frames %u -> %u, counter enable 0x%x, status 0x%x)\n",
         g_refresh_mhz / 1000, g_refresh_mhz % 1000 / 100, f0, f1, g_intf.rd32(kCountEnable), g_intf.rd32(kIntfStatus));
}

/* the link state plus the audio registers q8b_dp_audio.cpp programs: SDP_CFG/SDP_CFG2 (which packets are sent,
 * and whether their headers come from registers), ACR_CTRL (the audio clock rate) and the five packet headers (two
 * words each). Every offset is inside the mapped link region (kDp2LinkSize is 0x600). */
void log_dp() noexcept {
    klog("[Q8B-AUDIO] dp2 ctrl %08x cfg %08x ready %08x mvid %08x nvid %08x total %08x levels %08x audio %08x "
         "sdp %08x sdp2 %08x acr %08x ts %08x %08x st %08x %08x cm %08x %08x isrc %08x %08x info %08x %08x\n",
         g_dp.rd32(0x000), g_dp.rd32(0x008), g_dp.rd32(0x040), g_dp.rd32(0x010), g_dp.rd32(0x018), g_dp.rd32(0x01c),
         g_dp.rd32(0x044), g_dp.rd32(0x200), g_dp.rd32(0x228), g_dp.rd32(0x22c), g_dp.rd32(0x210), g_dp.rd32(0x230),
         g_dp.rd32(0x234), g_dp.rd32(0x240), g_dp.rd32(0x244), g_dp.rd32(0x278), g_dp.rd32(0x27c), g_dp.rd32(0x290),
         g_dp.rd32(0x294), g_dp.rd32(0x2a8), g_dp.rd32(0x2ac));
}

/* the dp2 line again on each audio-stream join, at most once a second (joins can come faster). hw_start_stream
 * calls this, reached from both the work loop and the stream-start path; the engine does not run the two at once, and
 * an aligned 64-bit timestamp never tears on arm64, so at worst one line is missed or repeated. The block is mapped
 * only when the display is on, so an unmapped read is skipped. The reads are plain 32-bit MMIO, safe against the
 * audio thread's enable()/disable() writes. */
uint64_t g_last_dp_log = 0;  // one join path at a time
void log_dp_join() noexcept {
    if (!g_dp.valid()) return;
    const uint64_t now = to_ns(kpi_mach_absolute_time());
    if (now - g_last_dp_log < kSecNs) return;
    g_last_dp_log = now;
    log_dp();
}

const char *text(q8b_dp_audio::Result r) noexcept {
    using R = q8b_dp_audio::Result;
    switch (r) {
    case R::kOk: return "on";
    case R::kBadArgument: return "refused: unknown link rate, set malum_q8b_dp_rate";
    case R::kLinkDown: return "refused: main link not up";
    case R::kBadLanes: return "refused: three lanes";
    case R::kNotHeld: return "the enable bit does not hold";
    }
    return "?";
}

/* The DisplayPort controller's audio packets: on before the DSP's graph starts, off before it is stopped. Called on
 * the audio thread. A refusal leaves the TV silent and the rest running. */
void dp_controller_audio(void *, bool on) noexcept {
    if (!g_dp.valid()) {
        if (on) klog("[Q8B-AUDIO] the display is not usable: the TV stays silent\n");
        return;
    }
    const q8b_dp_audio::Bus bus{nullptr, dp_rd, dp_wr};
    if (!on) {
        (void)q8b_dp_audio::disable(bus);
        return;
    }
    int forced = 0;
    const uint32_t seen = q8b_dp_audio::rate_at(bus, g_refresh_mhz ? g_refresh_mhz : 60000);
    if (!kpi_PE_parse_boot_argn("malum_q8b_dp_rate", &forced, sizeof(forced))) forced = 0;
    const uint32_t rate = forced ? static_cast<uint32_t>(forced) : seen;
    const auto r = q8b_dp_audio::enable(bus, 2, rate);
    klog("[Q8B-AUDIO] DP audio packets %s (rate %u, from the video mode %u%s)\n", text(r), rate, seen,
         g_refresh_mhz ? "" : " assuming 60 Hz");
    log_dp();
}

/* The loader's buffer: below 4 GiB, where the DSP's stream index begins. XNU's own memory lies above that. */
uint64_t buffer_phys() noexcept {
    uint64_t reg[2] = {};
    if (!q8b_devtree::read_property("/chosen/malum-audio", "reg", reg, sizeof(reg))) return 0;
    return reg[0] && !(reg[0] & (kHostPageSize - 1u)) && reg[1] >= kPcmAlloc && reg[0] + reg[1] <= 1ull << 32 ? reg[0] : 0;
}

bool allocate(uint64_t phys) noexcept {
    void *copy = kpi_IOMallocData(kPcmAlloc), *ring = kpi_IOMallocData(hdmi_audio::ring_bytes_for(2));
    if (!copy || !ring || !g_buffer.map(phys, kPcmAlloc)) return false;
    /* The firmware may have left lines of this memory in the caches; one written back later would be a click. */
    cpu_cache_clean_inv(const_cast<uint8_t *>(g_buffer.raw()), kPcmAlloc);
    mem_zero(ring, hdmi_audio::ring_bytes_for(2));
    g_out.pcm = static_cast<int16_t *>(copy);
    g_out.pcm_phys = phys;
    g_out.ring = static_cast<volatile uint64_t *>(ring);
    return true;
}

void report(State s) noexcept {
    const play::Player &p = g_out.player;
    klog("[Q8B-AUDIO] %s (run %u, periods %u, faults %u: %s; DSP step %s, failed %s status 0x%x%s)\n", state_name(s),
         g_out.clock.run, p.played, g_out.faults, g_out.fault ? g_out.fault : "none", play::step_name(p.step),
         play::step_name(p.failed_step), p.status, p.ring_mapped ? ", buffer mapped" : "");
}

/* the fill() statistics, published on the engine's own entry so that one
 * `ioreg -r -c MalumHdmiAudioEngine -l` shows them beside the engine's MalumAudio counters. The entry is found by
 * class and the reference is held for the run; the run thread is the only user and gives it back when the run ends. */
IOService *g_engine_entry = nullptr;

IOService *engine_entry() noexcept {
    if (g_engine_entry) return g_engine_entry;
    OSDictionary *match = kpi_IOService_serviceMatching("MalumHdmiAudioEngine", nullptr);
    if (match) {
        g_engine_entry = kpi_IOService_copyMatchingService(match);
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(match));
    }
    return g_engine_entry;
}

void publish_fill_stats() noexcept {
    IOService *svc = engine_entry();
    if (!svc) return;
    (void)kpi_IORegistryEntry_setPropU64(svc, "MalumAudioFillPeak", static_cast<uint64_t>(g_out.fill_peak), 64u);
    (void)kpi_IORegistryEntry_setPropU64(svc, "MalumAudioFillNonzeroFrames", g_out.fill_nonzero, 64u);
}

/* Runs the link and the graph until they are done for good. The DSP's doorbell is not wired to an interrupt: the
 * thread polls, in real time, because the queue is 40 ms and a busy userspace can hold up others for longer. */
void run(void *) noexcept {
    const int rt = make_current_thread_realtime(kStepMs * 1000u, 500u);
    if (rt != 0) klog("[Q8B-AUDIO] no real-time priority (%d): expect holes under load\n", rt);
    measure_refresh();
    State last = State::kIdle;
    bool was_ready = false;
    uint64_t last_stats = 0;
    for (;;) {
        const uint64_t now = to_ns(kpi_mach_absolute_time());
        const State s = step(g_out, now);
        if (s != last) report(last = s);
        if (ready(g_out) != was_ready) {
            was_ready = !was_ready;
            if (was_ready) klog("[Q8B-AUDIO] the DSP takes and returns periods: ready for macOS\n");
        }
        if (now - last_stats >= kSecNs) {  // the fill() statistics, at most once a second
            last_stats = now;
            publish_fill_stats();
        }
        if (finished(s)) break;
        kpi_IOSleep(s == State::kWaiting ? kIdleMs : kStepMs);
    }
    if (g_engine_entry) {  // hand the engine's entry back
        kpi_OSObject_release(reinterpret_cast<const OSObject *>(g_engine_entry));
        g_engine_entry = nullptr;
    }
    kpi_IOExitThread();
}

} // namespace

bool start_if_requested(bool firmware_picture) noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_q8b_audio", &on, sizeof(on)) || (on != 1 && on != 2) || g_prepared) return false;
    /* What 2 does, too: only reads. */
    if (!firmware_picture) klog("[Q8B-AUDIO] check: no firmware picture, the display is left alone\n");
    const bool display = firmware_picture && display_on() &&
                         g_dp.map(q8b_dp_audio::kDp2LinkPhys, q8b_dp_audio::kDp2LinkSize) && g_intf.map(kIntf6, 0x280);
    if (display) log_dp();
    MmioRegion smmu;
    if (!smmu.map(q8b_usb_host::kAppsSmmu, q8b_usb_host::kAppsSmmuGr0Size)) {
        klog("[Q8B-AUDIO] off: mapping apps_smmu failed\n");
        return false;
    }
    auto *gr0 = reinterpret_cast<volatile uint32_t *>(smmu.raw());
    const uint64_t phys = buffer_phys();
    klog("[Q8B-AUDIO] check: G9 stream 0x%x %s; sCR0 0x%08x, %u groups; buffer 0x%llx\n", uint32_t{check::kAudioSid},
         check::route_text(check::route(gr0, check::kAudioSid)), smmu.rd32(0), smmu.rd32(0x20) & 0xffu,
         static_cast<unsigned long long>(phys));
    if (on == 2) {
        measure_refresh();
        klog("[Q8B-AUDIO] check done: display %s, buffer %s, DSP link %s; nothing written\n", display ? "on" : "NOT usable",
             phys ? "present" : "MISSING", q8b_adsp_probe::ready_link() ? "ready" : "not ready");
        return false;
    }
    if (!phys) {
        klog("[Q8B-AUDIO] off: no sample buffer (make_bundle.py --hdmi-audio, and a loader that knows it)\n");
        return false;
    }
    g_out.link = q8b_adsp_probe::ready_link();
    if (!g_out.link) {
        klog("[Q8B-AUDIO] off: the audio DSP link is not ready (needs malum_adsp_probe=1 malum_adsp_link=1)\n");
        return false;
    }
    int32_t group = -1;
    const check::Dma dma = check::open_stream(gr0, check::kAudioSid, &group);
    klog("[Q8B-AUDIO] G9 stream 0x%x now: %s (group %d)\n", uint32_t{check::kAudioSid},
         check::route_text(check::route(gr0, check::kAudioSid)), group);
    if (dma != check::Dma::Bypass && dma != check::Dma::Switched) {
        klog("[Q8B-AUDIO] off: the DSP cannot reach the samples: %s\n", q8b_usb_host::dma_text(dma));
        return false;
    }
    if (!allocate(phys)) {
        klog("[Q8B-AUDIO] off: no memory, or the buffer could not be mapped\n");
        return false;
    }
    g_out.env = {nullptr, hand_over, dp_controller_audio};
    g_prepared = true;
    if (!hdmi_audio::engine_register_device("qcom,sc8280xp")) {
        klog("[Q8B-AUDIO] off: no audio device\n");
        return false;
    }
    if (!kpi_IOCreateThread(run, nullptr)) {
        klog("[Q8B-AUDIO] no thread: the device exists but stays silent\n");
        return false;
    }
    return true;
}

void quiesce() noexcept {
    if (!g_prepared || state_of(g_out) == State::kIdle) return;
    request_stop(g_out);
    for (uint32_t i = 0; i < 100 && !finished(state_of(g_out)); ++i) kpi_IODelay(1000);
    klog("[Q8B-AUDIO] before halt/restart: %s\n", state_name(state_of(g_out)));
}

} // namespace malum::q8b_audio

/* ---- the hardware interface of the engine (hdmi_audio_internal.hpp) ---- */

namespace malum::hdmi_audio {

using namespace malum::q8b_audio;

uint32_t hw_max_channels() noexcept { return 2; }
void hw_set_format(const calc::pcm_format &) noexcept {}  // hw_sink_caps() offers only one
uint32_t hw_ring_bytes() noexcept { return ring_bytes_for(2); }
bool hw_format_fits(uint32_t channels, uint32_t rate_hz) noexcept { return channels == 2 && rate_hz == kRate; }
uint32_t hw_unproven() noexcept { return 0; }

/* Joins the DSP's running graph; without one it fails at once and the engine tries again when hw_sink_key() moves. */
int32_t hw_start_stream(uint32_t rate_hz, resume_frame_fn resume, void *ctx) noexcept {
    if (rate_hz != kRate) return kIOReturnUnsupported;
    const uint64_t now = kpi_mach_absolute_time();
    if (!join(g_out, resume ? resume(ctx) : 0, to_ns(now))) return kOfflineReturn;
    g_joined_at = now;
    log_dp_join();  // the DP state again on each join, at most once a second
    return kIOReturnSuccess;
}

int32_t hw_stop_stream() noexcept {
    leave(g_out);
    return kIOReturnSuccess;
}

bool hw_unusable() noexcept { return !g_prepared || finished(state_of(g_out)); }
bool hw_link_ready() noexcept { return ready(g_out); }
bool hw_stream_link_ok() noexcept { return joined(g_out); }
uint64_t hw_sink_key() noexcept { return uint64_t{run_of(g_out)} << 1 | (ready(g_out) ? 1u : 0u); }
uint32_t hw_take_mai_errors() noexcept { return 0; }

hw_stream_info hw_get_stream_info() noexcept {
    hw_stream_info info{};
    info.port = play::kDpTx;
    info.kick_time = g_joined_at;
    return info;
}

bool hw_read_wire_state(hw_wire_state &out) noexcept {
    out = {};
    return false;
}

/* There is no DMA channel to read. The engine uses the address and the rest only to see whether anything moves,
 * so they count from a ring at 0. */
bool hw_dma_frame_index(uint32_t &frame, uint64_t &source_addr, uint32_t &len_rem) noexcept {
    if (!position(g_out, to_ns(kpi_mach_absolute_time()), frame)) return false;
    source_addr = uint64_t{frame} * 8u;
    len_rem = hw_ring_bytes() - frame * 8u;
    return true;
}
uint64_t hw_ring_phys() noexcept { return 0; }

/* The engine's runaway probe looks for a DMA without pacing. This position is made from time and may step forward
 * when a period comes back; a floor of the whole ring keeps the probe from taking that for a fault. */
uint32_t hw_probe_floor_bytes() noexcept { return hw_ring_bytes(); }

void hw_dump_transport(const char *reason, uint32_t last_frame) noexcept {
    klog("[Q8B-AUDIO] stream left the DSP at frame %u (%s): %s, run %u\n", last_frame, reason,
         state_name(state_of(g_out)), run_of(g_out));
}

volatile uint64_t *hw_ring_base() noexcept { return g_out.ring; }
const char *hw_sink_name() noexcept { return "HDMI"; }

/* Not read from the TV: 16 bit stereo at 48 kHz is what every HDMI sink with audio takes. */
const calc::lpcm_caps &hw_sink_caps() noexcept {
    static constexpr calc::lpcm_caps kCaps = {{{2, 1u << 2, 1}}, 0, 1, {}, 0};
    static_assert(calc::find_rate(kRate)->cta_bit == 2);
    return kCaps;
}

void hw_ring_write_silence(uint32_t first, uint32_t count, uint8_t) noexcept {
    if (!g_out.ring || first >= kRingFrames) return;
    if (count > kRingFrames - first) count = kRingFrames - first;
    for (uint32_t i = 0; i < count; ++i) g_out.ring[first + i] = 0;  // the samples are all that is read of a word
}

} // namespace malum::hdmi_audio
