// Host scenarios for malum-kext/mt7925_bt_fw (MT7925 Bluetooth patch image and WMT download framing).
// Usage: mt7925_bt_fw <scenario> [firmware file]; prints "<scenario> PASS" on success.
#include "mt7925_bt_fw.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace malum::mt7925bt;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);              \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

void put32(std::vector<uint8_t> &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) v[at + i] = uint8_t(x >> (8 * i));
}

// A patch image as the MT79xx loader reads it: 32-byte header, 64-byte global descriptor, 64 bytes per
// section map, then the payloads. Section i's payload is filled with the byte 0x10 + i.
std::vector<uint8_t> image(const std::vector<uint32_t> &dl_sizes) {
    const size_t maps = kHeaderSize + kGlobalSize + kSectionMapSize * dl_sizes.size();
    size_t total = maps;
    for (uint32_t s : dl_sizes) total += s;
    std::vector<uint8_t> v(total, 0);
    std::memcpy(v.data(), "20251031123456XY", 16);
    v[20] = 0x25, v[21] = 0x79;  // hwver 0x7925
    v[22] = 0x34, v[23] = 0x12;  // swver 0x1234
    put32(v, kHeaderSize + 12, uint32_t(dl_sizes.size()));
    size_t off = maps;
    for (size_t i = 0; i < dl_sizes.size(); ++i) {
        const size_t m = kHeaderSize + kGlobalSize + kSectionMapSize * i;
        put32(v, m + 0, 0x30000 + uint32_t(i));  // sectype
        put32(v, m + 4, uint32_t(off));          // secoffset
        put32(v, m + 8, dl_sizes[i]);            // secsize
        put32(v, m + 12, 0x00900000 + uint32_t(i) * 0x1000);  // dlAddr
        put32(v, m + 16, dl_sizes[i]);           // dlsize
        for (size_t k = 20; k < 64; ++k) v[m + k] = uint8_t(0xA0 + k);
        std::memset(v.data() + off, 0x10 + int(i), dl_sizes[i]);
        off += dl_sizes[i];
    }
    return v;
}

void parses_header_and_sections() {
    auto v = image({600, 0, 250});
    Image img{};
    CHECK(parse(v.data(), v.size(), img) == Err::kOk);
    CHECK(img.hwver == 0x7925 && img.swver == 0x1234 && img.sections == 3);
    CHECK(std::string(img.datetime) == "20251031123456XY");
    Section s{};
    CHECK(section(v.data(), v.size(), 0, s) == Err::kOk);
    CHECK(s.type == 0x30000 && s.dl_addr == 0x00900000 && s.dl_size == 600);
    CHECK(s.payload == v.data() + kHeaderSize + kGlobalSize + 3 * kSectionMapSize);
    CHECK(s.spec == v.data() + kHeaderSize + kGlobalSize + kSectionSpecOffset);
    CHECK(section(v.data(), v.size(), 1, s) == Err::kOk && s.dl_size == 0);
    CHECK(section(v.data(), v.size(), 3, s) == Err::kNoSuchSection);
}

void rejects_bad_images() {
    Image img{};
    auto v = image({16});
    CHECK(parse(v.data(), kHeaderSize + kGlobalSize - 1, img) == Err::kTooSmall);
    auto none = image({});
    CHECK(parse(none.data(), none.size(), img) == Err::kNoSections);
    auto huge = image({16});
    put32(huge, kHeaderSize + 12, 0x08000000);  // more maps than any file can hold, no overflow
    CHECK(parse(huge.data(), huge.size(), img) == Err::kTruncated);
    put32(huge, kHeaderSize + 12, 0xFFFFFFFF);
    CHECK(parse(huge.data(), huge.size(), img) == Err::kTruncated);
    auto cut = image({16, 16});
    CHECK(parse(cut.data(), kHeaderSize + kGlobalSize + kSectionMapSize, img) == Err::kTruncated);
    // payload past the end, and an offset+size that wraps 32 bits
    auto oob = image({16});
    Section s{};
    put32(oob, kHeaderSize + kGlobalSize + 4, uint32_t(oob.size() - 8));
    CHECK(parse(oob.data(), oob.size(), img) == Err::kOk);
    CHECK(section(oob.data(), oob.size(), 0, s) == Err::kSectionOutOfBounds);
    put32(oob, kHeaderSize + kGlobalSize + 4, 0xFFFFFFF0);
    put32(oob, kHeaderSize + kGlobalSize + 16, 0x20);
    CHECK(section(oob.data(), oob.size(), 0, s) == Err::kSectionOutOfBounds);
    put32(oob, kHeaderSize + kGlobalSize + 4, 16);           // offset inside the file ...
    put32(oob, kHeaderSize + kGlobalSize + 16, 0xFFFFFFF8);  // ... size that wraps offset + size to 8
    CHECK(section(oob.data(), oob.size(), 0, s) == Err::kSectionOutOfBounds && s.payload == nullptr);
}

void wmt_command_layout() {
    uint8_t data[3] = {7, 8, 9};
    uint8_t out[64];
    const size_t n = wmt_command(kWmtPatchDownload, kPktContinue, data, 3, out, sizeof(out));
    // HCI command 0xfc6f, plen 5 + 3, then dir=1, op, dlen+1 (LE16), flag, data
    const uint8_t want[] = {0x6f, 0xfc, 8, 1, kWmtPatchDownload, 4, 0, kPktContinue, 7, 8, 9};
    CHECK(n == sizeof(want) && std::memcmp(out, want, n) == 0);
    CHECK(wmt_command(kWmtPatchDownload, 0, data, 3, out, 10) == 0);  // too small: nothing written
    uint8_t big[256] = {};
    CHECK(wmt_command(kWmtPatchDownload, 0, big, 251, out, sizeof(out)) == 0);  // over 250 bytes: refused
}

void announce_carries_spec() {
    auto v = image({600});
    Section s{};
    CHECK(section(v.data(), v.size(), 0, s) == Err::kOk);
    uint8_t out[80];
    const size_t n = announce(s, out, sizeof(out));
    CHECK(n == 3 + 5 + 1 + kSectionSpecSize);
    CHECK(out[7] == 0 && out[8] == 0);  // flag 0, then the legacy download mode byte 0
    CHECK(std::memcmp(out + 9, s.spec, kSectionSpecSize) == 0);
    CHECK(out[9] == 0x00 && out[10] == 0x00 && out[11] == 0x90);  // dlAddr first
}

void chunks_follow_start_continue_end() {
    std::vector<uint8_t> payload(600, 0x5a);
    Chunker c{payload.data(), uint32_t(payload.size())};
    const uint8_t *p;
    uint16_t len;
    uint8_t flag;
    std::vector<std::pair<uint16_t, uint8_t>> got;
    while (c.next(p, len, flag)) got.push_back({len, flag});
    CHECK(got.size() == 3);
    CHECK(got[0] == std::make_pair(uint16_t(250), uint8_t(kPktStart)));
    CHECK(got[1] == std::make_pair(uint16_t(250), uint8_t(kPktContinue)));
    CHECK(got[2] == std::make_pair(uint16_t(100), uint8_t(kPktEnd)));
    // one block: start only, as the Linux loader sends it
    Chunker one{payload.data(), 100};
    CHECK(one.next(p, len, flag) && len == 100 && flag == kPktStart && !one.next(p, len, flag));
    // exactly two full blocks: start, end
    Chunker two{payload.data(), 500};
    CHECK(two.next(p, len, flag) && flag == kPktStart && two.next(p, len, flag) && len == 250 &&
          flag == kPktEnd && !two.next(p, len, flag));
    Chunker empty{payload.data(), 0};
    CHECK(!empty.next(p, len, flag));
}

void firmware_name_from_version() {
    char buf[64];
    CHECK(firmware_name(0x7925, 0x00, buf, sizeof(buf)));
    CHECK(std::string(buf) == "mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin");
    CHECK(firmware_name(0x7925, 0x8a01, buf, sizeof(buf)));
    CHECK(std::string(buf) == "mediatek/mt7925/BT_RAM_CODE_MT7925_1_2_hdr.bin");
    CHECK(!firmware_name(0x7925, 0, buf, 20));
    CHECK(!firmware_name(0x7961, 0, buf, sizeof(buf)));  // only the MT7925 here
}

// The real file from linux-firmware, when the caller has one: every section in bounds, header sane.
void real_firmware(const char *path) {
    FILE *f = std::fopen(path, "rb");
    CHECK(f != nullptr);
    if (!f) return;
    std::vector<uint8_t> v;
    uint8_t buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) v.insert(v.end(), buf, buf + n);
    std::fclose(f);
    Image img{};
    CHECK(parse(v.data(), v.size(), img) == Err::kOk);
    uint64_t total = 0, blocks = 0;
    for (uint32_t i = 0; i < img.sections; ++i) {
        Section s{};
        CHECK(section(v.data(), v.size(), i, s) == Err::kOk);
        total += s.dl_size;
        Chunker c{s.payload, s.dl_size};
        const uint8_t *p;
        uint16_t len;
        uint8_t flag;
        while (c.next(p, len, flag)) ++blocks;
    }
    std::printf("image hwver 0x%04x swver 0x%04x built %s, %u sections, %llu bytes in %llu blocks\n", img.hwver,
                img.swver, img.datetime, img.sections, (unsigned long long)total, (unsigned long long)blocks);
    CHECK(total > 0 && total <= v.size());
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const std::string s = argv[1];
    if (s == "parses_header_and_sections") parses_header_and_sections();
    else if (s == "rejects_bad_images") rejects_bad_images();
    else if (s == "wmt_command_layout") wmt_command_layout();
    else if (s == "announce_carries_spec") announce_carries_spec();
    else if (s == "chunks_follow_start_continue_end") chunks_follow_start_continue_end();
    else if (s == "firmware_name_from_version") firmware_name_from_version();
    else if (s == "real_firmware" && argc > 2) real_firmware(argv[2]);
    else return 2;
    if (g_fail) return 1;
    std::printf("%s PASS\n", s.c_str());
    return 0;
}
