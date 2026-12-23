/* Host scenarios for malum-kext/q8b_dp_play against the scripted ADSP: command order, contents, the ring, and
 * taking the graph down after refusals, lost answers and stops.
 * Usage: q8b_dp_play <scenario>; prints "<scenario> PASS" or FAIL lines. */
#include <vector>

#include "q8b_adsp_script.hpp"
#include "q8b_dp_play.hpp"

namespace play = malum::q8b_dp_play;
using play::Player;
using play::Step;

namespace {

constexpr uint32_t kHandle = 0x77, kPeriod = 4096, kPeriods = 4;
constexpr uint64_t kRing = 0x90000000;

struct Seen {
    uint32_t opcode, dst_port, token;
    std::vector<uint32_t> w;  // payload words
};
std::vector<Seen> g_seen;
std::vector<std::vector<uint8_t>> g_out;  // answers waiting for the DSP's FIFO
uint32_t g_refuse, g_silent;              // opcode to refuse with status 9 / never to answer
std::vector<uint32_t> g_filled;

void answer(const GprPacket &q, uint32_t opcode, std::vector<uint32_t> words, uint32_t token) {
    GprPacket r{};
    r.dst_domain = q.src_domain;
    r.src_domain = q.dst_domain;
    r.src_port = q.dst_port;
    r.dst_port = q.src_port;
    r.token = token;
    r.opcode = opcode;
    std::vector<uint8_t> out(GPR_MAX_PACKET);
    out.resize(gpr_encode(out.data(), GPR_MAX_PACKET, &r, words.data(), static_cast<uint32_t>(words.size() * 4)));
    g_out.push_back(out);
}

void dsp_packet(const uint8_t *data, uint32_t length) {
    GprPacket q;
    CHECK(gpr_decode(data, length, &q) == GprOk);
    CHECK(q.src_port == play::kPort && q.dst_domain == GPR_DOMAIN_ADSP && q.src_domain == GPR_DOMAIN_APPS);
    Seen s{q.opcode, q.dst_port, q.token, {}};
    s.w.resize(q.payload_bytes / 4);
    std::memcpy(s.w.data(), q.payload, s.w.size() * 4);
    g_seen.push_back(s);
    if (q.opcode == g_silent || q.opcode == AR_OP_WRITE) return;  // writes complete through play_one()
    if (q.opcode == g_refuse)
        answer(q, GPR_OP_BASIC_RESULT, {q.opcode, 9}, q.token);
    else if (q.opcode == AR_OP_MEM_MAP)
        answer(q, AR_OP_MEM_MAP_DONE, {kHandle}, q.token);
    else
        answer(q, GPR_OP_BASIC_RESULT, {q.opcode, 0}, q.token);
}

/* The DSP has played the buffer of write command `s`. */
void complete(const Seen &s, uint32_t status = 0) {
    GprPacket q{};
    q.src_domain = GPR_DOMAIN_APPS;
    q.dst_domain = GPR_DOMAIN_ADSP;
    q.src_port = play::kPort;
    q.dst_port = play::kShmem;
    answer(q, AR_OP_WRITE_DONE, {s.w[0], s.w[1], s.w[2], status}, s.token);
}

Regs g_regs;
Adsp g_adsp;
Player g_player;

void fill(void *, uint32_t period) { g_filled.push_back(period); }

play::Config config() { return {kRing, kPeriod, kPeriods, {48000, 16, 2}, nullptr, fill}; }

void link_up() {
    smem_build();
    start(g_link, hw_and_buffers(g_regs));
    static const uint32_t ready[] = {1};
    g_adsp.statuses = ready;
    g_adsp.count = 1;
    g_adsp.packet = dsp_packet;
    adsp_boot(g_adsp, g_regs);
    CHECK(pump(g_link, &g_adsp, 200) == Stage::kReady);
}

void run(int rounds = 200) {
    for (int i = 0; i < rounds; ++i) {
        play::poll(g_player);
        adsp_step(g_adsp);
        if (!g_out.empty() &&
            qcom_glink_send(&g_adsp.g, g_adsp.ch, g_out[0].data(), static_cast<uint32_t>(g_out[0].size())) ==
                QcomGlinkOk)
            g_out.erase(g_out.begin());
    }
}

void begin() {
    link_up();
    CHECK(play::start(g_player, g_link, config()));
}

std::vector<uint32_t> opcodes() {
    std::vector<uint32_t> v;
    for (const Seen &s : g_seen) v.push_back(s.opcode);
    return v;
}
using Ops = std::vector<uint32_t>;

/* The body of parameter `id` for instance `iid` in a command with an in-band command header. */
std::vector<uint32_t> param(const Seen &s, uint32_t iid, uint32_t id) {
    CHECK(s.w.size() >= 4 && s.w[3] == s.w.size() * 4 - 16);
    for (size_t at = 4; at + 4 <= s.w.size();) {
        const size_t n = s.w[at + 2] / 4;
        CHECK(s.w[at + 2] % 8 == 0 && at + 4 + n <= s.w.size());
        if (at + 4 + n > s.w.size()) break;
        if (s.w[at] == iid && s.w[at + 1] == id)
            return {s.w.begin() + static_cast<long>(at) + 4, s.w.begin() + static_cast<long>(at + 4 + n)};
        at += 4 + n;
    }
    CHECK(!"parameter missing");
    return {};
}
using W = std::vector<uint32_t>;

void plays_and_stops() {
    begin();
    run();
    CHECK(g_player.step == Step::kPlaying);
    const Ops up = {AR_OP_GRAPH_OPEN, AR_OP_GRAPH_OPEN, AR_OP_SET_CFG, AR_OP_SET_CFG, AR_OP_SET_CFG, AR_OP_MEM_MAP,
                    AR_OP_GRAPH_PREPARE, AR_OP_GRAPH_PREPARE, AR_OP_GRAPH_START, AR_OP_GRAPH_START,
                    AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE, AR_OP_WRITE};
    CHECK(opcodes() == up);
    CHECK(g_player.ring_mapped && g_player.handle == kHandle);
    g_seen.clear();
    play::stop(g_player);
    run();
    CHECK(g_player.step == Step::kStopped);
    CHECK((opcodes() == Ops{AR_OP_GRAPH_STOP, AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}));
    CHECK((param(g_seen[0], 1, 0x08001005) == W{2, play::kStreamGraph, play::kDeviceGraph, 0}));
    CHECK(g_seen[2].w[0] == kHandle);
    CHECK(!g_player.ring_mapped);
    g_seen.clear();
    CHECK(play::start(g_player, g_link, config()));  // and once more on the same link
    run();
    CHECK(g_player.step == Step::kPlaying && g_seen.size() == 14);
}

/* Expected values: the board topology's MultiMedia4 -> DISPLAY_PORT_RX_2 route and Linux's audioreach.c layout. */
void packet_contents() {
    begin();
    run();
    CHECK(g_seen.size() == 14);
    if (g_seen.size() != 14) return;
    const Seen &dev = g_seen[0], &stream = g_seen[1], &dp = g_seen[2], &shm = g_seen[4], &map = g_seen[5];
    CHECK((param(dev, 1, 0x08001001) == W{1, 0x4014, 3, 0x0800100e, 4, 2, 0x0800100f, 4, 1, 0x08001010, 4, 1}));
    CHECK((param(dev, 1, 0x08001000) == W{1, 0x4014, 4, 0x08001011, 8, 1, 3, 0x08001012, 4, 1, 0x08001013, 4, 8192,
                                          0x08001014, 4, 2}));
    CHECK((param(dev, 1, 0x08001002) == W{1, 0x4014, 0x4014, 1, 0x07001069, 0x6141}));
    CHECK((param(dev, 1, 0x08001003) == W{1, 0x6141, 1, 0x08001015, 8, 1, 0, 0}));
    CHECK((param(dev, 1, 0x08001004) == W{0, 0}));
    CHECK((param(stream, 1, 0x08001001) == W{1, 0x4004, 3, 0x0800100e, 4, 2, 0x0800100f, 4, 2, 0x08001010, 4, 1}));
    CHECK((param(stream, 1, 0x08001002) == W{1, 0x4004, 0x4004, 3, 0x07001000, 0x6030, 0x07001005, 0x6031,
                                             0x07001003, 0x6032}));
    CHECK((param(stream, 1, 0x08001004) == W{3, 0x6030, 1, 0x6031, 2, 0x6031, 1, 0x6032, 2, 0x6032, 1, 0x6141, 2, 0}));
    CHECK((param(dp, 0x6141, 0x08001017) == W{48000, 16 | 2 << 16, 1, 0}));
    CHECK((param(dp, 0x6141, 0x08001018) == W{1, 0}));
    CHECK((param(dp, 0x6141, 0x08001154) == W{0, 0, 2, 0}));
    CHECK(shm.dst_port == 0x6030);
    CHECK(param(shm, 0x6030, 0x0800100c)[3] == 48000);
    CHECK(map.w[0] == (3 | 1 << 16) && map.w[2] == kRing && map.w[3] == 1 && map.w[4] == kPeriod * kPeriods);
    for (uint32_t i = 0; i < kPeriods; ++i) {
        const Seen &w = g_seen[10 + i];
        CHECK(w.dst_port == 0x6030 && w.w[0] == kRing + i * kPeriod && w.w[1] == 1);
        CHECK(w.w[2] == kHandle && w.w[3] == kPeriod);
    }
}

void ring_refills_in_order() {
    begin();
    run();
    std::vector<Seen> writes(g_seen.end() - 4, g_seen.end());
    g_seen.clear();
    complete(writes[0]);
    complete(writes[0]);  // twice, both read by one poll: the second one is stale
    complete(writes[1], 5);
    for (const auto &m : g_out)
        CHECK(qcom_glink_send(&g_adsp.g, g_adsp.ch, m.data(), static_cast<uint32_t>(m.size())) == QcomGlinkOk);
    g_out.clear();
    run();
    CHECK((g_filled == std::vector<uint32_t>{0, 1}));
    CHECK(g_player.played == 1 && g_player.write_errors == 1);
    CHECK(g_seen.size() == 2 && g_seen[0].w[0] == kRing && g_seen[1].w[0] == kRing + kPeriod);
    CHECK(g_player.step == Step::kPlaying);
}

struct Case {
    uint32_t opcode;
    Step failed;
    Ops cleanup;
};
const Case kCases[] = {
    {AR_OP_GRAPH_OPEN, Step::kOpenDevice, {}},
    {AR_OP_SET_CFG, Step::kConfigDevice, {AR_OP_GRAPH_CLOSE}},
    {AR_OP_MEM_MAP, Step::kMap, {AR_OP_GRAPH_CLOSE}},
    {AR_OP_GRAPH_PREPARE, Step::kPrepareDevice, {AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}},
    {AR_OP_GRAPH_START, Step::kStartStream, {AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}},
};

void refusals_clean_up() {
    link_up();
    for (const Case &c : kCases) {
        g_refuse = c.opcode;
        g_seen.clear();
        CHECK(play::start(g_player, g_link, config()));
        run();
        CHECK(g_player.step == Step::kFailed && g_player.failed_step == c.failed && g_player.status == 9);
        CHECK(!g_player.ring_mapped);
        Ops ops = opcodes();
        while (!ops.empty() && ops.front() != c.opcode) ops.erase(ops.begin());
        CHECK(!ops.empty() && Ops(ops.begin() + 1, ops.end()) == c.cleanup);
    }
}

/* Without an answer the DSP may have carried the command out: close it, and never call the ring free. */
void lost_answers_clean_up() {
    begin();
    g_silent = AR_OP_GRAPH_OPEN;
    run();
    CHECK(g_player.step == Step::kOpenDevice && g_player.waiting);
    play::timeout(g_player);
    run();
    CHECK(g_player.step == Step::kFailed && g_player.failed_step == Step::kOpenDevice);
    CHECK((opcodes() == Ops{AR_OP_GRAPH_OPEN, AR_OP_GRAPH_CLOSE}));
    g_silent = AR_OP_MEM_MAP;
    CHECK(play::start(g_player, g_link, config()));
    run();
    play::timeout(g_player);
    run();
    CHECK(g_player.step == Step::kFailed && g_player.failed_step == Step::kMap && g_player.ring_mapped);
}

void stop_during_map_unmaps() {
    begin();
    g_silent = AR_OP_MEM_MAP;
    run();
    CHECK(g_player.step == Step::kMap && g_player.waiting);
    play::stop(g_player);
    run(5);
    CHECK(!play::finished(g_player.step));
    GprPacket q{};
    q.src_domain = GPR_DOMAIN_APPS;
    q.dst_domain = GPR_DOMAIN_ADSP;
    q.src_port = play::kPort;
    q.dst_port = AR_APM_IID;
    answer(q, AR_OP_MEM_MAP_DONE, {kHandle}, g_seen.back().token);
    g_seen.clear();
    run();
    CHECK(g_player.step == Step::kStopped && !g_player.ring_mapped);
    CHECK((opcodes() == Ops{AR_OP_GRAPH_CLOSE, AR_OP_MEM_UNMAP}));
}

void dead_link_keeps_the_ring() {
    begin();
    run();
    g_link.channel_up = 0;
    CHECK(play::poll(g_player) == Step::kFailed);
    CHECK(g_player.ring_mapped && g_player.failed_step == Step::kPlaying);
}

/* 10 ms periods, the step Linux keeps to, do not fill pages: the map is rounded up, the periods are not. */
void maps_whole_pages() {
    link_up();
    play::Config c = config();
    c.period_bytes = 1920;
    CHECK(play::start(g_player, g_link, c));
    run();
    CHECK(g_player.step == Step::kPlaying && g_seen.size() == 14);
    if (g_seen.size() != 14) return;
    CHECK(g_seen[5].w[4] == 8192);
    CHECK(g_seen[13].w[0] == kRing + 3 * 1920 && g_seen[13].w[3] == 1920);
    c.phys = 0xfffff000;  // the ring's rounded end would cross 4 GiB
    CHECK(!play::start(g_player, g_link, c));
}

void rejects_bad_configs() {
    link_up();
    play::Config c = config();
    c.phys += 8;
    CHECK(!play::start(g_player, g_link, c));
    c = config();
    c.phys = 0xfffff000;  // would cross 4 GiB, into the stream index
    CHECK(!play::start(g_player, g_link, c));
    c = config();
    c.periods = play::kMaxPeriods + 1;
    CHECK(!play::start(g_player, g_link, c));
    c = config();
    c.period_bytes = 1004;  // not a multiple of 8
    CHECK(!play::start(g_player, g_link, c));
    c = config();
    c.format.bits = 24;
    CHECK(!play::start(g_player, g_link, c));
    g_link.stage = Stage::kWaitApm;
    CHECK(!play::start(g_player, g_link, config()));
}

} // namespace

int main(int argc, char **argv) {
    static const struct {
        const char *name;
        void (*run)();
    } kAll[] = {{"plays_and_stops", plays_and_stops},
                {"packet_contents", packet_contents},
                {"ring_refills_in_order", ring_refills_in_order},
                {"refusals_clean_up", refusals_clean_up},
                {"lost_answers_clean_up", lost_answers_clean_up},
                {"stop_during_map_unmaps", stop_during_map_unmaps},
                {"dead_link_keeps_the_ring", dead_link_keeps_the_ring},
                {"maps_whole_pages", maps_whole_pages},
                {"rejects_bad_configs", rejects_bad_configs}};
    for (const auto &s : kAll) {
        if (argc != 2 || std::strcmp(argv[1], s.name)) continue;
        s.run();
        if (!g_fail) std::printf("%s PASS\n", s.name);
        return g_fail ? 1 : 0;
    }
    return 2;
}
