/* The Q8B side of the HDMI audio device (q8b_audio_out.hpp). */
#include "q8b_audio_out.hpp"

#include "hdmi_audio_calc.hpp"

namespace malum::q8b_audio {

namespace link = malum::q8b_adsp_link;
namespace calc = malum::hdmi_audio::calc;
using play::Step;

namespace {

constexpr uint64_t kPeriodNs = uint64_t{kPeriodFrames} * 1000000000u / kRate;

/* Written by step()'s thread only; position() and ready() read whole copies of it. */
void publish(Output &o) noexcept {
    const uint32_t n = o.latch + 1;
    Clock &to = o.shared[n & 1];
    /* A reader that copies this slot now started two publishes ago; it sees latch moved and reads again. */
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&to.played, o.clock.played, __ATOMIC_RELAXED);
    __atomic_store_n(&to.handed, o.clock.handed, __ATOMIC_RELAXED);
    __atomic_store_n(&to.floor, o.clock.floor, __ATOMIC_RELAXED);
    __atomic_store_n(&to.ref_ns, o.clock.ref_ns, __ATOMIC_RELAXED);
    __atomic_store_n(&to.run, o.clock.run, __ATOMIC_RELAXED);
    __atomic_store_n(&to.running, o.clock.running, __ATOMIC_RELAXED);
    __atomic_store_n(&o.latch, n, __ATOMIC_RELEASE);
}

Clock shared(const Output &o) noexcept {
    for (;;) {
        const uint32_t n = __atomic_load_n(&o.latch, __ATOMIC_ACQUIRE);
        const Clock &from = o.shared[n & 1];
        Clock c;
        c.played = __atomic_load_n(&from.played, __ATOMIC_RELAXED);
        c.handed = __atomic_load_n(&from.handed, __ATOMIC_RELAXED);
        c.floor = __atomic_load_n(&from.floor, __ATOMIC_RELAXED);
        c.ref_ns = __atomic_load_n(&from.ref_ns, __ATOMIC_RELAXED);
        c.run = __atomic_load_n(&from.run, __ATOMIC_RELAXED);
        c.running = __atomic_load_n(&from.running, __ATOMIC_RELAXED);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        /* Only a publish during the copy repeats it, and those are milliseconds apart. */
        if (__atomic_load_n(&o.latch, __ATOMIC_RELAXED) == n) return c;
    }
}

uint64_t stream_word(uint32_t run, uint32_t base) noexcept {
    return kStreamOn | uint64_t{run & 0x7fffffffu} << 32 | base;
}
bool stream_is_on(uint64_t s, const Clock &c) noexcept {
    return c.running && (s & kStreamOn) && ((s >> 32) & 0x7fffffffu) == (c.run & 0x7fffffffu);
}

void set_state(Output &o, State s) noexcept { __atomic_store(&o.state, &s, __ATOMIC_RELEASE); }

void set_dp_audio(Output &o, bool on) noexcept {
    if (o.dp_on == on) return;
    o.dp_on = on;
    if (o.env.dp_audio) o.env.dp_audio(o.env.ctx, on);
}

/* The DSP gave a period back: the frames after everything that is queued go into it. The ring is emptied on the
 * way, so what macOS did not write in time is silence and not the last lap again. */
void fill(void *ctx, uint32_t period) noexcept {
    Output &o = *static_cast<Output *>(ctx);
    if (period != o.filled % kPeriods) o.out_of_order = true;
    const uint64_t first = (kPeriods + o.filled) * kPeriodFrames;
    const uint64_t s = __atomic_load_n(&o.stream, __ATOMIC_ACQUIRE);
    int16_t *to = o.pcm + size_t{period} * kPeriodFrames * 2;
    const bool on = stream_is_on(s, o.clock);
    uint32_t at = on ? static_cast<uint32_t>((static_cast<uint32_t>(s) + first) % kRingFrames) : 0;
    for (uint32_t i = 0; i < kPeriodFrames; ++i) {
        uint64_t w = 0;
        if (on) {
            w = o.ring[at];
            o.ring[at] = 0;
            if (++at == kRingFrames) at = 0;
        }
        const int16_t l = static_cast<int16_t>(calc::slot_of(static_cast<uint32_t>(w)) >> 8);
        const int16_t r = static_cast<int16_t>(calc::slot_of(static_cast<uint32_t>(w >> 32)) >> 8);
        to[2 * i] = l;
        to[2 * i + 1] = r;
        /* what fill() hands the DSP, so the board can tell silence from sound. The peak is the largest absolute
         * sample; a frame counts when either channel is non-zero. Silence (stream off, or the ring not yet written)
         * is zero and lifts neither. */
        const int32_t al = l < 0 ? -static_cast<int32_t>(l) : static_cast<int32_t>(l);
        const int32_t ar = r < 0 ? -static_cast<int32_t>(r) : static_cast<int32_t>(r);
        if (al > o.fill_peak) o.fill_peak = al;
        if (ar > o.fill_peak) o.fill_peak = ar;
        if (l != 0 || r != 0) ++o.fill_nonzero;
    }
    o.env.clean(o.env.ctx, to, kPeriodBytes);
    ++o.filled;
}

void not_running(Output &o) noexcept {
    if (!o.clock.running) return;
    o.clock.running = false;
    publish(o);
}

void begin(Output &o, uint64_t now) noexcept {
    for (uint32_t i = 0; i < kPcmAlloc / 2; ++i) o.pcm[i] = 0;
    o.env.clean(o.env.ctx, o.pcm, kPcmAlloc);
    o.filled = 0;
    o.seen = 0;
    o.fill_peak = 0;
    o.fill_nonzero = 0;
    o.out_of_order = false;
    const uint32_t run = o.clock.run + 1;
    o.clock = Clock{};
    o.clock.run = run;
    publish(o);
    o.last_step = Step::kIdle;
    o.progress_ns = now;
    const play::Config cfg{o.pcm_phys, kPeriodBytes, kPeriods, {kRate, 16, 2}, &o, fill};
    if (play::start(o.player, *o.link, cfg)) return set_state(o, State::kStarting);
    o.fault = "the player refused to start";
    set_state(o, State::kDead);
}

/* Ends the run in an orderly way; a reason makes it a fault. */
void take_down(Output &o, const char *why, uint64_t now) noexcept {
    if (why) {
        o.fault = why;
        ++o.faults;
    }
    not_running(o);
    set_dp_audio(o, false);
    play::stop(o.player);
    o.progress_ns = now;
    set_state(o, State::kStopping);
}

void die(Output &o, const char *why) noexcept {
    o.fault = why;
    not_running(o);
    set_dp_audio(o, false);
    set_state(o, State::kDead);
}

/* The player is done, by itself or after take_down(). */
void run_ended(Output &o, uint64_t now) noexcept {
    if (o.link->stage != link::Stage::kReady) return die(o, "the link to the DSP is gone");
    if (o.player.ring_mapped) return die(o, "the DSP may still hold the buffer");
    if (o.state != State::kStopping) {  // a step of the bring-up failed
        o.fault = play::step_name(o.player.failed_step);
        ++o.faults;
    }
    not_running(o);
    set_dp_audio(o, false);
    if (__atomic_load_n(&o.stop_wanted, __ATOMIC_ACQUIRE)) return set_state(o, State::kStopped);
    if (o.clock.played >= kStableNs / kPeriodNs * kPeriodFrames) o.attempts = 0;
    const uint32_t delay = calc::retry_delay_ms(o.attempts++);
    if (!delay) return set_state(o, State::kDead);
    o.due_ns = now + delay * kMs;
    set_state(o, State::kWaiting);
}

/* While commands go back and forth: the time limit for each. */
void watch_commands(Output &o, uint64_t now) noexcept {
    const play::Player &p = o.player;
    if (p.step != o.last_step || p.waiting != o.last_waiting) {
        o.last_step = p.step;
        o.last_waiting = p.waiting;
        o.progress_ns = now;
        return;
    }
    if (now - o.progress_ns < kAnswerNs) return;
    if (!p.waiting) return die(o, "the DSP takes no more commands");
    play::timeout(o.player);
    if (play::finished(p.step)) run_ended(o, now);
}

void watch_periods(Output &o, uint64_t now) noexcept {
    const play::Player &p = o.player;
    Clock &c = o.clock;
    if (o.state == State::kStarting) {
        c.ref_ns = o.progress_ns = now;
        set_state(o, State::kPlaying);
    }
    const uint64_t before = frames_at(c, now);
    if (const uint32_t back = p.played - o.seen; back) {
        o.seen = p.played;
        o.progress_ns = now;
        returned(c, back, now);
    }
    if (p.write_errors) return take_down(o, "the DSP refused a period", now);
    if (o.out_of_order) return take_down(o, "periods came back out of order", now);
    if (now - o.progress_ns >= kStallNs) return take_down(o, "the DSP returns no periods", now);
    uint32_t held = 0;
    for (const uint32_t token : p.period_token) held += token != 0;
    c.handed = c.played + uint64_t{held} * kPeriodFrames;
    c.floor = before;
    c.running = p.played >= kPeriods;
    publish(o);
}

} // namespace

uint64_t frames_at(const Clock &c, uint64_t now_ns) noexcept {
    uint64_t end = c.played + kPeriodFrames + kPeriodFrames / 2;
    if (end > c.handed) end = c.handed;
    uint64_t at = c.played + (now_ns > c.ref_ns ? calc::expected_frames(now_ns - c.ref_ns, kRate) : 0);
    if (at > end) at = end;
    return at > c.floor ? at : c.floor;
}

void returned(Clock &c, uint32_t periods, uint64_t now_ns) noexcept {
    c.played += uint64_t{periods} * kPeriodFrames;
    const uint64_t expected = c.ref_ns + periods * kPeriodNs;
    c.ref_ns = now_ns <= expected || now_ns - expected > kPeriodNs ? now_ns : expected + (now_ns - expected) / 64;
}

State step(Output &o, uint64_t now) noexcept {
    const bool stop = __atomic_load_n(&o.stop_wanted, __ATOMIC_ACQUIRE);
    if (finished(o.state)) return o.state;
    if (o.state == State::kIdle || o.state == State::kWaiting) {
        if (stop)
            set_state(o, State::kStopped);
        else if (o.state == State::kIdle || now >= o.due_ns)
            begin(o, now);
        return o.state;
    }
    if (stop && o.state != State::kStopping) take_down(o, nullptr, now);
    /* As in Linux (hdmi_codec_prepare before q6apm_lpass_dai_trigger): the DSP refuses to start the sink, status 1,
     * while the DisplayPort controller takes no audio. The poll that brings the answer already sends the next command. */
    if (o.state == State::kStarting && (o.player.step == Step::kPrepareDevice || o.player.step == Step::kPrepareStream))
        set_dp_audio(o, true);
    const Step s = play::poll(o.player);
    if (play::finished(s))
        run_ended(o, now);
    else if (s == Step::kPlaying)
        watch_periods(o, now);
    else
        watch_commands(o, now);
    return o.state;
}

void request_stop(Output &o) noexcept { __atomic_store_n(&o.stop_wanted, true, __ATOMIC_RELEASE); }

State state_of(const Output &o) noexcept {
    State s;
    __atomic_load(&o.state, &s, __ATOMIC_ACQUIRE);
    return s;
}
bool finished(State s) noexcept { return s == State::kStopped || s == State::kDead; }
bool ready(const Output &o) noexcept { return shared(o).running; }
uint32_t run_of(const Output &o) noexcept { return shared(o).run; }

bool join(Output &o, uint32_t frame, uint64_t now_ns) noexcept {
    const Clock c = shared(o);
    if (!c.running) return false;
    const auto at = static_cast<uint32_t>(frames_at(c, now_ns) % kRingFrames);
    __atomic_store_n(&o.stream, stream_word(c.run, (frame % kRingFrames + kRingFrames - at) % kRingFrames),
                     __ATOMIC_RELEASE);
    return true;
}

void leave(Output &o) noexcept { __atomic_store_n(&o.stream, uint64_t{0}, __ATOMIC_RELEASE); }

bool joined(const Output &o) noexcept {
    return stream_is_on(__atomic_load_n(&o.stream, __ATOMIC_ACQUIRE), shared(o));
}

bool position(const Output &o, uint64_t now_ns, uint32_t &frame) noexcept {
    const uint64_t s = __atomic_load_n(&o.stream, __ATOMIC_ACQUIRE);
    const Clock c = shared(o);
    if (!stream_is_on(s, c)) return false;
    frame = static_cast<uint32_t>((static_cast<uint32_t>(s) + frames_at(c, now_ns)) % kRingFrames);
    return true;
}

const char *state_name(State s) noexcept {
    switch (s) {
    case State::kIdle: return "idle";
    case State::kStarting: return "starting the DSP graph";
    case State::kPlaying: return "playing";
    case State::kStopping: return "stopping the DSP graph";
    case State::kWaiting: return "waiting to try again";
    case State::kStopped: return "stopped";
    case State::kDead: return "given up";
    }
    return "?";
}

} // namespace malum::q8b_audio
