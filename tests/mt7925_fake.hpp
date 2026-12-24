#pragma once
/* A fake MT7925: BAR registers, DMA memory at a bus address, rings the card side walks and an MCU that answers. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <functional>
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
    /* uni commands other than the capability query, and the other TX rings; unset: the test fails */
    std::function<void(const std::vector<uint8_t> &)> on_uni;
    std::function<void(uint32_t, const std::vector<uint8_t> &)> on_tx;

    uint32_t get(uint32_t off) { return reg.count(off) ? reg[off] : 0; }
    uint8_t *at(uint64_t pa, uint32_t n) {
        CHECK(pa >= kPa && pa + n <= kPa + mem.size() * 4);
        return reinterpret_cast<uint8_t *>(mem.data()) + (pa - kPa);
    }
    /* a buffer into an RX ring; false when the host has not freed a descriptor */
    bool receive(uint32_t q, const std::vector<uint8_t> &e) {
        const uint32_t regs = kRxRingBase + q * kRingStride;
        const uint32_t dma = get(regs + 12), cpu = get(regs + 8);
        if (dma == cpu) return false;
        uint32_t *d = desc(regs, dma);
        CHECK(!(d[1] & kCtrlDmaDone) && e.size() <= ctrl_get_len0(d[1]));
        const uint32_t n = static_cast<uint32_t>(e.size());
        memcpy(at(d[0], n), e.data(), n);
        d[1] = kCtrlDmaDone | kCtrlLastSec0 | ctrl_len0(n);
        reg[regs + 12] = (dma + 1) % get(regs + 4);
        return true;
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
            if (on_uni && ((m[34] | m[35] << 8) != kUniChipConfig)) return on_uni(m);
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
            if (q != kTxqFwdl && q != kTxqMcuWm) {
                CHECK(on_tx);
                on_tx(q, std::vector<uint8_t>(at(d[0], 64), at(d[0], 64) + 64));
                d[1] |= kCtrlDmaDone;
                reg[regs + 12] = (i + 1) % get(regs + 4);
                continue;
            }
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
    for (uint32_t q : {kTxqBand0, kTxqMcuWm, kTxqFwdl})
        if (off == kTxRingBase + q * kRingStride + 8) f.walk_tx(q);
}

void sleep_us(void *ctx, uint32_t us) { static_cast<Fake *>(ctx)->slept += us; }

[[maybe_unused]] Dev make(Fake &f) {
    Dev d{};
    static Work work;
    d.work = &work;
    d.io = {&f, rd, wr, sleep_us, nullptr, 0x200000};
    d.pool = {f.mem.data(), kPa, kPoolBytes};
    f.reg[0xf0140] = kWfsysResetB | kWfsysInitDone;
    return d;
}

[[maybe_unused]] std::vector<uint8_t> load(const char *path) {
    FILE *fp = fopen(path, "rb");
    CHECK(fp);
    std::vector<uint8_t> v;
    uint8_t buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), fp)) != 0;) v.insert(v.end(), buf, buf + n);
    fclose(fp);
    return v;
}

[[maybe_unused]] void be(std::vector<uint8_t> &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(x >> (24 - 8 * i));
}
[[maybe_unused]] void le(std::vector<uint8_t> &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) v[at + i] = static_cast<uint8_t>(x >> (8 * i));
}

} // namespace
