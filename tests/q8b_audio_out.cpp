/* Host scenarios for malum-kext/q8b_audio_out: a scripted ADSP that plays periods in simulated time, and the audio
 * engine's side as malum-kext/hdmi_audio_engine.cpp does it (writes kOffsetFrames ahead, polls every 10 ms).
 * Usage: q8b_audio_out <scenario>; prints "<scenario> PASS" or FAIL lines. */
#include <deque>
#include <vector>

#include "hdmi_audio_calc.hpp"
#include "q8b_adsp_script.hpp"
#include "q8b_audio_out.hpp"

namespace audio = malum::q8b_audio;
namespace calc = malum::hdmi_audio::calc;
namespace play = malum::q8b_dp_play;
using audio::kMs;
using audio::Output;
using audio::State;

namespace {

constexpr uint64_t kPhys = 0x90000000, kPeriodNs = 10 * kMs;

/* ---- the DSP: answers commands, and plays one period after the other ---- */
struct Period {
    GprPacket q;
    uint32_t w[4];
    int16_t left;  // the first sample
};
struct Sim {
    Regs regs;
    Adsp adsp;
    uint64_t now = 5000 * kMs;
    uint64_t period_ns = kPeriodNs;
    uint64_t due = 0;                 // when the period being played ends
    std::deque<Period> queue;
    std::vector<std::vector<uint8_t>> out;
    std::vector<uint32_t> ops;        // commands, without the writes
    std::vector<int16_t> heard;       // interleaved, as the memory was when the period was handed over
    uint32_t silent = 0, refuse = 0;  // opcode never answered / refused
    uint32_t bad_write = 0;           // a status for the next returned period
    uint32_t in_dsp = 0, max_in_dsp = 0;
    bool frozen = false, deaf = false;  // plays nothing / runs nothing at all
    bool swap = false;                  // return the next two periods the wrong way round
    int64_t sync_lo = 1 << 30, sync_hi = -(1 << 30);  // position() against the frame that begins to play
    uint32_t synced = 0;
};
Sim g;
Output g_out;
alignas(4096) int16_t g_pcm[audio::kPcmAlloc / 2];
int16_t g_ram[audio::kPcmAlloc / 2];  // what the DSP sees: only what was cleaned
uint64_t g_ring[audio::kRingFrames];
std::vector<int> g_dp;

void answer(const GprPacket &q, uint32_t opcode, std::vector<uint32_t> words) {
    GprPacket r{};
    r.dst_domain = q.src_domain;
    r.src_domain = q.dst_domain;
    r.src_port = q.dst_port;
    r.dst_port = q.src_port;
    r.token = q.token;
    r.opcode = opcode;
    std::vector<uint8_t> out(GPR_MAX_PACKET);
    out.resize(gpr_encode(out.data(), GPR_MAX_PACKET, &r, words.data(), static_cast<uint32_t>(words.size() * 4)));
    g.out.push_back(out);
}

void dsp_packet(const uint8_t *data, uint32_t length) {
    GprPacket q;
    CHECK(gpr_decode(data, length, &q) == GprOk);
    if (q.opcode == AR_OP_WRITE) {
        Period p{q, {}, 0};
        std::memcpy(p.w, q.payload, 16);
        const uint64_t at = p.w[0] - kPhys;
        CHECK(at + p.w[3] <= audio::kPcmAlloc && p.w[3] == audio::kPeriodBytes);
        if (at + p.w[3] > audio::kPcmAlloc) return;
        const int16_t *s = g_ram + at / 2;
        g.heard.insert(g.heard.end(), s, s + p.w[3] / 2);
        p.left = s[0];
        if (g.queue.empty()) g.due = g.now + g.period_ns;
        g.queue.push_back(p);
        if (++g.in_dsp > g.max_in_dsp) g.max_in_dsp = g.in_dsp;
        return;
    }
    g.ops.push_back(q.opcode);
    /* The sink does not start (status 1 on the board) unless the DisplayPort controller already takes audio. */
    if (q.opcode == AR_OP_GRAPH_START && (g_dp.empty() || !g_dp.back()))
        return answer(q, GPR_OP_BASIC_RESULT, {q.opcode, 1});
    if (q.opcode == g.silent) return;
    if (q.opcode == g.refuse) return answer(q, GPR_OP_BASIC_RESULT, {q.opcode, 9});
    if (q.opcode == AR_OP_GRAPH_STOP) g.queue.clear(), g.in_dsp = 0;
    if (q.opcode == AR_OP_MEM_MAP) return answer(q, AR_OP_MEM_MAP_DONE, {0x77});
    answer(q, GPR_OP_BASIC_RESULT, {q.opcode, 0});
}

/* A period of the counter signal begins to play: where does the driver say it is? */
void note_sync(const Period &p) {
    uint32_t k = 0;
    if (!p.left || !audio::position(g_out, g.now, k)) return;
    /* the counter repeats after 16384 frames, the ring after 12288: compare what both tell, the low 12 bits */
    const auto d = static_cast<int32_t>((k - static_cast<uint32_t>(p.left - 1) / 2) & 4095u);
    const int32_t off = d >= 2048 ? d - 4096 : d;
    if (off < g.sync_lo) g.sync_lo = off;
    if (off > g.sync_hi) g.sync_hi = off;
    ++g.synced;
}

void dsp_run() {
    if (g.deaf) return;
    while (!g.frozen && !g.queue.empty() && g.now >= g.due) {
        const auto next = g.queue.begin() + (g.swap && g.queue.size() > 1 ? 1 : 0);
        const Period p = *next;
        g.queue.erase(next);
        g.swap = false;
        --g.in_dsp;
        if (!g.queue.empty()) note_sync(g.queue.front());
        g.due += g.period_ns;
        answer(p.q, AR_OP_WRITE_DONE, {p.w[0], p.w[1], p.w[2], g.bad_write});
        g.bad_write = 0;
    }
    for (int i = 0; i < 4; ++i) {
        adsp_step(g.adsp);
        if (!g.out.empty() && qcom_glink_send(&g.adsp.g, g.adsp.ch, g.out[0].data(),
                                              static_cast<uint32_t>(g.out[0].size())) == QcomGlinkOk)
            g.out.erase(g.out.begin());
    }
}

void clean(void *, const void *at, uint32_t bytes) {
    const auto off = static_cast<size_t>(static_cast<const int16_t *>(at) - g_pcm);
    CHECK(off * 2 + bytes <= audio::kPcmAlloc);
    std::memcpy(g_ram + off, at, bytes);
}
void dp_audio(void *, bool on) {
    g_dp.push_back(on ? 1 : 0);
    /* on while the graph is prepared; off before it is stopped, or when nothing can be asked any more */
    const play::Step s = g_out.player.step;
    if (on)
        CHECK(s == play::Step::kPrepareDevice || s == play::Step::kPrepareStream);
    else
        CHECK(s < play::Step::kStop || play::finished(s));
}

/* ---- time: 0.5 ms steps; the driver's thread every 2 ms, now and then late ---- */
uint32_t g_rng = 12345;
uint32_t rnd(uint32_t n) { return (g_rng = g_rng * 1103515245u + 12345u) / 65536u % n; }
uint64_t g_next_step;
bool g_late_steps;
uint32_t g_buf = 0;             // the CoreAudio buffer size a clip call hands the engine (0 = no chunking)
uint64_t g_max_lead = 0;        // largest (written - played) lead the engine reached, in frames
uint32_t g_late_clips = 0;      // clip calls calc::clip_is_late would call late
void (*g_engine)() = nullptr;

void run_ms(uint32_t ms) {
    for (uint32_t i = 0; i < ms * 2; ++i) {
        g.now += kMs / 2;
        dsp_run();
        if (g.now >= g_next_step) {
            const audio::Clock was = g_out.clock;
            audio::step(g_out, g.now);
            if (was.running && g_out.clock.running)
                CHECK(audio::frames_at(g_out.clock, g.now) >= audio::frames_at(was, g.now));
            g_next_step = g.now + 2 * kMs + (g_late_steps && rnd(8) == 0 ? rnd(7) * kMs : 0);
        }
        if (g_engine) g_engine();
    }
}

void begin() {
    smem_build();
    start(g_link, hw_and_buffers(g.regs));
    static const uint32_t ready[] = {1};
    g.adsp.statuses = ready;
    g.adsp.count = 1;
    g.adsp.packet = dsp_packet;
    adsp_boot(g.adsp, g.regs);
    CHECK(pump(g_link, &g.adsp, 200) == Stage::kReady);
    std::memset(g_pcm, 0x55, sizeof(g_pcm));  // whatever the memory held must not be heard
    std::memset(g_ram, 0x55, sizeof(g_ram));
    g_out.link = &g_link;
    g_out.env = {nullptr, clean, dp_audio};
    g_out.pcm = g_pcm;
    g_out.pcm_phys = kPhys;
    g_out.ring = g_ring;
}

/* ---- the engine: a counter as the signal, so every frame can be told ---- */
struct Engine {
    uint64_t pos = 0, written = 0;  // unwrapped frames of the stream
    uint32_t last = 0;              // L
    uint64_t next_poll = 0, next_write = 0, t_last = 0;
    uint64_t wraps = 0;
    std::vector<int64_t> wrap_error;  // of the loop time stamps against the DSP's true clock
    uint64_t t0 = 0;
    uint32_t rejects = 0, stuck_ms = 0;
    bool writes = true;
} e;

int16_t sample(uint64_t frame, uint32_t ch) {
    const int16_t v = static_cast<int16_t>((frame * 2 + 1) & 0x7fff);
    return ch ? static_cast<int16_t>(-v) : v;
}
/* Writes frames up to `end`, in clips of g_buf frames the way CoreAudio hands them over (g_buf 0 = one clip).
 * Every frame is written exactly once; the clip size only groups the writes. */
void write_to(uint64_t end) {
    while (e.written < end) {
        uint64_t stop = end;
        if (g_buf && stop > e.written + g_buf) stop = e.written + g_buf;
        for (; e.written < stop; ++e.written) {
            const auto f = static_cast<uint32_t>(e.written % audio::kRingFrames);
            g_ring[f] = calc::subframe_word(sample(e.written, 0) * 256, f, 0, 2) |
                        uint64_t{calc::subframe_word(sample(e.written, 1) * 256, f, 1, 2)} << 32;
        }
    }
}
void engine_tick() {
    if (g.now < e.next_poll) return;
    e.next_poll = g.now + 5 * kMs;
    uint32_t k = 0;
    if (!audio::position(g_out, g.now, k)) return;
    const uint32_t d = calc::forward_distance(e.last, k, audio::kRingFrames);
    const auto cls = calc::classify_normal_tick(e.last, k, audio::kRingFrames);
    if (cls == calc::normal_tick_class::reject) ++e.rejects;
    if (cls == calc::normal_tick_class::reject || cls == calc::normal_tick_class::no_progress) return;
    e.pos += d;
    e.last = k;
    /* What macOS keeps written: up to kOffsetFrames ahead of the play position, in clips of g_buf frames.
     * The lead the engine reaches is what calc::clip_is_late judges on the board. */
    if (e.writes) {
        write_to(e.pos + audio::kOffsetFrames);
        const uint64_t lead = e.written - e.pos;
        if (lead > g_max_lead) g_max_lead = lead;
        if (calc::clip_is_late(k, static_cast<uint32_t>(e.written % audio::kRingFrames), audio::kRingFrames))
            ++g_late_clips;
    }
}

void join_at(uint32_t frame) {
    e = Engine{};
    CHECK(audio::join(g_out, frame, g.now));
    e.pos = e.written = frame;
    e.last = frame;
    e.next_poll = g.now;
    g_engine = engine_tick;
}

/* The first frame of the counter in what the DSP got, and that everything after it is whole and in order. */
uint64_t check_heard(uint64_t &first) {
    size_t i = 0;
    while (i < g.heard.size() && g.heard[i] == 0) ++i;
    CHECK(i < g.heard.size());
    if (i >= g.heard.size()) return 0;
    i &= ~size_t{1};
    first = static_cast<uint64_t>(g.heard[i] - 1) / 2;
    uint64_t n = 0, bad = 0;
    for (; i + 1 < g.heard.size(); i += 2, ++n)
        if (g.heard[i] != sample(first + n, 0) || g.heard[i + 1] != sample(first + n, 1)) ++bad;
    CHECK(bad == 0);
    return n;
}

void idles_in_silence() {
    begin();
    CHECK(!audio::ready(g_out));
    for (int i = 0; i < 100 && audio::state_of(g_out) != State::kPlaying; ++i) run_ms(1);
    CHECK(audio::state_of(g_out) == State::kPlaying);
    CHECK(!audio::ready(g_out) && !audio::join(g_out, 0, g.now));  // up, but too few periods have come back
    run_ms(500);
    CHECK(audio::state_of(g_out) == State::kPlaying && audio::ready(g_out));
    CHECK(g_out.player.played >= 40 && g.max_in_dsp == audio::kPeriods);
    for (const int16_t v : g.heard) CHECK(v == 0);
    CHECK(g_dp == std::vector<int>{1});
    uint32_t k = 0;
    CHECK(!audio::position(g_out, g.now, k));  // nobody joined
}

/* Every frame macOS wrote is handed to the DSP once, in order, over many laps of both rings. */
void plays_every_frame() {
    begin();
    g_late_steps = true;
    run_ms(200);
    g.heard.clear();
    join_at(0);
    run_ms(3000);
    CHECK(audio::joined(g_out) && e.rejects == 0);
    uint64_t first = 0;
    const uint64_t n = check_heard(first);
    CHECK(n > 48000 * 28 / 10);
    CHECK(first <= audio::kQueueFrames + audio::kPeriodFrames);  // the queue was full of silence at the start
    std::printf("position ahead of the sound by %lld..%lld frames\n", static_cast<long long>(g.sync_lo),
                static_cast<long long>(g.sync_hi));
    CHECK(g.synced > 200 && g.sync_lo >= -240 && g.sync_hi <= 240);
}

/* macOS hands the engine the samples in the buffer sizes CoreAudio uses (512, 2048, 4096 frames), and the
 * engine writes them into the ring in clips of that size while keeping kOffsetFrames ahead of the play position.
 * Even so every written frame reaches the DSP exactly once and in order: the queue stays full over the following
 * ticks, and fill() empties the ring on the way out. The lead the engine reaches is what calc::clip_is_late judges
 * on the board; with the 2400-frame offset it never comes near the half-ring "late" mark. */
void writes_in_buffers() {
    begin();
    run_ms(200);
    g.heard.clear();
    g_max_lead = 0;
    g_late_clips = 0;
    join_at(0);
    for (const uint32_t buf : {512u, 2048u, 4096u}) {
        g_buf = buf;
        run_ms(1200);
    }
    g_buf = 0;
    CHECK(audio::joined(g_out) && e.rejects == 0);
    uint64_t first = 0;
    const uint64_t n = check_heard(first);
    CHECK(n > 48000 * 3 / 10);
    CHECK(g_late_clips == 0);                    // no clip call is "late" at offset 2400
    CHECK(g_max_lead < audio::kRingFrames / 2);  // the model writes no buffer ahead of the offset, macOS does
    std::printf("buffers 512/2048/4096: %llu frames heard exactly once, max lead %llu of ring %u frames\n",
                static_cast<unsigned long long>(n), static_cast<unsigned long long>(g_max_lead),
                audio::kRingFrames);
}

/* fill() measures what it hands the DSP, so the board can tell silence from sound. Before a stream joins the
 * graph plays silence and both counters stay at zero; once the counter signal plays, the peak lifts off zero and the
 * non-zero frames keep counting while sound is on. */
void fill_stats() {
    begin();
    for (int i = 0; i < 100 && audio::state_of(g_out) != State::kPlaying; ++i) run_ms(1);
    CHECK(audio::state_of(g_out) == State::kPlaying);
    run_ms(200);
    CHECK(g_out.fill_peak == 0);      // silence: no peak
    CHECK(g_out.fill_nonzero == 0);   // silence: no non-zero frames
    join_at(0);
    run_ms(500);
    CHECK(g_out.fill_peak > 0);       // sound: the peak lifts off zero
    CHECK(g_out.fill_nonzero > 0);    // sound: non-zero frames are counted
    const uint64_t nz = g_out.fill_nonzero;
    run_ms(300);
    CHECK(g_out.fill_nonzero > nz);   // and the count keeps going while sound plays
    std::printf("fill stats: peak %d, %llu non-zero frames of %llu filled\n", g_out.fill_peak,
                static_cast<unsigned long long>(g_out.fill_nonzero),
                static_cast<unsigned long long>(g_out.filled * audio::kPeriodFrames));
}

/* A stream that ran on the software clock joins where it is, at any frame. */
void joins_a_running_timeline() {
    begin();
    run_ms(203);
    for (const uint32_t frame : {7777u, 12287u, 1u}) {
        g.heard.clear();
        join_at(frame);
        uint32_t k = 0;
        CHECK(audio::position(g_out, g.now, k) && k == frame);
        run_ms(400);
        CHECK(audio::position(g_out, g.now, k));
        const uint32_t d = calc::forward_distance(frame, k, audio::kRingFrames);
        CHECK(d > 19200 % audio::kRingFrames - 600 && d < 19200 % audio::kRingFrames + 600);
        uint64_t first = 0;
        check_heard(first);
        CHECK(first >= frame && first <= frame + audio::kQueueFrames + audio::kPeriodFrames);
        audio::leave(g_out);
        g_engine = nullptr;
        CHECK(!audio::joined(g_out) && !audio::position(g_out, g.now, k));
        std::memset(g_ring, 0, sizeof(g_ring));
        run_ms(100);
    }
}

/* After leave() what is in the ring stays there: the DSP gets silence. */
void leave_is_silent() {
    begin();
    run_ms(200);
    join_at(0);
    run_ms(300);
    audio::leave(g_out);
    g_engine = nullptr;
    run_ms(20);
    g.heard.clear();
    write_to(e.written + 4000);
    run_ms(200);
    CHECK(!g.heard.empty());
    for (const int16_t v : g.heard) CHECK(v == 0);
    CHECK(audio::state_of(g_out) == State::kPlaying);
}

/* macOS stops writing: each frame is heard once, then silence, not the ring over and over. */
void underrun_is_silent() {
    begin();
    run_ms(200);
    join_at(0);
    run_ms(500);
    e.writes = false;
    run_ms(100);
    g.heard.clear();
    run_ms(800);
    CHECK(g.heard.size() > 48000);
    for (const int16_t v : g.heard) CHECK(v == 0);
    CHECK(audio::joined(g_out));
}

/* The position never goes back, never passes what the DSP can have played, and is close to the truth. */
void position_follows_the_dsp() {
    begin();
    g_late_steps = true;
    g.period_ns = kPeriodNs + 1000;  // its clock is 100 ppm slow
    run_ms(200);
    uint64_t last = 0, t0 = 0, frames0 = 0;
    int64_t lo = 1 << 30, hi = -(1 << 30);
    for (uint32_t i = 0; i < 10000; ++i) {
        run_ms(1);
        const uint64_t at = audio::frames_at(g_out.clock, g.now + rnd(kMs));
        const uint64_t done = g_out.filled + audio::kPeriods;  // periods handed over
        CHECK(at >= last && at <= done * audio::kPeriodFrames);
        last = at;
        if (i == 0) t0 = g.now, frames0 = at;
        if (i >= 1000) {
            const double truth = static_cast<double>(g.now - t0) * 480.0 / static_cast<double>(g.period_ns);
            const auto err = static_cast<int64_t>(static_cast<double>(at - frames0) - truth);
            if (err < lo) lo = err;
            if (err > hi) hi = err;
        }
    }
    std::printf("position error %lld..%lld frames\n", static_cast<long long>(lo), static_cast<long long>(hi));
    CHECK(hi - lo <= 144);  // 3 ms: loop time stamps are made from it
}

/* A hole in the DSP's playback: the position waits instead of going back (checked in run_ms). */
void hiccup_does_not_go_back() {
    begin();
    run_ms(203);
    for (int i = 0; i < 20; ++i) {
        g.frozen = true;
        run_ms(20 + rnd(20));
        g.frozen = false;
        g.due = g.now + rnd(10) * kMs;
        run_ms(60);
    }
    CHECK(audio::ready(g_out) && g_out.faults == 0);
}

/* The bounds by themselves, away from the simulation. */
void clock_bounds() {
    audio::Clock c;
    c.ref_ns = 1000 * kMs;
    c.handed = 4 * 480;
    CHECK(audio::frames_at(c, 1000 * kMs) == 0 && audio::frames_at(c, 1005 * kMs) == 240);
    CHECK(audio::frames_at(c, 999 * kMs) == 0);         // a reader with an older time
    CHECK(audio::frames_at(c, 1015 * kMs) == 720);
    CHECK(audio::frames_at(c, 9000 * kMs) == 720);      // the DSP stands: at most the unseen half period
    audio::returned(c, 1, 1009 * kMs);                  // earlier than the line: it was right about the past
    CHECK(c.played == 480 && c.ref_ns == 1009 * kMs);
    audio::returned(c, 1, 1019 * kMs + 640000);         // seen 0.64 ms late: moves by 0.01 ms
    CHECK(c.played == 960 && c.ref_ns == 1019 * kMs + 10000);
    audio::returned(c, 1, 1100 * kMs);                  // a gap: the DSP ran dry, start over
    CHECK(c.played == 1440 && c.ref_ns == 1100 * kMs);
    c.handed = 1440;
    CHECK(audio::frames_at(c, 1200 * kMs) == 1440);     // nothing handed over, nothing played
    c.floor = 1500;
    CHECK(audio::frames_at(c, 1100 * kMs) == 1500);
}

/* The DSP stops returning periods: no position within 250 ms, the graph comes down, and up again after 1 s. */
void stall_restarts_the_graph() {
    begin();
    run_ms(200);
    join_at(0);
    run_ms(200);
    const uint32_t run = audio::run_of(g_out);
    g.ops.clear();
    g.frozen = true;
    run_ms(260);
    uint32_t k = 0;
    CHECK(!audio::joined(g_out) && !audio::position(g_out, g.now, k) && !audio::ready(g_out));
    CHECK((g.ops == std::vector<uint32_t>{AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}));
    CHECK(audio::state_of(g_out) == State::kWaiting && g_out.faults == 1);
    CHECK((g_dp == std::vector<int>{1, 0}));
    g.frozen = false;
    run_ms(500);
    CHECK(audio::state_of(g_out) == State::kWaiting);
    run_ms(800);
    CHECK(audio::ready(g_out) && audio::run_of(g_out) != run);
    CHECK(!audio::joined(g_out));  // the old stream has to join again
    CHECK((g_dp == std::vector<int>{1, 0, 1}));
    join_at(100);
    g.heard.clear();
    run_ms(300);
    uint64_t first = 0;
    check_heard(first);
}

/* A refused period and a refused command end the run too; after four attempts nothing is tried any more. */
void gives_up_after_retries() {
    begin();
    run_ms(200);
    g.bad_write = 5;
    run_ms(30);
    CHECK(!audio::ready(g_out) && g_out.faults == 1);
    g.refuse = AR_OP_GRAPH_START;
    run_ms(40000);
    CHECK(audio::state_of(g_out) == State::kDead && g_out.faults == 4);
    CHECK(!g_out.player.ring_mapped);
    g.ops.clear();
    run_ms(100000);
    CHECK(g.ops.empty());
}

/* Playing for a minute makes the next fault the first one again: back after 1 s, not after 5. */
void long_play_forgets_faults() {
    begin();
    run_ms(200);
    g.bad_write = 5;
    run_ms(1500);
    CHECK(audio::ready(g_out) && g_out.attempts == 1);
    run_ms(61000);
    g.bad_write = 5;
    run_ms(1500);
    CHECK(audio::ready(g_out) && g_out.faults == 2 && g_out.attempts == 1);
}

void disorder_is_a_fault() {
    begin();
    run_ms(200);
    g.swap = true;
    run_ms(30);
    CHECK(!audio::ready(g_out) && g_out.faults == 1);
    run_ms(1500);
    CHECK(audio::ready(g_out));
}

/* The DSP no longer reads its FIFO: not even the stop command gets out. */
void stuck_link_is_final() {
    begin();
    run_ms(200);
    g.deaf = true;
    uint8_t junk[64];
    GprPacket q{};
    q.dst_domain = GPR_DOMAIN_ADSP;
    q.src_domain = GPR_DOMAIN_APPS;
    q.src_port = q.dst_port = 0x1234;
    const uint32_t n = gpr_encode(junk, sizeof(junk), &q, nullptr, 0);
    int rc = QcomGlinkOk;
    for (int i = 0; i < 10000 && rc == QcomGlinkOk; ++i) rc = send(g_link, junk, n);
    CHECK(n && rc == QcomGlinkAgain);
    run_ms(1500);
    CHECK(audio::state_of(g_out) == State::kStopping);
    run_ms(1500);
    CHECK(audio::state_of(g_out) == State::kDead && g_out.player.ring_mapped);
}

/* Before the buffer was ever mapped, too: this link does not come back. */
void dead_link_at_start_is_final() {
    begin();
    g.deaf = true;
    run_ms(10);
    CHECK(audio::state_of(g_out) == State::kStarting);
    g_link.channel_up = 0;
    run_ms(5);
    CHECK(audio::state_of(g_out) == State::kDead && !g_out.player.ring_mapped);
}

/* The DSP dies while it plays: every command runs into its time limit, the buffer stays its own for good. */
void dead_dsp_keeps_the_buffer() {
    begin();
    run_ms(200);
    join_at(0);
    run_ms(100);
    g.deaf = true;
    run_ms(300);
    CHECK(!audio::joined(g_out));
    run_ms(10000);
    CHECK(audio::state_of(g_out) == State::kDead && g_out.player.ring_mapped);
    g.deaf = false;
    run_ms(5000);
    CHECK(audio::state_of(g_out) == State::kDead && !audio::ready(g_out));
}

void dead_link_keeps_the_buffer() {
    begin();
    run_ms(200);
    join_at(0);
    g_link.channel_up = 0;
    run_ms(5);
    CHECK(audio::state_of(g_out) == State::kDead && g_out.player.ring_mapped && !audio::joined(g_out));
    CHECK((g_dp == std::vector<int>{1, 0}));
}

/* A map command without an answer: the DSP may have the buffer, so there is no second attempt with it. */
void lost_map_answer_is_final() {
    begin();
    g.silent = AR_OP_MEM_MAP;
    run_ms(1900);
    CHECK(audio::state_of(g_out) == State::kStarting);
    run_ms(400);
    CHECK(audio::state_of(g_out) == State::kDead && g_out.player.ring_mapped);
    CHECK(g_dp.empty());
}

void stops_for_good() {
    begin();
    run_ms(200);
    join_at(0);
    run_ms(50);
    g.ops.clear();
    audio::request_stop(g_out);
    run_ms(3);
    CHECK(audio::state_of(g_out) == State::kStopping);
    for (int i = 0; i < 60 && audio::state_of(g_out) == State::kStopping; ++i) run_ms(1);
    CHECK(audio::state_of(g_out) == State::kStopped && audio::finished(State::kStopped));
    CHECK((g.ops == std::vector<uint32_t>{AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}));
    CHECK(!g_out.player.ring_mapped && !audio::joined(g_out) && g_out.faults == 0);
    run_ms(5000);
    CHECK(audio::state_of(g_out) == State::kStopped);
    CHECK((g_dp == std::vector<int>{1, 0}));
}

void stops_while_starting() {
    begin();
    g.silent = AR_OP_MEM_MAP;
    run_ms(30);
    audio::request_stop(g_out);
    run_ms(3000);
    CHECK(audio::state_of(g_out) == State::kDead && g_out.player.ring_mapped);  // see lost_map_answer_is_final
}

} // namespace

int main(int argc, char **argv) {
#define S(f) {#f, f}
    static const struct {
        const char *name;
        void (*run)();
    } kAll[] = {S(idles_in_silence), S(plays_every_frame), S(writes_in_buffers), S(fill_stats), S(joins_a_running_timeline), S(leave_is_silent),
                S(underrun_is_silent), S(position_follows_the_dsp), S(clock_bounds), S(hiccup_does_not_go_back), S(stall_restarts_the_graph),
                S(gives_up_after_retries), S(long_play_forgets_faults), S(disorder_is_a_fault),
                S(stuck_link_is_final), S(dead_link_at_start_is_final), S(dead_dsp_keeps_the_buffer), S(dead_link_keeps_the_buffer),
                S(lost_map_answer_is_final), S(stops_for_good), S(stops_while_starting)};
    for (const auto &s : kAll) {
        if (argc != 2 || std::strcmp(argv[1], s.name)) continue;
        s.run();
        if (!g_fail) std::printf("%s PASS\n", s.name);
        return g_fail ? 1 : 0;
    }
    return 2;
}
