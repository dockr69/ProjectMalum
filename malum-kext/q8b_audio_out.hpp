#pragma once
/* The Q8B side of the HDMI audio device, without kernel calls (host-tested in tests/q8b_audio_out.cpp): keeps the
 * DSP's playback graph (q8b_dp_play) running, feeds it from the ring the macOS audio engine writes, and tells the
 * engine the play position. q8b_audio_kext.cpp puts it behind the interface of hdmi_audio_internal.hpp.
 *
 * Two rings. The engine (hdmi_audio_engine.cpp, shared with the Pi 5) writes IEC 60958 subframes into a ring of
 * kRingFrames. The DSP reads 16-bit PCM and owns a buffer from the moment it is handed over until it comes back, so
 * each returned period is filled with a copy of the frames kQueueFrames ahead of the play position. macOS has to
 * have written them by then: that is what kOffsetFrames is for.
 *
 * The graph plays silence from bring-up on, whether an engine runs or not; an engine stream joins and leaves it
 * without a word to the DSP. When the graph is gone, position() says so and the engine goes on by its own clock.
 *
 * Threads: step() and stop() belong to one thread. join(), leave(), position(), ready() and the others marked "any
 * thread" take no lock. */
#include <stdint.h>

#include "q8b_dp_play.hpp"

namespace malum::q8b_audio {

namespace play = malum::q8b_dp_play;

inline constexpr uint32_t kRate = 48000, kFrameBytes = 4;  // 16 bit stereo, nothing else
/* Linux steps the period in 480 frames for this DSP ("10ms latency to accommodate DSP restrictions"). */
inline constexpr uint32_t kPeriodFrames = 480, kPeriods = 4, kQueueFrames = kPeriods * kPeriodFrames;
inline constexpr uint32_t kPeriodBytes = kPeriodFrames * kFrameBytes, kPcmBytes = kPeriods * kPeriodBytes;
inline constexpr uint32_t kPcmAlloc = (kPcmBytes + 4095u) & ~4095u;  // the DSP maps whole 4 KiB pages
inline constexpr uint32_t kRingFrames = 12288;                       // of the engine
/* How far ahead of the play position macOS writes: the queue, and a period for late timers on both sides. */
inline constexpr uint32_t kOffsetFrames = kQueueFrames + kPeriodFrames;

inline constexpr uint64_t kMs = 1000000;  // times are nanoseconds
inline constexpr uint64_t kAnswerNs = 2000 * kMs;  // an APM command
inline constexpr uint64_t kStallNs = 200 * kMs;    // no period came back; the queue is 40 ms
inline constexpr uint64_t kStableNs = 60000 * kMs; // playing this long forgets earlier faults

/* The play position as a line through the last returned period. All frames count from the graph's start. */
struct Clock {
    uint64_t played = 0;   // in periods the DSP has returned
    uint64_t handed = 0;   // in periods the DSP has or had
    uint64_t floor = 0;    // reported before: never less
    uint64_t ref_ns = 0;   // when `played` was reached
    uint32_t run = 0;      // which start of the graph
    bool running = false;  // the DSP takes and returns periods
};
/* Never past the period being played by more than half a period (it may have ended unseen: periods come back by
 * polling), never past what the DSP was given, never backwards. */
uint64_t frames_at(const Clock &c, uint64_t now_ns) noexcept;
/* `periods` more came back, seen at now_ns. The sight is late by the poll, never early, so an early one moves the
 * line at once and a late one only by 1/64: enough for the drift between the two clocks. */
void returned(Clock &c, uint32_t periods, uint64_t now_ns) noexcept;

enum class State : uint8_t {
    kIdle,
    kStarting,
    kPlaying,
    kStopping,
    kWaiting,  // for the next attempt after a fault
    kStopped,  // by stop()
    kDead,     // the link is gone, or the DSP may still hold the buffer: no further start
};

struct Env {
    void *ctx;
    void (*clean)(void *ctx, const void *at, uint32_t bytes);  // written by the CPU: make it visible to the DSP
    void (*dp_audio)(void *ctx, bool on);                      // the DisplayPort controller's audio packets
};

struct Output {
    q8b_adsp_link::Link *link = nullptr;
    Env env{};
    int16_t *pcm = nullptr;            // kPcmAlloc bytes at pcm_phys
    uint64_t pcm_phys = 0;
    volatile uint64_t *ring = nullptr; // kRingFrames subframe pairs, left in the low half
    play::Player player{};
    State state = State::kIdle;        // any thread through state_of()
    bool stop_wanted = false;          // any thread through request_stop()
    bool dp_on = false, out_of_order = false;
    const char *fault = nullptr;       // the last one
    uint32_t faults = 0, attempts = 0; // attempts since it last played for kStableNs
    uint32_t seen = 0;                 // player.played at the last step
    uint64_t filled = 0;               // periods filled in this run
    int32_t fill_peak = 0;             // largest absolute sample fill() handed the DSP, this run
    uint64_t fill_nonzero = 0;         // frames fill() handed the DSP with a non-zero sample, this run
    play::Step last_step = play::Step::kIdle;
    bool last_waiting = false;
    uint64_t progress_ns = 0, due_ns = 0;
    Clock clock{};
    /* clock for the other threads: slot latch & 1 is whole, step() writes the other one and then counts up. */
    Clock shared[2]{};
    uint32_t latch = 0;
    uint64_t stream = 0;               // the engine's stream: kStreamOn | run << 32 | ring frame at position 0
};
inline constexpr uint64_t kStreamOn = 1ull << 63;

/* One step: the link, the graph, the periods. Every 1 to 2 ms while active(). */
State step(Output &o, uint64_t now_ns) noexcept;
/* Take the graph down for good (any thread); step() until finished(). */
void request_stop(Output &o) noexcept;

/* Any thread. */
State state_of(const Output &o) noexcept;
bool finished(State s) noexcept;
bool ready(const Output &o) noexcept;       // an engine stream can join
uint32_t run_of(const Output &o) noexcept;  // changes with every start of the graph
/* The engine's stream begins: at now_ns its position is `frame` of the ring. False if not ready. */
bool join(Output &o, uint32_t frame, uint64_t now_ns) noexcept;
void leave(Output &o) noexcept;
bool joined(const Output &o) noexcept;      // the stream still plays on the graph it joined
/* The stream's position in the ring; false when not joined. */
bool position(const Output &o, uint64_t now_ns, uint32_t &frame) noexcept;
const char *state_name(State s) noexcept;

} // namespace malum::q8b_audio
