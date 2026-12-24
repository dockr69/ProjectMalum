/* Scenarios for the DMA rings, the MCU protocol and the firmware download (tests/mt7925_fake.hpp). */
#include "mt7925_fake.hpp"

namespace {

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
