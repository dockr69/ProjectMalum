#pragma once
/* Plays PCM on the Q8B's HDMI output through the audio DSP: the APM graph, its configuration and the ring of
 * buffers, over an open link (q8b_adsp_link). Free of kernel calls; host-tested in tests/q8b_dp_play.cpp.
 *
 * Graph: shared memory endpoint -> PCM decoder -> PCM converter -> DisplayPort sink. Instance ids, container
 * capabilities and directions are the ones Radxa's Linux uses for MultiMedia4 -> DISPLAY_PORT_RX_2 on this board;
 * its volume, MFC (resampler) and logger modules are left out: one fixed format needs none of them. [board: unproven]
 * Commands follow Linux's audioreach.c / q6apm.c (facts, no code taken). Linux asks the PRM for no clock here.
 *
 * Only the DSP half: the DisplayPort controller must send audio packets too, or the TV stays silent. */
#include <stdint.h>

#include "q8b_adsp_link.hpp"
#include "qcom_unixnu/ShengAudioReach.h"

namespace malum::q8b_dp_play {

inline constexpr uint32_t kStreamGraph = 0x4004, kDeviceGraph = 0x4014;  // subgraph and container ids
inline constexpr uint32_t kShmem = 0x6030, kDecoder = 0x6031, kConverter = 0x6032, kDpSink = 0x6141;
inline constexpr uint32_t kModDpSink = 0x07001069;
inline constexpr uint32_t kDpTx = 2;       // DISPLAY_PORT_RX_2: the controller behind the HDMI bridge
inline constexpr uint32_t kPort = 0x10000000;  // our GPR port (Linux's dynamic range)
/* The DSP reaches memory as SMMU stream 0x0c01: Linux puts the stream index (1) above bit 32 (q6apm-dai.c). */
inline constexpr uint64_t kStreamIndex = 1ull << 32;
inline constexpr uint32_t kMaxPeriods = 8;

enum class Step : uint8_t {
    kIdle,
    kOpenDevice, kOpenStream, kConfigDevice, kConfigStream, kConfigShmem, kMap,
    kPrepareDevice, kPrepareStream, kStartStream, kStartDevice,
    kPlaying,
    kStop, kClose, kUnmap,  // taking the graph down, after stop() or a failed step
    kStopped,
    kFailed,
};

struct Config {
    uint64_t phys;          // physically contiguous ring, 4 KiB aligned, below 4 GiB
    uint32_t period_bytes;  // multiple of 8
    uint32_t periods;       // 2..kMaxPeriods; the memory goes on to the next 4 KiB boundary: that much is mapped
    ArFormat format;        // 16 bit, 2 channels
    void *ctx;
    void (*fill)(void *ctx, uint32_t period);  // the DSP is done with this period: write new samples
};

struct Player {
    q8b_adsp_link::Link *link = nullptr;
    Config cfg{};
    Step step = Step::kIdle;
    Step failed_step = Step::kIdle;  // which step failed, kIdle if none
    uint32_t status = 0;             // the DSP's status for it; 0xffffffff: no answer, 0xfffffffe: not sent
    uint32_t token = 0;
    GprCommand command{};
    bool waiting = false;            // the command is out, no answer yet
    bool stopping = false;           // stop() came while a command was out: take down after its answer
    /* What the DSP may hold, set when the command goes out: an unanswered one may still have been carried out. */
    bool device_open = false, stream_open = false, started = false;
    bool ring_mapped = false;        // the DSP may read the ring: do not free it, whatever the step says
    uint32_t handle = 0;             // the DSP's handle for the ring
    uint32_t to_send = 0;            // bit per period: filled, not handed to the DSP yet
    uint32_t next = 0;               // the period to hand over next
    uint32_t period_token[kMaxPeriods]{};  // nonzero: with the DSP
    uint32_t played = 0, write_errors = 0;
};

/* Takes over l.packet and begins; false if the link is not ready or cfg is invalid. */
bool start(Player &p, q8b_adsp_link::Link &l, const Config &cfg) noexcept;
/* One step: runs the link, sends what is due. Call it on every doorbell or timer tick. */
Step poll(Player &p) noexcept;
/* No answer to the current command in time. */
Step timeout(Player &p) noexcept;
/* Stops, closes and unmaps; poll until finished(). Free the ring only if ring_mapped is false then: after a lost
 * answer or a dead link the DSP may still have it. */
void stop(Player &p) noexcept;
/* What the DSP is given to map: the ring in whole 4 KiB pages, as in Linux. */
inline uint64_t mapped_bytes(const Config &c) noexcept {
    return (uint64_t{c.period_bytes} * c.periods + 4095u) & ~uint64_t{4095u};
}
bool finished(Step s) noexcept;
const char *step_name(Step s) noexcept;

/* The two packets UniXNU's encoder does not have; 0 if they do not fit. */
uint32_t encode_open(uint8_t *out, uint32_t capacity, uint32_t token, bool device) noexcept;
uint32_t encode_dp_config(uint8_t *out, uint32_t capacity, uint32_t token, const ArFormat &f) noexcept;

} // namespace malum::q8b_dp_play
