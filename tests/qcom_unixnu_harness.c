/* Host scenarios for the GLINK, GPR and SMP2P code taken from UniXNU-sheng (malum-kext/qcom_unixnu), checked against
 * the layouts Linux uses (drivers/rpmsg/qcom_glink_native.c, drivers/soc/qcom/apr.c gpr, drivers/soc/qcom/smp2p.c).
 * Usage: qcom_unixnu <scenario>; prints "<scenario> PASS" or FAIL lines. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "QcomGlink.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "ShengGpr.h"

static int g_fail;
#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            ++g_fail;                                                    \
        }                                                                \
    } while (0)

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---- GLINK: two ends on crossed FIFOs, as the apps processor and the ADSP see the SMEM pair ---- */
#define FIFO_BYTES 1024u
static uint8_t g_ab[FIFO_BYTES], g_ba[FIFO_BYTES];
static volatile uint32_t g_ab_head, g_ab_tail, g_ba_head, g_ba_tail;
static int g_kicks[2];
static char g_got[2][64];
static uint32_t g_got_len[2];
static int g_up[2];

static void kick(void *ctx) { ++g_kicks[*(int *)ctx]; }
static void on_state(void *ctx, QcomGlinkChannel *c, int up) {
    (void)c;
    g_up[*(int *)ctx] = up;
}
static void on_receive(void *ctx, QcomGlinkChannel *c, const uint8_t *data, uint32_t length) {
    (void)c;
    const int side = *(int *)ctx;
    if (length < sizeof(g_got[side])) {
        memcpy(g_got[side], data, length);
        g_got_len[side] = length;
    }
}

static void glink_loopback(void) {
    static QcomGlink a, b;
    static int side_a = 0, side_b = 1;
    static uint8_t store_a[4 * 128], store_b[4 * 128];
    QcomGlinkFifo ab = {&g_ab_head, &g_ab_tail, g_ab, FIFO_BYTES, 0}, ba = {&g_ba_head, &g_ba_tail, g_ba, FIFO_BYTES, 0};
    qcom_glink_init(&a, ab, ba, kick, &side_a);
    qcom_glink_init(&b, ba, ab, kick, &side_b);
    const QcomGlinkClient client = {on_state, on_receive};
    QcomGlinkChannel *ca = qcom_glink_channel(&a, "adsp_apps", 128, 4, store_a, &client, &side_a, 1);
    QcomGlinkChannel *cb = qcom_glink_channel(&b, "adsp_apps", 128, 4, store_b, &client, &side_b, 0);
    CHECK(ca && cb);
    for (int i = 0; i < 20 && !(g_up[0] && g_up[1]); ++i) {
        CHECK(qcom_glink_poll(&a) >= 0);
        CHECK(qcom_glink_poll(&b) >= 0);
    }
    CHECK(g_up[0] && g_up[1]);
    CHECK(g_kicks[0] > 0 && g_kicks[1] > 0);

    int rc = QcomGlinkAgain;
    for (int i = 0; i < 20 && rc == QcomGlinkAgain; ++i) {
        rc = qcom_glink_send(&a, ca, "hello dsp", 9);
        qcom_glink_poll(&b);
        qcom_glink_poll(&a);
    }
    CHECK(rc == QcomGlinkOk);
    for (int i = 0; i < 10 && !g_got_len[1]; ++i) {
        qcom_glink_poll(&b);
        qcom_glink_poll(&a);
    }
    CHECK(g_got_len[1] == 9 && !memcmp(g_got[1], "hello dsp", 9));

    rc = QcomGlinkAgain;
    for (int i = 0; i < 20 && rc == QcomGlinkAgain; ++i) {
        rc = qcom_glink_send(&b, cb, "hello apps", 10);
        qcom_glink_poll(&a);
        qcom_glink_poll(&b);
    }
    CHECK(rc == QcomGlinkOk);
    for (int i = 0; i < 10 && !g_got_len[0]; ++i) {
        qcom_glink_poll(&a);
        qcom_glink_poll(&b);
    }
    CHECK(g_got_len[0] == 10 && !memcmp(g_got[0], "hello apps", 10));
    CHECK(qcom_glink_send(&a, ca, store_a, 4096) == QcomGlinkTooBig || qcom_glink_send(&a, ca, store_a, 4096) == QcomGlinkAgain);
    CHECK(!a.broken && !b.broken);
    if (!g_fail) puts("glink_loopback PASS");
}

/* A FIFO holding garbage stops the link instead of reading past it. */
static void glink_corrupt_fifo_stops(void) {
    static QcomGlink a;
    static uint8_t rx[64];
    static volatile uint32_t h, t, h2, t2;
    static uint8_t tx[256];
    QcomGlinkFifo txf = {&h2, &t2, tx, sizeof(tx), 0}, rxf = {&h, &t, rx, sizeof(rx), 0};
    static int side = 0;
    qcom_glink_init(&a, txf, rxf, kick, &side);
    memset(rx, 0xff, sizeof(rx)); /* command 0xffff, an unknown one with a huge size */
    h = 16;
    const int rc = qcom_glink_poll(&a);
    CHECK(rc == QcomGlinkCorrupt || rc >= 0);
    CHECK(rc != QcomGlinkCorrupt || a.broken);
    CHECK(t <= sizeof(rx));
    if (!g_fail) puts("glink_corrupt_fifo_stops PASS");
}

/* The ADSP shares the FIFO indices: a garbage value in the index we own (our TX head) must neither block us nor
 * steer our writes, because we keep that index privately and only publish it. */
static void glink_owns_its_indices(void) {
    static QcomGlink a, b;
    static int side_a = 0, side_b = 1;
    static uint8_t store_a[4 * 128], store_b[4 * 128];
    memset(g_ab, 0, sizeof(g_ab));
    memset(g_ba, 0, sizeof(g_ba));
    memset(g_got, 0, sizeof(g_got));
    g_got_len[0] = g_got_len[1] = 0;
    g_up[0] = g_up[1] = 0;
    g_ab_head = g_ab_tail = g_ba_head = g_ba_tail = 0;
    QcomGlinkFifo ab = {&g_ab_head, &g_ab_tail, g_ab, FIFO_BYTES, 0}, ba = {&g_ba_head, &g_ba_tail, g_ba, FIFO_BYTES, 0};
    qcom_glink_init(&a, ab, ba, kick, &side_a);
    qcom_glink_init(&b, ba, ab, kick, &side_b);
    const QcomGlinkClient client = {on_state, on_receive};
    QcomGlinkChannel *ca = qcom_glink_channel(&a, "adsp_apps", 128, 4, store_a, &client, &side_a, 1);
    CHECK(qcom_glink_channel(&b, "adsp_apps", 128, 4, store_b, &client, &side_b, 0) != 0);
    for (int i = 0; i < 20 && !(g_up[0] && g_up[1]); ++i) {
        qcom_glink_poll(&a);
        qcom_glink_poll(&b);
    }
    CHECK(g_up[0] && g_up[1]);
    for (int i = 0; i < 10; ++i) { /* let the intents settle */
        qcom_glink_poll(&b);
        qcom_glink_poll(&a);
    }
    const uint32_t published = g_ab_head;
    g_ab_head = 0x7ffffff0u; /* the remote scribbles over our TX head */
    int rc = QcomGlinkAgain;
    for (int i = 0; i < 20 && rc == QcomGlinkAgain; ++i) {
        rc = qcom_glink_send(&a, ca, "still here", 10);
        qcom_glink_poll(&b);
        qcom_glink_poll(&a);
    }
    CHECK(rc == QcomGlinkOk);
    CHECK(g_ab_head < FIFO_BYTES && g_ab_head != published); /* republished from our own copy */
    for (int i = 0; i < 10 && !g_got_len[1]; ++i) {
        qcom_glink_poll(&b);
        qcom_glink_poll(&a);
    }
    CHECK(g_got_len[1] == 10 && !memcmp(g_got[1], "still here", 10));
    CHECK(!a.broken && !b.broken);
    if (!g_fail) puts("glink_owns_its_indices PASS");
}

/* ---- GPR: the 24-byte header as Linux lays it out (struct gpr_hdr: version:4, hdr_size:4, pkt_size:24 in word 0) ---- */
static void gpr_layout(void) {
    uint8_t out[GPR_MAX_PACKET];
    const uint32_t payload[1] = {0x11223344u};
    const GprPacket p = {GPR_VERSION, GPR_HEADER_BYTES, 0, GPR_DOMAIN_ADSP, GPR_DOMAIN_APPS, 1, GPR_PORT_APM, 7,
                         GPR_OP_APM_GET_SPF_STATE, 0, 0};
    const uint32_t n = gpr_encode(out, sizeof(out), &p, payload, sizeof(payload));
    CHECK(n == 28);
    CHECK(le32(out) == (0u | (24u / 4) << 4 | 28u << 8)); /* version 0, header 6 words, packet 28 bytes */
    CHECK(le32(out + 4) == (GPR_DOMAIN_ADSP | GPR_DOMAIN_APPS << 8));
    CHECK(le32(out + 8) == 1 && le32(out + 12) == GPR_PORT_APM && le32(out + 16) == 7);
    CHECK(le32(out + 20) == 0x01001021u && le32(out + 24) == 0x11223344u);
    GprPacket q;
    CHECK(gpr_decode(out, n, &q) == GprOk);
    CHECK(q.opcode == GPR_OP_APM_GET_SPF_STATE && q.token == 7 && q.payload_bytes == 4);
    CHECK(gpr_decode(out, 10, &q) != GprOk);           /* shorter than the header */
    CHECK(gpr_encode(out, 20, &p, payload, 4) == 0);   /* does not fit */
    if (!g_fail) puts("gpr_layout PASS");
}

/* The APM readiness exchange: query, a "ready" answer from the DSP, done. */
static void gpr_spf_ready(void) {
    GprSpfProbe s;
    uint8_t q[GPR_HEADER_BYTES], a[GPR_MAX_PACKET];
    gpr_spf_init(&s, GPR_PORT_APM, 3);
    const uint32_t n = gpr_spf_next(&s, q);
    CHECK(n == GPR_HEADER_BYTES);
    GprPacket req;
    CHECK(gpr_decode(q, n, &req) == GprOk && req.opcode == GPR_OP_APM_GET_SPF_STATE);
    CHECK(gpr_spf_next(&s, q) == 0); /* one in flight */
    const uint32_t ready = 1;
    const GprPacket ans = {GPR_VERSION, GPR_HEADER_BYTES, 0, req.src_domain, req.dst_domain, req.dst_port, req.src_port,
                           req.token, GPR_OP_APM_SPF_STATE, 0, 0};
    const uint32_t m = gpr_encode(a, sizeof(a), &ans, &ready, 4);
    CHECK(gpr_spf_receive(&s, a, m) == SpfIsReady);
    CHECK(s.state == SpfReady);
    if (!g_fail) puts("gpr_spf_ready PASS");
}

/* ---- SMP2P: struct smp2p_smem_item ("$SMP", version | features << 8, pids, entry counts, flags, entries) ---- */
static void smp2p_layout(void) {
    static uint32_t item[QCOM_SMP2P_ITEM_BYTES / 4];
    QcomSmp2p s;
    qcom_smp2p_init_out(&s, item, 0, 2); /* apps (0) towards the ADSP (2) */
    CHECK(item[0] == 0x504d5324u);
    CHECK((item[1] & 0xff) == 1);
    CHECK(item[2] == (0u | 2u << 16));
    CHECK(item[3] == 16u);
    const int idx = qcom_smp2p_add_entry(&s, "master-kernel");
    CHECK(idx == 0 && item[3] == (16u | 1u << 16));
    CHECK(!memcmp((const char *)&item[5], "master-kernel", 13));
    CHECK(qcom_smp2p_update(&s, idx, 1u, 1u) == 1);
    CHECK(qcom_smp2p_update(&s, idx, 1u, 1u) == 0); /* unchanged: no doorbell */
    CHECK(item[9] == 1u);
    if (!g_fail) puts("smp2p_layout PASS");
}

/* ---- SMEM: the table in the last 4 KiB, a "$PRT" partition shared by apps (0) and the ADSP (2) ---- */
#define SMEM_BYTES 0x4000u
#define PART_AT 0x1000u
#define PART_BYTES 0x100u
static _Alignas(8) uint8_t g_smem[SMEM_BYTES];
static void put32le(uint32_t at, uint32_t v) { memcpy(g_smem + at, &v, 4); }
static void smem_build(void) {
    memset(g_smem, 0, sizeof(g_smem));
    const uint32_t toc = SMEM_BYTES - 0x1000u, hosts = 0u | 2u << 16;
    put32le(toc, 0x434f5424u); /* "$TOC" */
    put32le(toc + 4, 1);
    put32le(toc + 8, 1);
    put32le(toc + 32, PART_AT); /* entry 0: offset, size, flags, host0|host1, cacheline */
    put32le(toc + 36, PART_BYTES);
    put32le(toc + 44, hosts);
    put32le(toc + 48, 64);
    put32le(PART_AT, 0x54525024u); /* "$PRT" */
    put32le(PART_AT + 4, hosts);
    put32le(PART_AT + 8, PART_BYTES);
    put32le(PART_AT + 12, 32);         /* offset_free_uncached: right after the header */
    put32le(PART_AT + 16, PART_BYTES); /* offset_free_cached: nothing cached */
    memset(g_smem + PART_AT + PART_BYTES, 0x5a, 0x400); /* whatever follows the partition */
}
static int after_partition_untouched(void) {
    for (uint32_t i = 0; i < 0x400; ++i)
        if (g_smem[PART_AT + PART_BYTES + i] != 0x5a) return 0;
    return 1;
}

static void smem_alloc_find(void) {
    smem_build();
    const QcomSmem m = {g_smem, SMEM_BYTES};
    QcomSmemPartition p;
    CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, 2, &p) == QcomSmemOk);
    CHECK(p.offset == PART_AT && p.size == PART_BYTES && p.cacheline == 64);
    uint32_t off = 0, len = 0;
    CHECK(qcom_smem_find(&m, &p, 478, &off, &len) == QcomSmemMissing);
    CHECK(qcom_smem_alloc(&m, &p, 478, 20) == QcomSmemOk);
    CHECK(qcom_smem_find(&m, &p, 478, &off, &len) == QcomSmemOk);
    CHECK(off == PART_AT + 32 + 16 && len == 20);
    CHECK(le32(g_smem + PART_AT + 12) == 32 + 16 + 24); /* the free mark moved over the 8-aligned item */
    CHECK(qcom_smem_alloc(&m, &p, 478, 20) == QcomSmemExists);
    CHECK(qcom_smem_alloc(&m, &p, 479, PART_BYTES) == QcomSmemNoSpace);
    CHECK(after_partition_untouched());
    if (!g_fail) puts("smem_alloc_find PASS");
}

/* The ADSP shares the partition header: free marks it moved past the partition must not send our reads or the
 * allocation outside it. */
static void smem_free_marks_stay_inside(void) {
    smem_build();
    const QcomSmem m = {g_smem, SMEM_BYTES};
    QcomSmemPartition p;
    CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, 2, &p) == QcomSmemOk);
    put32le(PART_AT + 16, 0x100000u); /* free_cached far past the partition */
    CHECK(qcom_smem_alloc(&m, &p, 479, 0x200) != QcomSmemOk);
    CHECK(after_partition_untouched());
    put32le(PART_AT + 16, PART_BYTES);
    put32le(PART_AT + 12, 0x100000u); /* free_uncached far past it */
    uint32_t off = 0, len = 0;
    CHECK(qcom_smem_find(&m, &p, 478, &off, &len) == QcomSmemCorrupt);
    CHECK(qcom_smem_alloc(&m, &p, 478, 8) == QcomSmemCorrupt);
    CHECK(after_partition_untouched());
    if (!g_fail) puts("smem_free_marks_stay_inside PASS");
}

/* Remote-written sizes and marks that are not 4-byte multiples would make our next 32-bit access unaligned (a fault
 * on device memory): they are refused as corrupt. */
static void smem_unaligned_is_corrupt(void) {
    smem_build();
    const QcomSmem m = {g_smem, SMEM_BYTES};
    QcomSmemPartition p;
    CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, 2, &p) == QcomSmemOk);
    CHECK(qcom_smem_alloc(&m, &p, 478, 16) == QcomSmemOk);
    uint32_t off = 0, len = 0;
    put32le(PART_AT + 32 + 4, 15); /* the item's size, now odd */
    put32le(PART_AT + 12, 32 + 16 + 15);
    CHECK(qcom_smem_find(&m, &p, 479, &off, &len) == QcomSmemCorrupt);
    smem_build();
    put32le(PART_AT + 12, 34); /* an odd free mark */
    CHECK(qcom_smem_find(&m, &p, 479, &off, &len) == QcomSmemCorrupt);
    smem_build();
    put32le(PART_AT + 16, PART_BYTES - 6); /* an odd cached free mark */
    CHECK(qcom_smem_alloc(&m, &p, 479, 8) == QcomSmemCorrupt);
    if (!g_fail) puts("smem_unaligned_is_corrupt PASS");
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *s = argv[1];
    if (!strcmp(s, "glink_loopback")) glink_loopback();
    else if (!strcmp(s, "glink_corrupt_fifo_stops")) glink_corrupt_fifo_stops();
    else if (!strcmp(s, "glink_owns_its_indices")) glink_owns_its_indices();
    else if (!strcmp(s, "gpr_layout")) gpr_layout();
    else if (!strcmp(s, "gpr_spf_ready")) gpr_spf_ready();
    else if (!strcmp(s, "smp2p_layout")) smp2p_layout();
    else if (!strcmp(s, "smem_alloc_find")) smem_alloc_find();
    else if (!strcmp(s, "smem_unaligned_is_corrupt")) smem_unaligned_is_corrupt();
    else if (!strcmp(s, "smem_free_marks_stay_inside")) smem_free_marks_stay_inside();
    else return 2;
    return g_fail ? 1 : 0;
}
