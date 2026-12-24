/* Host scenarios for malum-kext/q8b_adsp_link against a scripted ADSP: the ADSP side runs the same GLINK code on
 * the same synthetic SMEM, the way the DSP's own GLINK sees it (its TX is item 480, its RX our item 479).
 * Usage: q8b_adsp_link <scenario>; prints "<scenario> PASS" or FAIL lines. */
#include <cstdio>
#include <cstring>

#include "q8b_adsp_script.hpp"

namespace {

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

/* The DSP's outbound SMP2P item as a booted DSP leaves it before the apps side exists: header, no entry. */
uint32_t dsp_smp2p(uint8_t version, uint32_t features) {
    QcomSmem m{g_smem, kSmemBytes};
    QcomSmemPartition p;
    uint32_t at = 0, len = 0;
    CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, kAdspPid, &p) == QcomSmemOk);
    CHECK(qcom_smem_alloc(&m, &p, 443, 340) == QcomSmemOk);
    CHECK(qcom_smem_find(&m, &p, 443, &at, &len) == QcomSmemOk);
    put32(at, 0x504d5324u);
    put32(at + 4, version | features << 8);
    put32(at + 8, kAdspPid);  // local = ADSP, remote = apps
    put32(at + 12, 16);
    return at;
}

uint32_t get32(uint32_t at) {
    uint32_t v;
    std::memcpy(&v, g_smem + at, 4);
    return v;
}

void answers_smp2p() {
    for (uint32_t version = 1; version <= 2; ++version) {
        for (uint32_t features = 0; features <= 1; ++features) {
            smem_build();
            dsp_smp2p(static_cast<uint8_t>(version), features);
            Regs r;
            CHECK(smp2p_open(g_link, hw_for(r)) == Smp2p::kSent);
            CHECK(r.mutex == 0 && r.ipcc_writes == 1 && r.ipcc == kSmp2pDoorbell);
            QcomSmem m{g_smem, kSmemBytes};
            QcomSmemPartition p;
            uint32_t at = 0, len = 0;
            CHECK(qcom_smem_partition(&m, QCOM_SMEM_HOST_APPS, kAdspPid, &p) == QcomSmemOk);
            CHECK(qcom_smem_find(&m, &p, 429, &at, &len) == QcomSmemOk && len == 340);
            CHECK(get32(at) == 0x504d5324u && get32(at + 4) == (version | features << 8));
            CHECK(get32(at + 8) == uint32_t{kAdspPid} << 16);  // local = apps, remote = ADSP
            CHECK(get32(at + 12) == (16u | 1u << 16) && get32(at + 16) == 0);
            CHECK(!std::memcmp(g_smem + at + 20, "master-kernel", 14) && get32(at + 36) == 0);
        }
    }
    if (!g_fail) std::puts("answers_smp2p PASS");
}

/* Without a DSP item that says it is there, nothing is written and no register is touched. */
void smp2p_needs_the_dsp_item() {
    static uint8_t before[kSmemBytes];
    auto untouched = [](Smp2p want) {
        std::memcpy(before, g_smem, kSmemBytes);
        Regs r;
        r.mutex = 7;
        CHECK(smp2p_open(g_link, hw_for(r)) == want);
        CHECK(r.mutex == 7 && r.ipcc_writes == 0 && !std::memcmp(before, g_smem, kSmemBytes));
    };
    smem_build(5);
    untouched(Smp2p::kNoPartition);
    smem_build();
    untouched(Smp2p::kNoDspItem);
    dsp_smp2p(0, 0);
    untouched(Smp2p::kBadDspItem);
    smem_build();
    dsp_smp2p(3, 0);
    untouched(Smp2p::kBadDspItem);
    smem_build();
    put32(dsp_smp2p(1, 1) + 8, 5);  // another edge's pids
    untouched(Smp2p::kBadDspItem);
    smem_build();
    dsp_smp2p(1, 1);
    Regs held;
    held.other_owner = 2;
    CHECK(smp2p_open(g_link, hw_for(held)) == Smp2p::kMutexBusy && held.ipcc_writes == 0);
    if (!g_fail) std::puts("smp2p_needs_the_dsp_item PASS");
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
    else if (!std::strcmp(s, "answers_smp2p")) answers_smp2p();
    else if (!std::strcmp(s, "smp2p_needs_the_dsp_item")) smp2p_needs_the_dsp_item();
    else return 2;
    return g_fail ? 1 : 0;
}
