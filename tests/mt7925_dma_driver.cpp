/* A fake MT7925: BAR registers, DMA memory at a bus address, rings the card side walks and an MCU that answers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "../malum-kext/mt7925_mcu.hpp"

using namespace malum::mt7925;

#define CHECK(x)                                                                                                       \
    do {                                                                                                               \
        if (!(x)) {                                                                                                    \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #x);                                             \
            exit(1);                                                                                                   \
        }                                                                                                              \
    } while (0)

namespace {

constexpr uint64_t kPa = 0xc8600000ull;

struct Fake {
    std::map<uint32_t, uint32_t> reg;
    std::vector<uint32_t> mem = std::vector<uint32_t>(kPoolBytes / 4, 0xdeadbeefu);
    uint64_t slept = 0;
    /* faults */
    bool dead = false, mute = false, no_init_done = false, never_ready = false, stuck_busy = false,
         drop_ring = false, stray_event = false;
    uint8_t sem_answer = kSemGranted, finish_status = 0;
    /* what the MCU saw */
    std::vector<uint8_t> downloaded;
    std::vector<std::string> log;
    uint32_t dl_addr = 0, dl_len = 0, dl_got = 0;
    bool sem_held = false, started = false;
    uint32_t start_option = 0, start_addr = 0;

    uint32_t get(uint32_t off) { return reg.count(off) ? reg[off] : 0; }
    uint8_t *at(uint64_t pa, uint32_t n) {
        CHECK(pa >= kPa && pa + n <= kPa + mem.size() * 4);
        return reinterpret_cast<uint8_t *>(mem.data()) + (pa - kPa);
    }
    uint32_t *desc(uint32_t ring_regs, uint32_t i) {
        return reinterpret_cast<uint32_t *>(at(get(ring_regs) + i * 16, 16));
    }

    void event(uint8_t seq, const std::vector<uint8_t> &payload, uint32_t head = kEventHeader) {
        const uint32_t regs = kRxRingBase + kRxqMcu * kRingStride;
        const uint32_t dma = get(regs + 12), cpu = get(regs + 8);
        CHECK(dma != cpu);
        uint32_t *d = desc(regs, dma);
        CHECK(!(d[1] & kCtrlDmaDone));
        std::vector<uint8_t> e(head, 0);
        e.insert(e.end(), payload.begin(), payload.end());
        if (e.size() > 37) e[37] = seq;
        const uint32_t n = static_cast<uint32_t>(e.size());
        CHECK(n <= ctrl_get_len0(d[1]));
        memcpy(at(d[0], n), e.data(), n);
        d[1] = kCtrlDmaDone | kCtrlLastSec0 | ctrl_len0(n);
        reg[regs + 12] = (dma + 1) % get(regs + 4);
    }

    static uint32_t le32(const uint8_t *p) {
        return uint32_t(p[3]) << 24 | uint32_t(p[2]) << 16 | uint32_t(p[1]) << 8 | p[0];
    }

    void mcu_command(const std::vector<uint8_t> &m) {
        CHECK(m.size() >= kUniHeader);
        const uint32_t txd0 = le32(&m[0]), txd1 = le32(&m[4]);
        CHECK((txd0 & 0xffffu) == m.size() && ((txd0 >> 23) & 3u) == 2u && (txd0 >> 25) == 0x20u);
        CHECK(((txd1 >> 14) & 3u) == 1u);
        CHECK(uint32_t(m[32] | m[33] << 8) == m.size() - 32 && m[37] == 0xa0);
        if (mute) return;
        if (m[36] != kCmdTargetAddress && m[36] != kCmdFwStart && m[36] != kCmdPatchStart &&
            m[36] != kCmdPatchFinish && m[36] != kCmdPatchSem) { /* uni: cid is 16 bits, seq at 39 */
            CHECK((m[34] | m[35] << 8) == kUniChipConfig && m[43] == 0x6);
            CHECK(m.size() == kUniHeader + 8 && (m[52] | m[53] << 8) == kUniNicCapability && m[54] == 4);
            log.push_back("capability");
            std::vector<uint8_t> p = {3, 0, 0, 0};
            const uint8_t mac[] = {7, 0, 10, 0, 0x00, 0x0c, 0x43, 0x11, 0x22, 0x33};
            const uint8_t phy[] = {8, 0, 17, 0, 1, 1, 1, 4, 2, 0, 1, 1, 1, 1, 0, 1, 1};
            const uint8_t six[] = {0x18, 0, 5, 0, 1};
            p.insert(p.end(), mac, mac + sizeof(mac));
            p.insert(p.end(), phy, phy + sizeof(phy));
            p.insert(p.end(), six, six + sizeof(six));
            event(m[39], p);
            return;
        }
        CHECK(m.size() >= kCmdHeader && (m[34] | m[35] << 8) == 0x8000 && m[38] == 3 && m[42] == 0);
        const uint8_t cid = m[36], seq = m[39];
        const uint8_t *pl = m.data() + kCmdHeader;
        const size_t n = m.size() - kCmdHeader;
        if (stray_event) event(static_cast<uint8_t>((seq + 5) & 0xf), {9, 9, 9, 9});
        if (cid == kCmdPatchSem) {
            CHECK(n == 4);
            const bool release = le32(pl) == kSemRelease;
            const uint8_t answer = release ? kSemReleased : sem_answer;
            sem_held = !release && answer == kSemGranted;
            log.push_back(release ? "release" : "get");
            event(seq, {answer, 0, 0, 0}, kEventHeader - 4);
        } else if (cid == kCmdPatchStart || cid == kCmdTargetAddress) {
            CHECK(n == 12);
            dl_addr = le32(pl), dl_len = le32(pl + 4), dl_got = 0;
            CHECK((cid == kCmdPatchStart) == (dl_addr == kPatchStartAddr0 || dl_addr == kPatchStartAddr1));
            char line[64];
            snprintf(line, sizeof(line), "start %x %u %x", dl_addr, dl_len, le32(pl + 8));
            log.push_back(line);
            event(seq, {0, 0, 0, 0});
        } else if (cid == kCmdPatchFinish) {
            CHECK(sem_held && n == 4 && dl_got == dl_len);
            log.push_back("finish");
            event(seq, {finish_status, 0, 0, 0}, kEventHeader - 4);
        } else {
            CHECK(n == 8 && dl_got == dl_len);
            start_option = le32(pl), start_addr = le32(pl + 4), started = true;
            log.push_back("fw_start");
            if (!never_ready) reg[0xe00f0] |= kFwReady;
            event(seq, {0, 0, 0, 0});
        }
    }

    void walk_tx(uint32_t q) {
        const uint32_t regs = kTxRingBase + q * kRingStride;
        if (!(get(kGloCfg) & kTxDmaEn) || mute) return;
        while (get(regs + 12) != get(regs + 8)) {
            const uint32_t i = get(regs + 12);
            uint32_t *d = desc(regs, i);
            CHECK(!(d[1] & kCtrlDmaDone) && (d[1] & kCtrlLastSec0) && !d[2] && !d[3]);
            const uint32_t n = ctrl_get_len0(d[1]);
            const uint8_t *p = at(d[0], n);
            std::vector<uint8_t> m(p, p + n);
            d[1] |= kCtrlDmaDone;
            reg[regs + 12] = (i + 1) % get(regs + 4);
            if (q == kTxqFwdl) {
                CHECK(n <= kFwdlChunk && dl_got + n <= dl_len);
                downloaded.insert(downloaded.end(), m.begin(), m.end());
                dl_got += n;
            } else {
                CHECK(q == kTxqMcuWm);
                mcu_command(m);
            }
        }
    }
};

uint32_t rd(void *ctx, uint32_t off) {
    Fake &f = *static_cast<Fake *>(ctx);
    if (f.dead) return 0xffffffffu;
    if (off == kGloCfg && f.stuck_busy) return f.get(off) | kTxDmaBusy;
    return f.get(off);
}

void wr(void *ctx, uint32_t off, uint32_t v) {
    Fake &f = *static_cast<Fake *>(ctx);
    if (off == 0xf0140) { /* INIT_DONE is the card's: it goes with the reset and comes back after it */
        const bool rising = (v & kWfsysResetB) && !(f.get(off) & kWfsysResetB);
        v = (v & ~kWfsysInitDone) | (rising && !f.no_init_done ? kWfsysInitDone : (v & kWfsysResetB) ? f.get(off) & kWfsysInitDone : 0);
    }
    if (off == kRstDtxPtr || off == kRstDrxPtr) {
        const uint32_t base = off == kRstDtxPtr ? kTxRingBase : kRxRingBase;
        for (uint32_t q = 0; q < 17; ++q) f.reg[base + q * kRingStride + 12] = 0;
        return;
    }
    if (off == kGloCfg) v &= ~(kTxDmaBusy | kRxDmaBusy); /* read only */
    if (f.drop_ring && off == kTxRingBase + kTxqFwdl * kRingStride) return;
    f.reg[off] = v;
    for (uint32_t q : {kTxqMcuWm, kTxqFwdl})
        if (off == kTxRingBase + q * kRingStride + 8) f.walk_tx(q);
}

void sleep_us(void *ctx, uint32_t us) { static_cast<Fake *>(ctx)->slept += us; }

Dev make(Fake &f) {
    Dev d{};
    d.io = {&f, rd, wr, sleep_us, nullptr, 0x200000};
    d.pool = {f.mem.data(), kPa, kPoolBytes};
    f.reg[0xf0140] = kWfsysResetB | kWfsysInitDone;
    return d;
}

std::vector<uint8_t> load(const char *path) {
    FILE *fp = fopen(path, "rb");
    CHECK(fp);
    std::vector<uint8_t> v;
    uint8_t buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), fp)) != 0;) v.insert(v.end(), buf, buf + n);
    fclose(fp);
    return v;
}

void be(std::vector<uint8_t> &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(x >> (24 - 8 * i));
}
void le(std::vector<uint8_t> &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(x >> (8 * i));
}

std::vector<uint8_t> patch_file() { /* two sections as the real file: 0x900000 and 0xe0002800, both plain-scrambled */
    std::vector<uint8_t> v(96 + 2 * 64 + 5000 + 9001);
    memcpy(v.data(), "20260101000000a", 15);
    memcpy(v.data() + 16, "ALPS", 4);
    be(v, 44, 2);
    const uint32_t addr[] = {kPatchStartAddr0, kPatchStartAddr1}, len[] = {5000, 9001};
    uint32_t offs = 96 + 2 * 64;
    for (int i = 0; i < 2; ++i) {
        const size_t e = 96 + i * 64;
        be(v, e, 0x30002), be(v, e + 4, offs), be(v, e + 8, len[i]);
        be(v, e + 12, addr[i]), be(v, e + 16, len[i]), be(v, e + 20, 0x01000000u);
        for (uint32_t k = 0; k < len[i]; ++k) v[offs + k] = static_cast<uint8_t>(i * 7 + k);
        offs += len[i];
    }
    return v;
}

std::vector<uint8_t> ram_file() { /* an encrypted region, the start region (override) and a CLC table */
    const uint32_t len[] = {8200, 100, 64}, addr[] = {0x90d000, 0x2212800, 0};
    const uint8_t feature[] = {0x01, 0x21, 0x40};
    std::vector<uint8_t> v(8200 + 100 + 64 + 3 * 40 + 36);
    for (size_t k = 0; k < 8364; ++k) v[k] = static_cast<uint8_t>(k * 3);
    for (int i = 0; i < 3; ++i) {
        const size_t e = 8364 + i * 40;
        le(v, e + 16, addr[i]), le(v, e + 20, len[i]);
        v[e + 24] = feature[i];
        v[e + 25] = i == 2 ? kRegionClc : 0;
    }
    v[v.size() - 36] = 0x18;
    v[v.size() - 36 + 2] = 3;
    return v;
}

void started(Fake &f, Dev &d) {
    CHECK(wfsys_reset(d.io) == Err::kOk);
    CHECK(dma_start(d) == Err::kOk);
    (void)f;
}

} // namespace

int main(int argc, char **argv) {
    const std::string s = argc > 1 ? argv[1] : "";
    Fake f;
    Dev d = make(f);

    if (s == "reset") {
        CHECK(wfsys_reset(d.io) == Err::kOk);
        CHECK(f.slept >= 50000 && (f.get(0xf0140) & (kWfsysResetB | kWfsysInitDone)) == (kWfsysResetB | kWfsysInitDone));
        Fake g;
        Dev e = make(g);
        g.no_init_done = true;
        CHECK(wfsys_reset(e.io) == Err::kResetTimeout);
        g.dead = true;
        CHECK(wfsys_reset(e.io) == Err::kNoDevice);
    } else if (s == "rings") {
        f.reg[kHostIntEna] = 0xffffffffu;
        f.reg[kGloCfg] = kTxDmaEn | kRxDmaEn;
        started(f, d);
        CHECK(f.get(kHostIntEna) == 0);
        CHECK((f.get(kGloCfg) & (kTxDmaEn | kRxDmaEn)) == (kTxDmaEn | kRxDmaEn));
        CHECK(f.get(kDummyCr) & kNeedReinit);
        CHECK(f.get(kDmashdlControl) & kDmashdlBypass);
        CHECK(f.get(kPcieMacPm) & kL0sDisable);
        for (const Ring *r : {&d.wm, &d.fwdl, &d.data_tx, &d.rx_mcu, &d.rx_data}) {
            const bool rx = r == &d.rx_mcu || r == &d.rx_data;
            CHECK(f.get(r->regs) == kPa + r->desc && f.get(r->regs + 4) == r->entries);
            CHECK(f.get(r->regs + 8) == (rx ? r->entries - 1 : 0));
            for (uint32_t i = 0; i < r->entries; ++i) {
                const uint32_t *w = f.desc(r->regs, i);
                if (rx)
                    CHECK(w[0] == kPa + r->bufs + i * kRxBufBytes && w[1] == ctrl_len0(kRxBufBytes));
                else
                    CHECK(w[1] == kCtrlDmaDone);
            }
            CHECK(r->bufs + r->entries * r->buf_bytes <= kPoolBytes);
        }
        CHECK(dma_stop(d.io) == Err::kOk && !(f.get(kGloCfg) & (kTxDmaEn | kRxDmaEn)));
    } else if (s == "rings_refused") {
        d.pool.pa = 0x100000000ull;
        CHECK(dma_start(d) == Err::kBadPool);
        d.pool = {f.mem.data(), 0xfffff000ull, kPoolBytes};
        CHECK(dma_start(d) == Err::kBadPool);
        d.pool = {f.mem.data(), kPa + 4, kPoolBytes};
        CHECK(dma_start(d) == Err::kBadPool);
        d.pool = {f.mem.data(), kPa, kPoolBytes - 4096};
        CHECK(dma_start(d) == Err::kBadPool);
        CHECK(f.reg.size() == 1); /* nothing written */
        d = make(f);
        f.stuck_busy = true;
        CHECK(dma_start(d) == Err::kDmaBusy);
        f.stuck_busy = false;
        f.drop_ring = true;
        CHECK(dma_start(d) == Err::kRingRefused);
        CHECK(!(f.get(kGloCfg) & kTxDmaEn));
        f.dead = true;
        CHECK(dma_start(d) == Err::kNoDevice);
    } else if (s == "semaphore") {
        started(f, d);
        uint8_t status = 0;
        f.stray_event = true;
        for (int i = 0; i < 40; ++i) { /* more than the rings hold: indices wrap */
            CHECK(patch_semaphore(d, kSemGet, status) == Err::kOk && status == kSemGranted);
            CHECK(patch_semaphore(d, kSemRelease, status) == Err::kOk && status == kSemReleased);
        }
    } else if (s == "mcu_silent") {
        started(f, d);
        uint8_t status = 0;
        f.mute = true;
        const uint64_t before = f.slept;
        CHECK(patch_semaphore(d, kSemGet, status) == Err::kTxTimeout);
        CHECK(f.slept - before >= 100000 && f.slept - before < 10000000);
        Fake g;
        Dev e = make(g);
        started(g, e);
        e.seq = 0;
        uint8_t ev[64];
        uint32_t len = 0;
        CHECK(ring_receive(e, e.rx_mcu, ev, sizeof(ev), len, 1000) == Err::kEventTimeout);
        g.event(1, {}, 20); /* a runt, then the command's answer is not there */
        CHECK(command(e, kCmdPatchSem, "\1\0\0\0", 4, ev, sizeof(ev), len) == Err::kOk && len > 40);
    } else if (s == "download") {
        const bool real = getenv("MT7925_FW") != nullptr;
        const std::string dir = real ? getenv("MT7925_FW") : "";
        const auto patch = real ? load((dir + "/WIFI_MT7925_PATCH_MCU_1_1_hdr.bin").c_str()) : patch_file();
        const auto ram = real ? load((dir + "/WIFI_RAM_CODE_MT7925_1_1.bin").c_str()) : ram_file();
        started(f, d);
        CHECK(load_patch(d, patch.data(), patch.size()) == Err::kOk);
        CHECK(!f.sem_held && f.log.front() == "get" && f.log.back() == "release");
        Patch p;
        CHECK(parse_patch(patch.data(), patch.size(), p) == Err::kOk);
        std::vector<uint8_t> want;
        for (uint32_t i = 0; i < p.sections; ++i)
            want.insert(want.end(), patch.begin() + p.section[i].offset,
                        patch.begin() + p.section[i].offset + p.section[i].len);
        CHECK(f.downloaded == want);
        for (const std::string &line : f.log) puts(line.c_str());
        f.log.clear(), f.downloaded.clear(), want.clear();
        CHECK(load_ram(d, ram.data(), ram.size()) == Err::kOk);
        Ram r;
        CHECK(parse_ram(ram.data(), ram.size(), r) == Err::kOk);
        for (uint32_t i = 0; i < r.regions; ++i)
            if (!(r.region[i].feature_set & kRegionNotDownloaded))
                want.insert(want.end(), ram.begin() + r.region[i].offset,
                            ram.begin() + r.region[i].offset + r.region[i].len);
        CHECK(f.downloaded == want && f.started);
        for (const std::string &line : f.log) puts(line.c_str());
        printf("option %x addr %x\n", f.start_option, f.start_addr);
        Capability c;
        CHECK(read_capability(d, c) == Err::kOk);
        CHECK(c.has_mac && c.mac[1] == 0x0c && c.mac[5] == 0x33);
        CHECK(c.has_phy && c.nss == 2 && c.has_5ghz == 1 && c.max_bw == 4 && c.eht == 1 && c.has_6ghz == 1);
    } else if (s == "download_errors") {
        const auto patch = patch_file();
        const auto ram = ram_file();
        started(f, d);
        f.sem_answer = kSemIsDownloaded;
        CHECK(load_patch(d, patch.data(), patch.size()) == Err::kOk && f.downloaded.empty() && f.log.size() == 1);
        f.sem_answer = 0;
        CHECK(load_patch(d, patch.data(), patch.size()) == Err::kPatchSemaphore && f.downloaded.empty());
        f.sem_answer = kSemGranted;
        f.finish_status = 1;
        CHECK(load_patch(d, patch.data(), patch.size()) == Err::kPatchRefused && !f.sem_held);
        CHECK(load_patch(d, patch.data(), 100) == Err::kPatchShort);
        CHECK(load_ram(d, ram.data(), 20) == Err::kRamShort);
        f.never_ready = true;
        CHECK(load_ram(d, ram.data(), ram.size()) == Err::kNotReady);
    } else if (s == "modes") {
        CHECK(patch_mode(0xffffffffu) == 0x80000000u && patch_mode(0) == 0x80000000u);
        CHECK(patch_mode(0x01000002u) == (0x80000000u | 1u | (2u << 1) | 8u));
        CHECK(patch_mode(0x02000000u) == (0x80000000u | 1u | 0x40u | 8u));
        CHECK(ram_mode(0x01) == (0x80000000u | 1u | 8u));
        CHECK(ram_mode(0x13) == (0x80000000u | 1u | 8u | (1u << 1) | 0x40u));
        CHECK(ram_mode(0x20) == 0x80000000u);
    } else {
        fprintf(stderr, "unknown scenario\n");
        return 2;
    }
    puts("OK");
    return 0;
}
