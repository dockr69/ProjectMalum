#pragma once
/* A scripted ADSP for the host scenarios of q8b_adsp_link and q8b_dp_play: synthetic SMEM, the two registers, and
 * the DSP's end of GLINK. Included once per test program. */
#include <cstdio>
#include <cstring>

#include "q8b_adsp_link.hpp"

using namespace malum::q8b_adsp_link;

namespace {

int g_fail;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                                                   \
            ++g_fail;                                                                                                  \
        }                                                                                                              \
    } while (0)

/* ---- SMEM: table in the last 4 KiB, one partition shared by apps (0) and `remote` ---- */
constexpr uint32_t kSmemBytes = 0x10000, kPartAt = 0x1000, kPartBytes = 0xa000;
alignas(8) uint8_t g_smem[kSmemBytes];

void put32(uint32_t at, uint32_t v) { std::memcpy(g_smem + at, &v, 4); }

void smem_build(uint16_t remote = kAdspPid) {
    std::memset(g_smem, 0, sizeof(g_smem));
    const uint32_t toc = kSmemBytes - 0x1000, hosts = 0u | uint32_t{remote} << 16;
    put32(toc, 0x434f5424u);  // "$TOC"
    put32(toc + 4, 1);
    put32(toc + 8, 1);
    put32(toc + 32, kPartAt);
    put32(toc + 36, kPartBytes);
    put32(toc + 44, hosts);
    put32(toc + 48, 64);
    put32(kPartAt, 0x54525024u);  // "$PRT"
    put32(kPartAt + 4, hosts);
    put32(kPartAt + 8, kPartBytes);
    put32(kPartAt + 12, 32);
    put32(kPartAt + 16, kPartBytes);
}

/* ---- the two registers ---- */
struct Regs {
    uint32_t mutex = 0, other_owner = 0, ipcc = 0, ipcc_writes = 0, delays = 0;
};
uint32_t rd32(void *ctx, Reg r) {
    auto *g = static_cast<Regs *>(ctx);
    if (r == Reg::kMutex) return g->other_owner ? g->other_owner : g->mutex;
    return g->ipcc;
}
void wr32(void *ctx, Reg r, uint32_t v) {
    auto *g = static_cast<Regs *>(ctx);
    if (r == Reg::kMutex) {
        if (!g->other_owner) g->mutex = v;
    } else {
        g->ipcc = v;
        ++g->ipcc_writes;
    }
}
void delay(void *ctx, uint32_t) { ++static_cast<Regs *>(ctx)->delays; }

Hw hw_for(Regs &r) { return Hw{g_smem, kSmemBytes, &r, rd32, wr32, delay}; }

/* ---- the scripted ADSP ---- */
struct Adsp {
    QcomGlink g{};
    QcomGlinkChannel *ch = nullptr;
    uint8_t storage[8 * 512]{};
    const uint32_t *statuses = nullptr;  // SPF_STATE answers in order; past the end: no answer
    uint32_t count = 0, next = 0, queries = 0;
    uint8_t pending[GPR_MAX_PACKET]{};
    uint32_t pending_len = 0;
    int up = 0;
    /* Packets other than the readiness question, if a scenario takes them. */
    void (*packet)(const uint8_t *data, uint32_t length) = nullptr;
};

void adsp_state(void *ctx, QcomGlinkChannel *, int up) { static_cast<Adsp *>(ctx)->up = up; }

void adsp_receive(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    auto *a = static_cast<Adsp *>(ctx);
    GprPacket q;
    if (gpr_decode(data, length, &q) != GprOk) return;
    if (q.opcode != GPR_OP_APM_GET_SPF_STATE) {
        if (a->packet) a->packet(data, length);
        return;
    }
    ++a->queries;
    if (a->next >= a->count) return;  // silent DSP
    const uint32_t status = a->statuses[a->next++];
    GprPacket r{};
    r.version = GPR_VERSION;
    r.header_bytes = GPR_HEADER_BYTES;
    r.dst_domain = q.src_domain;
    r.src_domain = q.dst_domain;
    r.src_port = q.dst_port;
    r.dst_port = q.src_port;
    r.token = q.token;
    r.opcode = GPR_OP_APM_SPF_STATE;
    a->pending_len = gpr_encode(a->pending, sizeof(a->pending), &r, &status, 4);
}

/* The DSP makes its FIFO (item 480) and opens adsp_apps on the descriptor apps made. */
void adsp_boot(Adsp &a, Regs &) {
    QcomSmem m{g_smem, kSmemBytes};
    QcomSmemPartition p;
    CHECK(qcom_smem_partition(&m, kAdspPid, QCOM_SMEM_HOST_APPS, &p) == QcomSmemOk);
    CHECK(qcom_smem_alloc(&m, &p, kItemRx, 0x2000) == QcomSmemOk);
    uint32_t d_at = 0, d_len = 0, tx_at = 0, tx_len = 0, rx_at = 0, rx_len = 0;
    CHECK(qcom_smem_find(&m, &p, kItemDesc, &d_at, &d_len) == QcomSmemOk);
    CHECK(qcom_smem_find(&m, &p, kItemRx, &tx_at, &tx_len) == QcomSmemOk);
    CHECK(qcom_smem_find(&m, &p, kItemTx, &rx_at, &rx_len) == QcomSmemOk);
    auto *d = reinterpret_cast<volatile uint32_t *>(g_smem + d_at);
    const QcomGlinkFifo txf{&d[3], &d[2], g_smem + tx_at, tx_len, 0};
    const QcomGlinkFifo rxf{&d[1], &d[0], g_smem + rx_at, rx_len, 0};
    qcom_glink_init(&a.g, txf, rxf, nullptr, nullptr);
    static constexpr QcomGlinkClient kClient{adsp_state, adsp_receive};
    a.ch = qcom_glink_channel(&a.g, "adsp_apps", 512, 8, a.storage, &kClient, &a, 1);
    CHECK(a.ch != nullptr);
}

void adsp_step(Adsp &a) {
    qcom_glink_poll(&a.g);
    if (a.pending_len && qcom_glink_send(&a.g, a.ch, a.pending, a.pending_len) == QcomGlinkOk) a.pending_len = 0;
}

Link g_link;  // big: keep it off the stack
uint8_t g_intents[kIntentBytesTotal];

Hw hw_and_buffers(Regs &r) {
    g_link = Link{};
    g_link.intents = g_intents;
    return hw_for(r);
}

Stage pump(Link &l, Adsp *a, int rounds) {
    Stage s = l.stage;
    for (int i = 0; i < rounds && !finished(s); ++i) {
        s = poll(l);
        if (a) adsp_step(*a);
    }
    return s;
}

} // namespace
