/* Kernel side of the Q8B's HDMI audio (q8b_audio_kext.hpp): memory, the thread that runs q8b_audio_out, and the
 * hardware interface of hdmi_audio_internal.hpp that the shared engine calls. The engine sees a link that is ready
 * while the DSP plays: it joins and leaves without waiting, and runs on its software clock in between.
 *
 * Nothing here is ever freed. The DSP may read the PCM buffer for as long as Player.ring_mapped is true, which
 * after a lost answer is for good. */
#include "q8b_audio_kext.hpp"

#include "hdmi_audio_internal.hpp"
#include "q8b_adsp_probe.hpp"
#include "q8b_audio_out.hpp"
#include "vma2_kpi.hpp"

extern malum::task_t kpi_kernel_task;

namespace malum::q8b_audio {

namespace {

static_assert(kRingFrames == hdmi_audio::kRingFrames && kOffsetFrames == hdmi_audio::kSampleOffsetFrames);
static_assert(kRingFrames >= 4 * kOffsetFrames);

constexpr uint32_t kStepMs = 2, kIdleMs = 100;

Output g_out;  // with callbacks, so static and not on the data heap (build_malum_kext.py: RW2)
bool g_prepared = false;   // written before the engine or the thread exists
uint64_t g_joined_at = 0;  // Mach time; engine work loop only

uint64_t to_ns(uint64_t mach) noexcept {
    uint64_t ns = 0;
    kpi_absolutetime_to_nanoseconds(mach, &ns);
    return ns;
}

/* The DSP reads memory, not the CPU's caches: it is no coherent master (no dma-coherent in sc8280xp.dtsi). */
void clean(void *, const void *at, uint32_t bytes) noexcept { cpu_cache_clean_inv(const_cast<void *>(at), bytes); }

/* >>> HOOK, layer 7: the DisplayPort controller's audio packets (enable, audio InfoFrame, clock values) belong
 * here: on when the DSP's graph has started, off before it is stopped. Called on the audio thread, which may sleep a
 * few milliseconds. Until it is written the TV has nothing to play, and the log says so. <<< */
void dp_controller_audio(void *, bool on) noexcept {
    if (on) klog("[Q8B-AUDIO] the DisplayPort controller's audio packets are not implemented: the TV stays silent\n");
}

/* Physically contiguous, page-aligned and below 4 GiB, where the DSP's stream index begins. */
bool allocate() noexcept {
    IOBufferMemoryDescriptor *md = kpi_IOBufferMemoryDescriptor_inTaskWithPhysicalMask(
        kpi_kernel_task, kIODirectionInOut | 0x10u /* kIOMemoryPhysicallyContiguous */, kPcmAlloc, 0xfffff000ull);
    if (!md) return false;
    auto *general = reinterpret_cast<IOMemoryDescriptor *>(md);
    if (kpi_IOGeneralMemoryDescriptor_prepare(general, kIODirectionInOut) == kIOReturnSuccess) {
        IOByteCount bytes = 0;
        const uint64_t phys = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(general, 0, &bytes, 0);
        void *va = kpi_IOBufferMemoryDescriptor_getBytesNoCopy(md);
        if (va && phys && !(phys & 0xfffu) && bytes >= kPcmAlloc && phys + kPcmAlloc <= 1ull << 32) {
            g_out.pcm = static_cast<int16_t *>(va);
            g_out.pcm_phys = phys;
            void *ring = kpi_IOMallocData(hdmi_audio::ring_bytes_for(2));
            if (ring) {
                mem_zero(ring, hdmi_audio::ring_bytes_for(2));
                g_out.ring = static_cast<volatile uint64_t *>(ring);
                return true;
            }
        } else {
            klog("[Q8B-AUDIO] buffer at 0x%llx, %llu bytes in one piece: not usable\n",
                 static_cast<unsigned long long>(phys), static_cast<unsigned long long>(bytes));
        }
        kpi_IOGeneralMemoryDescriptor_complete(general, kIODirectionInOut);
    }
    kpi_OSObject_release(reinterpret_cast<const OSObject *>(md));  // the DSP has not heard of it
    return false;
}

void report(State s) noexcept {
    const play::Player &p = g_out.player;
    klog("[Q8B-AUDIO] %s (run %u, periods %u, faults %u: %s; DSP step %s, failed %s status 0x%x%s)\n", state_name(s),
         g_out.clock.run, p.played, g_out.faults, g_out.fault ? g_out.fault : "none", play::step_name(p.step),
         play::step_name(p.failed_step), p.status, p.ring_mapped ? ", buffer mapped" : "");
}

/* Runs the link and the graph until they are done for good. The DSP's doorbell is not wired to an interrupt: the
 * thread polls, in real time, because the queue is 40 ms and a busy userspace can hold up others for longer. */
void run(void *) noexcept {
    const int rt = make_current_thread_realtime(kStepMs * 1000u, 500u);
    if (rt != 0) klog("[Q8B-AUDIO] no real-time priority (%d): expect holes under load\n", rt);
    State last = State::kIdle;
    bool was_ready = false;
    for (;;) {
        const State s = step(g_out, to_ns(kpi_mach_absolute_time()));
        if (s != last) report(last = s);
        if (ready(g_out) != was_ready) {
            was_ready = !was_ready;
            if (was_ready) klog("[Q8B-AUDIO] the DSP takes and returns periods: ready for macOS\n");
        }
        if (finished(s)) break;
        kpi_IOSleep(s == State::kWaiting ? kIdleMs : kStepMs);
    }
    kpi_IOExitThread();
}

} // namespace

bool start_if_requested() noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_q8b_audio", &on, sizeof(on)) || on != 1 || g_prepared) return false;
    g_out.link = q8b_adsp_probe::ready_link();
    if (!g_out.link) {
        klog("[Q8B-AUDIO] off: the audio DSP link is not ready (needs malum_adsp_probe=1 malum_adsp_link=1)\n");
        return false;
    }
    if (!allocate()) {
        klog("[Q8B-AUDIO] off: no memory the DSP can use\n");
        return false;
    }
    g_out.env = {nullptr, clean, dp_controller_audio};
    g_prepared = true;
    klog("[Q8B-AUDIO] buffer at 0x%llx, read by the DSP as apps_smmu stream 0xc01: G9 must have said bypass\n",
         static_cast<unsigned long long>(g_out.pcm_phys));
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
