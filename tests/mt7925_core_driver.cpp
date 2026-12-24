/* Scenarios for malum-kext/mt7925_core against a fake register file (tests/test_mt7925_core.py).
 * `parse patch|ram FILE` prints what the parsers read from a real firmware file. */
#include "mt7925_core.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace malum::mt7925;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::printf("line %d: %s\n", __LINE__, #e);                                                      \
            std::exit(1);                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

struct Fake {
    std::map<uint32_t, uint32_t> bar;  /* plain registers by BAR offset */
    std::map<uint32_t, uint32_t> chip; /* chip space behind the remap window */
    bool gone = false;
    bool chip_has_it = false; /* LPCTL ownership */
    int after_polls = 3;      /* reads of LPCTL until a request takes effect, < 0: never */
    int pending = -1;
    bool target_owner = false;
    uint32_t writes = 0, lpctl_writes = 0, lpctl_reads = 0, slept_us = 0;
    std::vector<std::string> notes;
    std::vector<std::pair<uint32_t, uint32_t>> log; /* writes: offset, value */

    uint32_t window_address(uint32_t off) {
        const uint32_t l1 = bar[kRemapL1] & 0xffff0000u;
        if (l1 == (kRemapL2Base & 0xffff0000u)) return bar[kRemapL2] + (off - kRemapWindow);
        return l1 | (off - kRemapWindow);
    }
    static uint32_t rd(void *c, uint32_t off) {
        Fake &f = *static_cast<Fake *>(c);
        if (f.gone) return 0xffffffffu;
        if (off == kLpctlOffset) {
            ++f.lpctl_reads;
            if (f.pending == 0) f.chip_has_it = f.target_owner;
            if (f.pending >= 0) --f.pending;
            return f.chip_has_it ? kOwnSync : 0u;
        }
        if (off >= kRemapWindow && off < kRemapWindow + 0x10000u) return f.chip[f.window_address(off)];
        return f.bar[off];
    }
    static void wr(void *c, uint32_t off, uint32_t v) {
        Fake &f = *static_cast<Fake *>(c);
        CHECK(!f.notes.empty()); /* announced first */
        ++f.writes;
        f.log.push_back({off, v});
        if (off == kLpctlOffset) {
            ++f.lpctl_writes;
            f.target_owner = v == kSetOwn;
            f.pending = f.after_polls;
        } else if (off >= kRemapWindow && off < kRemapWindow + 0x10000u) {
            f.chip[f.window_address(off)] = v;
        } else {
            f.bar[off] = v;
        }
    }
    static void sleep(void *c, uint32_t us) { static_cast<Fake *>(c)->slept_us += us; }
    static void note(void *c, const char *what, uint32_t off) {
        char line[96];
        std::snprintf(line, sizeof(line), "%s 0x%x", what, off);
        static_cast<Fake *>(c)->notes.push_back(line);
    }
    Io io(uint32_t size = 0x200000) { return {this, rd, wr, sleep, note, size}; }
};

void remap_fixed() {
    CHECK(resolve(0x1234).window == Window::kBar && resolve(0x1234).offset == 0x1234);
    CHECK(resolve(kLpctl).offset == kLpctlOffset && resolve(kLpctl).window == Window::kBar);
    CHECK(resolve(kConnMisc).offset == 0x0e00f0);
    CHECK(resolve(0x7c000140).offset == 0x0f0140);
    CHECK(resolve(0x54000208).offset == 0x2208);
    CHECK(resolve(0x820d0000 + 0xfffc).offset == 0x3fffc);
    CHECK(resolve(0x820c4000).offset == 0x0a8000);
    CHECK(resolve(0x7c070000).window == Window::kL1); /* one past an entry is not in it */
}

void remap_windows() {
    CHECK(resolve(kChipId).window == Window::kL1 && resolve(kChipId).offset == 0x130200);
    CHECK(resolve(0x18011100).window == Window::kL1 && resolve(0x18011100).offset == 0x131100);
    CHECK(resolve(0x7c3ffffc).window == Window::kL1);
    CHECK(resolve(0x90000010).window == Window::kL2 && resolve(0x90000010).offset == kRemapWindow);

    Fake f;
    f.bar[kRemapL1] = 0x18001234u;
    f.chip[kChipId] = 0x7925;
    f.chip[0x90000010] = 0xabcd;
    uint32_t v = 0;
    CHECK(read32(f.io(), kChipId, v) == Err::kOk && v == 0x7925);
    CHECK(f.bar[kRemapL1] == 0x18001234u); /* put back */
    CHECK(f.log.size() == 2 && f.log[0].first == kRemapL1 && f.log[0].second == 0x70011234u);
    CHECK(read32(f.io(), 0x90000010, v) == Err::kOk && v == 0xabcd);
    CHECK(f.bar[kRemapL1] == 0x18001234u);
    CHECK(write32(f.io(), 0x9c000140, 5) == Err::kOk && f.chip[0x9c000140] == 5);
}

void chip_id() {
    Fake f;
    f.chip[kChipId] = 0x7925;
    f.chip[kHwRev] = 0x8a10;
    Chip c;
    CHECK(read_chip(f.io(), c) == Err::kOk && c.id == 0x7925 && c.rev == 0x8a10);
    CHECK(f.lpctl_writes == 0); /* reading the ID takes no ownership */
    f.chip[kChipId] = 0x7961;
    CHECK(read_chip(f.io(), c) == Err::kWrongChip && c.id == 0x7961);
    f.chip[kChipId] = 0xffffffffu;
    CHECK(read_chip(f.io(), c) == Err::kNoDevice);
}

void chip_id_refused() {
    Fake f;
    Chip c;
    CHECK(read_chip(f.io(0x100000), c) == Err::kOutOfBar);
    CHECK(read_chip(f.io(kRemapWindow + 0x10000), c) == Err::kOutOfBar); /* the remap register is above */
    CHECK(f.writes == 0);
    f.gone = true;
    CHECK(read_chip(f.io(), c) == Err::kNoDevice && f.writes == 0); /* nothing is written back to a dead device */
}

void handshake() {
    Fake f;
    CHECK(firmware_own(f.io()) == Err::kOk && f.chip_has_it && f.lpctl_writes == 1);
    CHECK(f.log.back().second == kSetOwn);
    f.slept_us = 0;
    CHECK(driver_own(f.io()) == Err::kOk && !f.chip_has_it && f.log.back().second == kClrOwn);
    CHECK(f.slept_us >= kClrOwnSettleUs);
    CHECK(f.notes.front().find("SET_OWN") != std::string::npos);
}

void handshake_retries() {
    Fake f;
    f.chip_has_it = true;
    f.after_polls = static_cast<int>(kOwnPolls) + 5; /* each new write restarts the count */
    CHECK(driver_own(f.io()) == Err::kDrvOwnTimeout);
    CHECK(f.lpctl_writes == kOwnTries && f.lpctl_reads == kOwnTries * kOwnPolls);
    f = Fake{};
    f.after_polls = -1;
    CHECK(firmware_own(f.io()) == Err::kFwOwnTimeout);
    CHECK(f.slept_us == kOwnTries * kOwnPolls * kOwnPollUs); /* bounded: half a second */
}

void handshake_refused() {
    Fake f;
    CHECK(driver_own(f.io(0x1000)) == Err::kOutOfBar && f.writes == 0);
    f.gone = true;
    CHECK(driver_own(f.io()) == Err::kNoDevice && f.lpctl_writes == 1);
}

void put_be32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) d[at + i] = static_cast<uint8_t>(v >> (24 - 8 * i));
}
void put_le32(std::vector<uint8_t> &d, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) d[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

std::vector<uint8_t> patch_file() {
    std::vector<uint8_t> d(96 + 2 * 64 + 0x300);
    std::memcpy(d.data(), "20260101000000a\nALPS", 20);
    put_be32(d, 20, 0x8a108a10);
    put_be32(d, 44, 2);
    for (int i = 0; i < 2; ++i) {
        const size_t e = 96 + 64 * i;
        put_be32(d, e, 0x30002);
        put_be32(d, e + 4, 224 + 0x100 * i);
        put_be32(d, e + 12, 0x900000 + 0x1000 * i);
        put_be32(d, e + 16, 0x100 << i);
        put_be32(d, e + 20, 0x01000000);
    }
    return d;
}

void patch_parse() {
    auto d = patch_file();
    Patch p;
    CHECK(parse_patch(d.data(), d.size(), p) == Err::kOk);
    CHECK(p.sections == 2 && p.hw_sw_ver == 0x8a108a10 && std::strcmp(p.platform, "ALPS") == 0);
    CHECK(std::strcmp(p.build_date, "20260101000000a") == 0);
    CHECK(p.section[1].offset == 480 && p.section[1].len == 0x200 && p.section[1].addr == 0x901000);
}

void patch_errors() {
    Patch p;
    auto d = patch_file();
    CHECK(parse_patch(d.data(), 95, p) == Err::kPatchShort);
    CHECK(parse_patch(d.data(), 96 + 64, p) == Err::kPatchShort);
    CHECK(parse_patch(d.data(), d.size() - 1, p) == Err::kPatchSectionRange && p.sections == 0);
    for (uint32_t n : {0u, kMaxPatchSections + 1, 0xffffffffu}) {
        d = patch_file();
        put_be32(d, 44, n);
        CHECK(parse_patch(d.data(), d.size(), p) == Err::kPatchSectionCount);
    }
    d = patch_file();
    put_be32(d, 96, 0x30001);
    CHECK(parse_patch(d.data(), d.size(), p) == Err::kPatchSectionType);
    for (uint32_t offset : {0u, 96u, 0xffffffffu}) { /* into the header or beyond the file */
        d = patch_file();
        put_be32(d, 96 + 4, offset);
        CHECK(parse_patch(d.data(), d.size(), p) == Err::kPatchSectionRange);
    }
    d = patch_file();
    put_be32(d, 96 + 16, 0xfffffff0);
    CHECK(parse_patch(d.data(), d.size(), p) == Err::kPatchSectionRange);
}

std::vector<uint8_t> ram_file() {
    std::vector<uint8_t> d(0x100 + 0x80 + 16 + 2 * 40 + 36);
    const size_t table = 0x100 + 0x80 + 16;
    put_le32(d, table + 16, 0x90d000);
    put_le32(d, table + 20, 0x100);
    d[table + 24] = 0x21;
    put_le32(d, table + 40 + 20, 0x80);
    d[table + 40 + 24] = kRegionNotDownloaded;
    d[table + 40 + 25] = kRegionClc;
    const size_t t = d.size() - 36;
    d[t] = 0x18;
    d[t + 2] = 2;
    std::memcpy(&d[t + 7], "____000000", 10);
    std::memcpy(&d[t + 17], "20260101000000", 14);
    return d;
}

void ram_parse() {
    auto d = ram_file();
    Ram r;
    CHECK(parse_ram(d.data(), d.size(), r) == Err::kOk && r.regions == 2 && r.chip_id == 0x18);
    CHECK(r.region[0].addr == 0x90d000 && r.region[0].offset == 0 && r.region[0].len == 0x100);
    CHECK(r.region[1].offset == 0x100 && r.region[1].type == kRegionClc);
    CHECK(r.region[1].feature_set == kRegionNotDownloaded);
    CHECK(std::strcmp(r.fw_version, "____000000") == 0 && std::strcmp(r.build_date, "20260101000000") == 0);
}

void ram_errors() {
    Ram r;
    auto d = ram_file();
    CHECK(parse_ram(d.data(), 35, r) == Err::kRamShort);
    CHECK(parse_ram(d.data() + d.size() - 36, 36, r) == Err::kRamShort);
    for (uint8_t n : {uint8_t(0), uint8_t(kMaxRamRegions + 1)}) {
        d = ram_file();
        d[d.size() - 36 + 2] = n;
        CHECK(parse_ram(d.data(), d.size(), r) == Err::kRamRegionCount);
    }
    for (uint32_t len : {0x200u, 0xffffffffu}) {
        d = ram_file();
        put_le32(d, d.size() - 36 - 40 + 20, len);
        CHECK(parse_ram(d.data(), d.size(), r) == Err::kRamRegionRange && r.regions == 0);
    }
}

int parse(const char *kind, const char *path) {
    std::FILE *f = std::fopen(path, "rb");
    if (!f) return 2;
    std::vector<uint8_t> d;
    uint8_t buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) d.insert(d.end(), buf, buf + n);
    std::fclose(f);
    if (!std::strcmp(kind, "patch")) {
        Patch p;
        const Err e = parse_patch(d.data(), d.size(), p);
        std::printf("%s platform=%s sections=%u\n", err_name(e), p.platform, p.sections);
        for (uint32_t i = 0; i < p.sections; ++i)
            std::printf("section %u end=%u size=%zu\n", i, p.section[i].offset + p.section[i].len, d.size());
        return e == Err::kOk ? 0 : 1;
    }
    Ram r;
    const Err e = parse_ram(d.data(), d.size(), r);
    std::printf("%s regions=%u\n", err_name(e), r.regions);
    for (uint32_t i = 0; i < r.regions; ++i)
        std::printf("region %u feature=0x%x type=%u len=%u\n", i, r.region[i].feature_set, r.region[i].type,
                    r.region[i].len);
    return e == Err::kOk ? 0 : 1;
}

} // namespace

int main(int argc, char **argv) {
    if (argc == 4 && !std::strcmp(argv[1], "parse")) return parse(argv[2], argv[3]);
    const std::map<std::string, void (*)()> scenarios = {
        {"remap_fixed", remap_fixed},         {"remap_windows", remap_windows},
        {"chip_id", chip_id},                 {"chip_id_refused", chip_id_refused},
        {"handshake", handshake},             {"handshake_retries", handshake_retries},
        {"handshake_refused", handshake_refused}, {"patch_parse", patch_parse},
        {"patch_errors", patch_errors},       {"ram_parse", ram_parse},
        {"ram_errors", ram_errors},
    };
    if (argc != 2 || !scenarios.count(argv[1])) return 2;
    scenarios.at(argv[1])();
    std::printf("%s PASS\n", argv[1]);
    return 0;
}
