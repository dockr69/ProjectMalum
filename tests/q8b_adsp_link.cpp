/* Host scenarios for malum-kext/q8b_adsp_link against a scripted ADSP: the ADSP side runs the same GLINK code on
 * the same synthetic SMEM, the way the DSP's own GLINK sees it (its TX is item 480, its RX our item 479).
 * Usage: q8b_adsp_link <scenario>; prints "<scenario> PASS" or FAIL lines. */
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
};

void adsp_state(void *ctx, QcomGlinkChannel *, int up) { static_cast<Adsp *>(ctx)->up = up; }

void adsp_receive(void *ctx, QcomGlinkChannel *, const uint8_t *data, uint32_t length) {
    auto *a = static_cast<Adsp *>(ctx);
    GprPacket q;
    if (gpr_decode(data, length, &q) != GprOk || q.opcode != GPR_OP_APM_GET_SPF_STATE) return;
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

void reaches_apm_ready() {
    smem_build();
    Regs r;
    CHECK(start(g_link, hw_and_buffers(r)) == Stage::kWaitRxFifo);
    CHECK(r.mutex == 0);  // released after each allocation
    QcomSmem m{g_smem, kSmemBytes};
    QcomSmemPartition p;
    uint32_t at = 0, len = 0;
    CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, kAdspPid, &p) == QcomSmemOk);
    CHECK(qcom_smem_find(&m, &p, kItemDesc, &at, &len) == QcomSmemOk && len == kDescBytes);
    CHECK(qcom_smem_find(&m, &p, kItemTx, &at, &len) == QcomSmemOk && len == kTxFifoBytes);
    static Adsp a;
    a = Adsp{};
    static const uint32_t ready[] = {1};
    a.statuses = ready;
    a.count = 1;
    adsp_boot(a, r);
    CHECK(pump(g_link, &a, 200) == Stage::kReady);
    CHECK(a.queries == 1);
    CHECK(r.ipcc == kDoorbell && r.ipcc_writes == g_link.doorbells && g_link.doorbells > 0);
    if (!g_fail) std::puts("reaches_apm_ready PASS");
}

void asks_again_until_ready() {
    smem_build();
    Regs r;
    start(g_link, hw_and_buffers(r));
    static Adsp a;
    a = Adsp{};
    static const uint32_t later[] = {0, 0, 1};
    a.statuses = later;
    a.count = 3;
    adsp_boot(a, r);
    CHECK(pump(g_link, &a, 300) == Stage::kReady);
    CHECK(a.queries == 3 && g_link.spf.answers == 3);
    if (!g_fail) std::puts("asks_again_until_ready PASS");
}

void gives_up_when_never_ready() {
    smem_build();
    Regs r;
    start(g_link, hw_and_buffers(r));
    static Adsp a;
    a = Adsp{};
    static uint32_t never[kApmQueries];  // all 0: not ready
    a.statuses = never;
    a.count = kApmQueries;
    adsp_boot(a, r);
    CHECK(pump(g_link, &a, 1000) == Stage::kApmGaveUp);
    CHECK(a.queries == kApmQueries);
    if (!g_fail) std::puts("gives_up_when_never_ready PASS");
}

/* A DSP that opens the channel but never answers: the owner's answer timer asks again, then gives up. */
void timer_asks_again_then_gives_up() {
    smem_build();
    Regs r;
    start(g_link, hw_and_buffers(r));
    static Adsp a;
    a = Adsp{};
    adsp_boot(a, r);
    CHECK(pump(g_link, &a, 100) == Stage::kWaitApm);
    for (uint32_t i = 0; i < 3 * kApmQueries && !finished(g_link.stage); ++i) {
        apm_timeout(g_link);
        pump(g_link, &a, 20);
    }
    CHECK(g_link.stage == Stage::kApmGaveUp);
    CHECK(a.queries == kApmQueries);
    if (!g_fail) std::puts("timer_asks_again_then_gives_up PASS");
}

void waits_for_the_adsp_fifo() {
    smem_build();
    Regs r;
    start(g_link, hw_and_buffers(r));
    CHECK(pump(g_link, nullptr, 50) == Stage::kWaitRxFifo);
    CHECK(!finished(g_link.stage));
    if (!g_fail) std::puts("waits_for_the_adsp_fifo PASS");
}

void mutex_held_elsewhere() {
    smem_build();
    Regs r;
    r.other_owner = 2;
    CHECK(start(g_link, hw_and_buffers(r)) == Stage::kMutexBusy);
    CHECK(r.delays == kMutexTries);
    QcomSmem m{g_smem, kSmemBytes};
    QcomSmemPartition p;
    uint32_t at = 0, len = 0;
    CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, kAdspPid, &p) == QcomSmemOk);
    CHECK(qcom_smem_find(&m, &p, kItemDesc, &at, &len) == QcomSmemMissing);
    if (!g_fail) std::puts("mutex_held_elsewhere PASS");
}

void no_partition_with_the_adsp() {
    smem_build(5);  // only a partition with the compute DSP
    Regs r;
    CHECK(start(g_link, hw_and_buffers(r)) == Stage::kNoPartition);
    CHECK(r.ipcc_writes == 0);
    if (!g_fail) std::puts("no_partition_with_the_adsp PASS");
}

/* Garbage in the DSP's FIFO stops the link instead of being parsed further. */
void corrupt_fifo_stops_the_link() {
    smem_build();
    Regs r;
    start(g_link, hw_and_buffers(r));
    static Adsp a;
    a = Adsp{};
    adsp_boot(a, r);
    CHECK(pump(g_link, &a, 100) == Stage::kWaitApm);
    QcomSmem m{g_smem, kSmemBytes};
    QcomSmemPartition p;
    uint32_t d_at = 0, d_len = 0, f_at = 0, f_len = 0;
    qcom_smem_partition(&m, kAdspPid, QCOM_SMEM_HOST_APPS, &p);
    qcom_smem_find(&m, &p, kItemDesc, &d_at, &d_len);
    qcom_smem_find(&m, &p, kItemRx, &f_at, &f_len);
    uint32_t head = 0;
    std::memcpy(&head, g_smem + d_at + 12, 4);
    std::memset(g_smem + f_at + head, 0xff, 16);  // command 0xffff with a huge size
    put32(d_at + 12, head + 16);
    CHECK(pump(g_link, nullptr, 5) == Stage::kLinkCorrupt);
    if (!g_fail) std::puts("corrupt_fifo_stops_the_link PASS");
}

void needs_receive_buffers() {
    smem_build();
    Regs r;
    g_link = Link{};
    CHECK(start(g_link, hw_for(r)) == Stage::kAllocFailed);
    CHECK(r.mutex == 0 && r.ipcc_writes == 0);
    if (!g_fail) std::puts("needs_receive_buffers PASS");
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *s = argv[1];
    if (!std::strcmp(s, "reaches_apm_ready")) reaches_apm_ready();
    else if (!std::strcmp(s, "asks_again_until_ready")) asks_again_until_ready();
    else if (!std::strcmp(s, "gives_up_when_never_ready")) gives_up_when_never_ready();
    else if (!std::strcmp(s, "timer_asks_again_then_gives_up")) timer_asks_again_then_gives_up();
    else if (!std::strcmp(s, "waits_for_the_adsp_fifo")) waits_for_the_adsp_fifo();
    else if (!std::strcmp(s, "mutex_held_elsewhere")) mutex_held_elsewhere();
    else if (!std::strcmp(s, "no_partition_with_the_adsp")) no_partition_with_the_adsp();
    else if (!std::strcmp(s, "corrupt_fifo_stops_the_link")) corrupt_fifo_stops_the_link();
    else if (!std::strcmp(s, "needs_receive_buffers")) needs_receive_buffers();
    else return 2;
    return g_fail ? 1 : 0;
}
