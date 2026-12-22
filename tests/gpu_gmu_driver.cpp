// Host checks for malum-kext/gpu_gmu.{hpp,cpp}: GMU image parsing and the HFI queues against a fake GMU.
#include "gpu_gmu.hpp"
#include <cstdio>
#include <cstring>
#include <vector>

using namespace malum::gmu;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

void put32(std::vector<uint8_t> &v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
void block(std::vector<uint8_t> &v, uint32_t va, uint32_t size, bool pad = true) {
    put32(v, va);
    put32(v, size);
    put32(v, 0);
    put32(v, 0);
    for (uint32_t i = 0; i < size; ++i) v.push_back(uint8_t(0xa0 + i));
    if (pad)
        while (v.size() % 4) v.push_back(0);
}
int parse(const std::vector<uint8_t> &v, Block *b, size_t cap, size_t *n) { return parse_image(v.data(), v.size(), b, cap, n); }

bool image_ok() {
    std::vector<uint8_t> v;
    block(v, 0x0, 6);             /* ITCM */
    block(v, 0x10004000, 8);      /* DTCM */
    block(v, 0x60000000, 0);      /* descriptor */
    block(v, 0x60400000, 12);     /* memory */
    block(v, 0x3ffc, 4, false);   /* ITCM, the last word */
    Block b[8];
    size_t n = 99;
    CHECK(parse(v, b, 8, &n) == kOk && n == 5);
    CHECK(b[0].dest == Dest::Itcm && b[0].va == 0 && b[0].size == 6 && b[0].payload == 16);
    CHECK(b[1].dest == Dest::Dtcm && b[1].payload == 16 + 8 + 16);
    CHECK(b[2].dest == Dest::Descriptor && b[3].dest == Dest::Memory && b[4].dest == Dest::Itcm);
    CHECK(v[b[3].payload] == 0xa0 && v[b[3].payload + 11] == 0xab);
    return true;
}

bool image_bad() {
    Block b[8];
    size_t n = 7;
    std::vector<uint8_t> v;
    block(v, 0x60400000, 16);
    v.resize(v.size() - 4); /* payload cut short */
    CHECK(parse(v, b, 8, &n) == kInval && n == 0);
    v.clear();
    block(v, 0x05000000, 4); /* no memory there */
    CHECK(parse(v, b, 8, &n) == kInval);
    v.clear();
    block(v, 0x3ff0, 0x20); /* straddles the ITCM end */
    CHECK(parse(v, b, 8, &n) == kInval);
    v.clear();
    block(v, 0x10007ff0, 0x20); /* straddles the DTCM end */
    CHECK(parse(v, b, 8, &n) == kInval);
    v.clear();
    block(v, 0x60406ffc, 8); /* runs past its range */
    CHECK(parse(v, b, 8, &n) == kInval);
    v.clear();
    put32(v, 0xfffffff0);
    put32(v, 0x20);
    put32(v, 0);
    put32(v, 0);
    v.resize(v.size() + 0x20);
    CHECK(parse(v, b, 8, &n) == kInval); /* wraps */
    v.clear();
    for (int i = 0; i < 3; ++i) block(v, 0x60000000, 4);
    CHECK(parse(v, b, 2, &n) == kNoSpace);
    CHECK(parse_image(nullptr, 0, b, 2, &n) == kInval);
    v.clear();
    block(v, 0x0, 4);
    v.resize(v.size() + 15); /* trailing bytes shorter than a header */
    CHECK(parse(v, b, 2, &n) == kOk && n == 1);
    return true;
}

/* ---- fake GMU ---- */
uint32_t g_region[kHfiWords];
bool g_pending, g_answer;
uint32_t g_ack_id_xor, g_ack_hdr_xor, g_ack_err, g_ack_size = 3, g_delays, g_doorbells, g_write_at_first_barrier;
int g_barriers;

uint32_t *q0() { return g_region + (kHfiQ0 - kHfiTable) / 4; }
uint32_t *q1() { return g_region + (kHfiQ1 - kHfiTable) / 4; }

void barrier(void *) {
    if (g_barriers++ == 0) g_write_at_first_barrier = hfi_qhdr(g_region, 0)[kQhWrite];
}
void doorbell(void *) {
    ++g_doorbells;
    if (!g_answer) return;
    uint32_t *qh = hfi_qhdr(g_region, 0), *ah = hfi_qhdr(g_region, 1);
    /* the GMU reads the message ending at the write index and acknowledges it */
    const uint32_t hdr = q0()[qh[kQhRead]], w = ah[kQhWrite];
    q1()[w] = ((hdr & 0xffu) ^ g_ack_id_xor) | g_ack_size << 8 | 2u << 16;
    q1()[(w + 1) % kQWords] = hdr ^ g_ack_hdr_xor;
    q1()[(w + 2) % kQWords] = g_ack_err;
    ah[kQhWrite] = (w + 4) % kQWords;
    qh[kQhRead] = qh[kQhWrite];
    g_pending = true;
}
bool pending(void *) { return g_pending; }
void clear(void *) { g_pending = false; }
void delay(void *, uint32_t us) { g_delays += us; }

HfiEnv env() {
    std::memset(g_region, 0, sizeof g_region);
    hfi_table_init(g_region);
    g_pending = false;
    g_answer = true;
    g_ack_id_xor = g_ack_hdr_xor = g_ack_err = g_delays = g_doorbells = 0;
    g_ack_size = 3;
    g_barriers = 0;
    return HfiEnv{nullptr, barrier, doorbell, pending, clear, delay};
}

bool table_layout() {
    env();
    CHECK(g_region[1] == 120 && g_region[2] == 6 && g_region[3] == 12 && g_region[4] == 2 && g_region[5] == 2);
    const uint32_t *h0 = hfi_qhdr(g_region, 0), *h1 = hfi_qhdr(g_region, 1);
    CHECK(h0[0] == 1 && h0[1] == kHfiQ0 && h0[2] == 0xa00 && h0[3] == 1024 && h0[6] == 1 && h0[8] == 1);
    CHECK(h1[1] == kHfiQ1 && h1[2] == 0xa01 && h1[kQhRead] == 0 && h1[kQhWrite] == 0);
    CHECK(kHfiWords == 3 * 1024);
    return true;
}

bool send_and_ack() {
    const HfiEnv e = env();
    uint32_t seq = 5;
    const uint32_t vote[3] = {1, 8, 0};
    CHECK(hfi_send(e, g_region, seq, 0x15, vote, 3) == kOk);
    const uint32_t hdr = hfi_header(0x15, 4, 0, 5);
    CHECK(q0()[0] == hdr && q0()[1] == 1 && q0()[2] == 8 && q0()[3] == 0 && seq == 6);
    CHECK(hfi_qhdr(g_region, 0)[kQhWrite] == 4 && g_write_at_first_barrier == 0); /* index after the message */
    CHECK(hfi_qhdr(g_region, 1)[kQhRead] == 4 && !g_pending && g_doorbells == 1);
    const uint32_t one[1] = {0};
    CHECK(hfi_send(e, g_region, seq, 0x10, one, 1) == kOk); /* size 2, padded to 4 */
    CHECK(q0()[4] == hfi_header(0x10, 2, 0, 6) && q0()[6] == 0xfafafafa && q0()[7] == 0xfafafafa);
    return true;
}

bool send_wraps() {
    const HfiEnv e = env();
    uint32_t *qh = hfi_qhdr(g_region, 0), *ah = hfi_qhdr(g_region, 1);
    qh[kQhWrite] = qh[kQhRead] = 1022;
    ah[kQhWrite] = ah[kQhRead] = 1022;
    uint32_t seq = 0;
    const uint32_t p[2] = {0x11, 0x22};
    CHECK(hfi_send(e, g_region, seq, 3, p, 2) == kOk);
    CHECK(q0()[1022] == hfi_header(3, 3, 0, 0) && q0()[1023] == 0x11 && q0()[0] == 0x22 && q0()[1] == 0xfafafafa);
    CHECK(qh[kQhWrite] == 2 && ah[kQhRead] == 2);
    return true;
}

bool send_needs_room() {
    const HfiEnv e = env();
    uint32_t *qh = hfi_qhdr(g_region, 0);
    qh[kQhWrite] = 10;
    qh[kQhRead] = 14; /* 3 words free: a 4-word slot does not fit */
    uint32_t seq = 9;
    const uint32_t p[2] = {1, 2};
    CHECK(hfi_send(e, g_region, seq, 3, p, 2) == kNoSpace);
    CHECK(qh[kQhWrite] == 10 && seq == 9 && q0()[10] == 0 && g_doorbells == 0);
    qh[kQhRead] = 15; /* 4 free: fits (the GMU has unread words from 15 on, so it does not answer this one) */
    g_answer = false;
    CHECK(hfi_send(e, g_region, seq, 3, p, 2) == kTimeout);
    CHECK(q0()[10] == hfi_header(3, 3, 0, 9) && qh[kQhWrite] == 14);
    qh[kQhWrite] = 2000;
    CHECK(hfi_send(e, g_region, seq, 3, p, 2) == kInval);
    return true;
}

bool timeout_is_bounded() {
    const HfiEnv e = env();
    g_answer = false;
    uint32_t seq = 0;
    CHECK(hfi_send(e, g_region, seq, 1, nullptr, 0) == kTimeout);
    CHECK(g_delays == 1000000); /* upstream's 1 s: 10000 polls of 100 us */
    return true;
}

bool bad_acks() {
    uint32_t seq = 0;
    HfiEnv e = env();
    g_ack_id_xor = 1;
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    e = env();
    g_ack_hdr_xor = 1u << 20; /* the ack of another message (sequence number differs) */
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    e = env();
    g_ack_err = 7;
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    e = env();
    g_ack_size = 2; /* too short to hold an error word */
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    CHECK(hfi_qhdr(g_region, 1)[kQhRead] == 0); /* not consumed */
    e = env();
    g_ack_size = 9; /* claims more than the GMU wrote */
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    e = env();
    g_answer = false;
    g_pending = true; /* doorbell answered but queue 1 empty */
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    e = env();
    hfi_qhdr(g_region, 1)[kQhRead] = 5000;
    CHECK(hfi_send(e, g_region, seq, 4, nullptr, 0) == kIo);
    return true;
}

struct Case {
    const char *name;
    bool (*fn)();
};
const Case kCases[] = {
    {"image_ok", image_ok},       {"image_bad", image_bad},       {"table_layout", table_layout},
    {"send_and_ack", send_and_ack}, {"send_wraps", send_wraps},   {"send_needs_room", send_needs_room},
    {"timeout_is_bounded", timeout_is_bounded}, {"bad_acks", bad_acks},
};

} // namespace

int main() {
    int failed = 0;
    for (const Case &c : kCases) {
        const bool ok = c.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", c.name);
        failed += !ok;
    }
    return failed;
}
