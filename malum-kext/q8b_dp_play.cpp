/* HDMI playback through the Q8B audio DSP (q8b_dp_play.hpp). */
#include "q8b_dp_play.hpp"

namespace malum::q8b_dp_play {

namespace link = malum::q8b_adsp_link;

namespace {

constexpr uint32_t kNoAnswer = 0xffffffffu, kNotSent = 0xfffffffeu;

struct Words {
    uint8_t *p;
    uint32_t cap, n = 0;
    bool bad = false;
    void u8(uint32_t v) noexcept {
        if (n >= cap)
            bad = true;
        else
            p[n++] = static_cast<uint8_t>(v);
    }
    void u32(uint32_t v) noexcept {
        for (uint32_t i = 0; i < 4; ++i) u8(v >> (8 * i));
    }
    template <typename... T> void words(T... v) noexcept { (u32(static_cast<uint32_t>(v)), ...); }
    void set32(uint32_t at, uint32_t v) noexcept {
        for (uint32_t i = 0; i < 4 && at + i < n; ++i) p[at + i] = static_cast<uint8_t>(v >> (8 * i));
    }
    /* A parameter block for the APM: instance, id, size (body and padding to 8 bytes), error. */
    uint32_t begin(uint32_t id) noexcept {
        const uint32_t at = n;
        words(AR_APM_IID, id, 0, 0);
        return at;
    }
    void end(uint32_t at) noexcept {
        while (!bad && (n - at) % 8) u8(0);
        set32(at + 8, n - at - 16);
    }
};

struct Module {
    uint32_t id, iid, inputs, outputs, to;  // to: the instance its output feeds, 0 for none
};

} // namespace

uint32_t encode_open(uint8_t *out, uint32_t capacity, uint32_t token, bool device) noexcept {
    static constexpr Module kStream[] = {{AR_MOD_WR_SHMEM, kShmem, 0, 1, kDecoder},
                                         {AR_MOD_PCM_DEC, kDecoder, 1, 1, kConverter},
                                         {AR_MOD_PCM_CNV, kConverter, 1, 1, kDpSink}};
    static constexpr Module kDevice[] = {{kModDpSink, kDpSink, 1, 0, 0}};
    const Module *m = device ? kDevice : kStream;
    const uint32_t count = device ? 1 : 3, graph = device ? kDeviceGraph : kStreamGraph;
    const uint32_t direction = device ? 1 : 2, capability = device ? 3 : 2;

    uint8_t payload[AR_MAX_PAYLOAD];
    Words w{payload, sizeof(payload)};
    w.words(0, 0, 0, 0);  // command header: in-band, size set below
    uint32_t at = w.begin(0x08001001);  // subgraph: low latency, direction, playback
    w.words(1, graph, 3, 0x0800100e, 4, 2, 0x0800100f, 4, direction, 0x08001010, 4, 1);
    w.end(at);
    at = w.begin(0x08001000);  // container: capability, position (stream), stack, processor (ADSP)
    w.words(1, graph, 4, 0x08001011, 8, 1, capability, 0x08001012, 4, 1, 0x08001013, 4, 8192, 0x08001014, 4, 2);
    w.end(at);
    at = w.begin(0x08001002);  // modules
    w.words(1, graph, graph, count);
    for (uint32_t i = 0; i < count; ++i) w.words(m[i].id, m[i].iid);
    w.end(at);
    at = w.begin(0x08001003);  // their port counts
    w.words(count);
    for (uint32_t i = 0; i < count; ++i) w.words(m[i].iid, 1, 0x08001015, 8, m[i].inputs, m[i].outputs);
    w.end(at);
    at = w.begin(0x08001004);  // connections: output port 1 to input port 2
    w.words(device ? 0 : count);
    for (uint32_t i = 0; i < count; ++i)
        if (m[i].to) w.words(m[i].iid, 1, m[i].to, 2);
    w.end(at);
    if (w.bad) return 0;
    w.set32(12, w.n - 16);
    GprPacket g{};
    g.dst_domain = GPR_DOMAIN_ADSP;
    g.src_domain = GPR_DOMAIN_APPS;
    g.src_port = kPort;
    g.dst_port = AR_APM_IID;
    g.token = token;
    g.opcode = AR_OP_GRAPH_OPEN;
    return gpr_encode(out, capacity, &g, payload, w.n);
}

uint32_t encode_dp_config(uint8_t *out, uint32_t capacity, uint32_t token, const ArFormat &f) noexcept {
    uint8_t mf[16]{}, factor[8]{}, dp[16]{};  // padded to 8 bytes, as Linux counts them
    Words a{mf, sizeof(mf)}, b{factor, sizeof(factor)}, c{dp, sizeof(dp)};
    a.words(f.rate, f.bits | uint32_t{f.channels} << 16, 1);  // 1: fixed point
    b.words(1);
    c.words(0, 0, kDpTx);  // channel allocation 0 (front left/right), MST stream 0, controller
    const ArParam params[] = {{kDpSink, 0x08001017, sizeof(mf), mf},
                              {kDpSink, 0x08001018, sizeof(factor), factor},
                              {kDpSink, 0x08001154, sizeof(dp), dp}};
    return ar_set_cfg(out, capacity, kPort, token, AR_APM_IID, params, 3);
}

namespace {

uint32_t next_token(Player &p) noexcept {
    if (++p.token == 0) ++p.token;
    return p.token;
}

uint32_t encode(Player &p, uint8_t *out, uint32_t cap, uint32_t token, uint32_t &answer) noexcept {
    const Config &c = p.cfg;
    const auto graph = [&](uint32_t op, uint32_t sg) { return ar_graph_command(out, cap, kPort, token, op, sg); };
    answer = GPR_OP_BASIC_RESULT;
    switch (p.step) {
    case Step::kOpenDevice: return encode_open(out, cap, token, true);
    case Step::kOpenStream: return encode_open(out, cap, token, false);
    case Step::kConfigDevice: return encode_dp_config(out, cap, token, c.format);
    case Step::kConfigStream:
        return ar_config_playback_stream_ids(out, cap, kPort, token, kDecoder, kConverter, &c.format);
    case Step::kConfigShmem: return ar_config_playback_shmem_id(out, cap, kPort, token, kShmem, &c.format);
    case Step::kMap:
        answer = AR_OP_MEM_MAP_DONE;
        return ar_map(out, cap, kPort, token, c.phys | kStreamIndex, c.period_bytes * c.periods);
    case Step::kPrepareDevice: return graph(AR_OP_GRAPH_PREPARE, kDeviceGraph);
    case Step::kPrepareStream: return graph(AR_OP_GRAPH_PREPARE, kStreamGraph);
    case Step::kStartStream: return graph(AR_OP_GRAPH_START, kStreamGraph);
    case Step::kStartDevice: return graph(AR_OP_GRAPH_START, kDeviceGraph);
    case Step::kStop:
    case Step::kClose: {
        const uint32_t both[] = {kStreamGraph, kDeviceGraph};
        return ar_graph_command_list(out, cap, kPort, token,
                                     p.step == Step::kStop ? AR_OP_GRAPH_STOP : AR_OP_GRAPH_CLOSE,
                                     p.stream_open ? both : both + 1, p.stream_open ? 2 : 1);
    }
    case Step::kUnmap: return ar_unmap(out, cap, kPort, token, p.handle);
    default: return 0;
    }
}

bool taking_down(Step s) noexcept { return s == Step::kStop || s == Step::kClose || s == Step::kUnmap; }

/* The next step of taking the graph down that has something to do. */
void down(Player &p, Step from) noexcept {
    p.waiting = false;
    p.stopping = false;
    if (from == Step::kStop && !p.started) from = Step::kClose;
    if (from == Step::kClose && !p.device_open) from = Step::kUnmap;
    if (from == Step::kUnmap && !p.handle) from = Step::kStopped;
    p.step = from == Step::kStopped && p.failed_step != Step::kIdle ? Step::kFailed : from;
}

void after_down_step(Player &p) noexcept {
    if (p.step == Step::kStop) {
        p.started = false;
        return down(p, Step::kClose);
    }
    if (p.step == Step::kClose) {
        p.device_open = p.stream_open = false;
        return down(p, Step::kUnmap);
    }
    p.handle = 0;  // tried once; ring_mapped tells whether it worked
    down(p, Step::kStopped);
}

/* The current command goes out: from here on the DSP may have carried it out. */
void mark_sent(Player &p) noexcept {
    if (p.step == Step::kOpenDevice) p.device_open = true;
    if (p.step == Step::kOpenStream) p.stream_open = true;
    if (p.step == Step::kMap) p.ring_mapped = true;
    if (p.step == Step::kStartStream) p.started = true;
}

/* The DSP refused the current command, so it holds nothing from it. */
void mark_refused(Player &p) noexcept {
    if (p.step == Step::kOpenDevice) p.device_open = false;
    if (p.step == Step::kOpenStream) p.stream_open = false;
    if (p.step == Step::kMap) p.ring_mapped = false;
    if (p.step == Step::kStartStream) p.started = false;
}

void fail(Player &p, uint32_t status) noexcept {
    if (p.failed_step == Step::kIdle) {
        p.failed_step = p.step;
        p.status = status;
    }
    if (taking_down(p.step)) return after_down_step(p);  // go on: later steps still release what they can
    down(p, Step::kStop);
}

void advance(Player &p, const ArAnswer &a) noexcept {
    p.waiting = false;
    if (p.step == Step::kMap) p.handle = a.handle;
    if (p.step == Step::kUnmap) p.ring_mapped = false;
    if (p.stopping) return down(p, Step::kStop);
    if (taking_down(p.step)) return after_down_step(p);
    p.step = static_cast<Step>(static_cast<uint8_t>(p.step) + 1);
}

void on_packet(void *ctx, const uint8_t *data, uint32_t length) {
    Player &p = *static_cast<Player *>(ctx);
    ArAnswer a;
    if (ar_parse(data, length, &a) == ArBad) return;
    if (a.src_port == kShmem && a.dst_port == kPort && (a.kind == ArWriteDone || a.kind == ArBasicResult)) {
        for (uint32_t i = 0; i < p.cfg.periods; ++i) {
            if (!p.period_token[i] || p.period_token[i] != a.token) continue;
            /* A basic result with status 0 only acknowledges the write; the buffer comes back later. */
            if (a.kind == ArBasicResult && !a.status) return;
            p.period_token[i] = 0;
            if (a.status)
                ++p.write_errors;
            else
                ++p.played;
            if (p.step != Step::kPlaying) return;
            if (p.cfg.fill) p.cfg.fill(p.cfg.ctx, i);
            p.to_send |= 1u << i;
            return;
        }
    }
    if (!p.waiting) return;
    const int match = ar_answer_matches(&p.command, &a);
    if (match == GprUnmatched) return;
    if (a.status) {
        mark_refused(p);
        return fail(p, a.status);
    }
    if (p.step == Step::kMap && (match != GprMatchedResponse || !a.handle)) return;  // an acknowledgement
    advance(p, a);
}

void send_command(Player &p) noexcept {
    uint8_t out[GPR_MAX_PACKET];
    uint32_t answer = 0;
    const uint32_t n = encode(p, out, sizeof(out), next_token(p), answer);
    if (!n || gpr_command_init(&p.command, out, n, answer) != GprOk) return fail(p, kNotSent);
    const int rc = link::send(*p.link, out, n);
    if (rc == QcomGlinkAgain) return;  // encoded again on the next poll
    if (rc != QcomGlinkOk) return fail(p, kNotSent);
    mark_sent(p);
    p.waiting = true;
}

void send_periods(Player &p) noexcept {
    const Config &c = p.cfg;
    while (p.to_send & 1u << p.next) {
        uint8_t out[GPR_MAX_PACKET];
        const uint32_t token = next_token(p);
        const uint32_t n = ar_write_endpoint(out, sizeof(out), kPort, token, kShmem,
                                             (c.phys + uint64_t{p.next} * c.period_bytes) | kStreamIndex, p.handle,
                                             c.period_bytes);
        const int rc = n ? link::send(*p.link, out, n) : QcomGlinkArgument;
        if (rc == QcomGlinkAgain) return;
        if (rc != QcomGlinkOk) return fail(p, kNotSent);
        p.period_token[p.next] = token;
        p.to_send &= ~(1u << p.next);
        p.next = (p.next + 1) % c.periods;
    }
}

} // namespace

bool finished(Step s) noexcept { return s == Step::kIdle || s == Step::kStopped || s == Step::kFailed; }

bool start(Player &p, link::Link &l, const Config &c) noexcept {
    const uint64_t ring = uint64_t{c.period_bytes} * c.periods;
    if (l.stage != link::Stage::kReady || !c.phys || (c.phys & 0xfff) || !c.period_bytes || c.period_bytes % 8 ||
        c.periods < 2 || c.periods > kMaxPeriods || ring % 4096 || ring > 0x100000 ||
        c.phys + ring > kStreamIndex || c.format.bits != 16 || c.format.channels != 2 || !c.format.rate)
        return false;
    const uint32_t token = p.token;  // keep counting: a late answer to an earlier run matches nothing
    p = Player{};
    p.token = token;
    p.link = &l;
    p.cfg = c;
    p.to_send = (1u << c.periods) - 1;
    p.step = Step::kOpenDevice;
    l.packet = on_packet;
    l.packet_ctx = &p;
    return true;
}

Step poll(Player &p) noexcept {
    if (finished(p.step)) return p.step;
    if (link::service(*p.link) != link::Stage::kReady) {
        if (p.failed_step == Step::kIdle) p.failed_step = p.step;
        p.status = kNoAnswer;
        return p.step = Step::kFailed;
    }
    if (finished(p.step)) return p.step;
    if (p.step == Step::kPlaying)
        send_periods(p);
    else if (!p.waiting)
        send_command(p);
    return p.step;
}

Step timeout(Player &p) noexcept {
    if (p.waiting) fail(p, kNoAnswer);
    return p.step;
}

void stop(Player &p) noexcept {
    if (finished(p.step) || taking_down(p.step)) return;
    if (p.waiting)
        p.stopping = true;  // its answer decides what there is to take down
    else
        down(p, Step::kStop);
}

const char *step_name(Step s) noexcept {
    switch (s) {
    case Step::kIdle: return "idle";
    case Step::kOpenDevice: return "open device graph";
    case Step::kOpenStream: return "open stream graph";
    case Step::kConfigDevice: return "configure DisplayPort sink";
    case Step::kConfigStream: return "configure PCM modules";
    case Step::kConfigShmem: return "configure shared memory endpoint";
    case Step::kMap: return "map ring";
    case Step::kPrepareDevice: return "prepare device graph";
    case Step::kPrepareStream: return "prepare stream graph";
    case Step::kStartStream: return "start stream graph";
    case Step::kStartDevice: return "start device graph";
    case Step::kPlaying: return "playing";
    case Step::kStop: return "stop";
    case Step::kClose: return "close";
    case Step::kUnmap: return "unmap ring";
    case Step::kStopped: return "stopped";
    case Step::kFailed: return "failed";
    }
    return "?";
}

} // namespace malum::q8b_dp_play
