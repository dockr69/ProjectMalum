// Host scenarios for malum-kext/q8b_smem (SMEM partitions and the DSPs' SMP2P "ready" bit).
// Usage: q8b_smem <scenario>; prints "<scenario> PASS".
#include "q8b_smem.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace malum::q8b_smem;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);              \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

constexpr uint32_t kRegion = 0x200000;
constexpr uint32_t kCacheline = 64;

// An SMEM image in the layout Linux drivers/soc/qcom/smem.c reads: "$TOC" table in the last 4 KiB, "$PRT"
// partitions, "uncached" items growing up from the header and "cached" items growing down from the end.
struct Image {
    std::vector<uint8_t> b = std::vector<uint8_t>(kRegion, 0);
    uint32_t entries = 0;

    void put16(uint32_t at, uint16_t v) { b[at] = uint8_t(v), b[at + 1] = uint8_t(v >> 8); }
    void put32(uint32_t at, uint32_t v) {
        for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i));
    }

    Image() {
        std::memcpy(&b[kRegion - 0x1000], "$TOC", 4);
        put32(kRegion - 0x1000 + 4, 1);
    }

    // Adds a partition for host0/host1 at off with size; returns its offset.
    uint32_t partition(uint32_t off, uint32_t size, uint16_t h0, uint16_t h1) {
        const uint32_t e = kRegion - 0x1000 + 32 + 48 * entries++;
        put32(kRegion - 0x1000 + 8, entries);
        put32(e + 0, off), put32(e + 4, size), put16(e + 12, h0), put16(e + 14, h1), put32(e + 16, kCacheline);
        std::memcpy(&b[off], "$PRT", 4);
        put16(off + 4, h0), put16(off + 6, h1), put32(off + 8, size);
        put32(off + 12, 32);    // offset_free_uncached: nothing yet
        put32(off + 16, size);  // offset_free_cached: nothing yet
        return off;
    }

    // Appends an uncached item; returns the item's offset in the region.
    uint32_t uncached(uint32_t part, uint16_t item, uint32_t size, uint16_t pad_hdr = 0) {
        const uint32_t e = part + (b[part + 12] | b[part + 13] << 8 | b[part + 14] << 16 | uint32_t(b[part + 15]) << 24);
        put16(e, 0xa5a5), put16(e + 2, item), put32(e + 4, size), put16(e + 10, pad_hdr);
        put32(part + 12, e - part + 16 + pad_hdr + size);
        return e + 16 + pad_hdr;
    }

    // Prepends a cached item (below the last one); returns the item's offset.
    uint32_t cached(uint32_t part, uint16_t item, uint32_t size) {
        uint32_t free = b[part + 16] | b[part + 17] << 8 | b[part + 18] << 16 | uint32_t(b[part + 19]) << 24;
        const uint32_t e = part + free - kCacheline;  // header slot, ALIGN(16, cacheline)
        put16(e, 0xa5a5), put16(e + 2, item), put32(e + 4, size);
        put32(part + 16, e - part - size);
        return e - size;
    }

    // The remote's outbound SMP2P item with one entry.
    void smp2p(uint32_t at, uint16_t local, uint16_t remote, const char *name, uint32_t value) {
        put32(at, 0x504d5324);  // "$SMP"
        b[at + 4] = 1;
        put16(at + 8, local), put16(at + 10, remote), put16(at + 12, 16), put16(at + 14, 1);
        std::memcpy(&b[at + 20], name, std::strlen(name));
        put32(at + 36, value);
    }
};

uint32_t rd32(void *ctx, uint32_t off) {
    auto *img = static_cast<Image *>(ctx);
    if (off & 3 || off + 4 > img->b.size()) std::abort();  // the kext reads aligned words only
    return img->b[off] | img->b[off + 1] << 8 | img->b[off + 2] << 16 | uint32_t(img->b[off + 3]) << 24;
}

Mem mem(Image &img) { return Mem{&img, kRegion, rd32}; }

void finds_partition_and_items() {
    Image img;
    const uint32_t p = img.partition(0x10000, 0x8000, 0, 2);
    img.partition(0x18000, 0x8000, 5, 0);  // host order either way round
    const uint32_t a = img.uncached(p, 478, 32);
    const uint32_t b = img.uncached(p, 443, 340, 8);
    const uint32_t c = img.cached(p, 480, 0x400);
    Mem m = mem(img);
    Part part{};
    CHECK(find_partition(m, 2, part) && part.base == p && part.size == 0x8000 && part.cacheline == kCacheline);
    CHECK(find_partition(m, 5, part) && part.base == 0x18000);
    CHECK(!find_partition(m, 3, part));
    find_partition(m, 2, part);
    uint32_t off = 0, len = 0;
    CHECK(find_item(m, part, 478, off, len) && off == a && len == 32);
    CHECK(find_item(m, part, 443, off, len) && off == b && len == 340);
    CHECK(find_item(m, part, 480, off, len) && off == c && len == 0x400);
    CHECK(!find_item(m, part, 999, off, len));
}

void falls_back_to_the_global_partition() {
    Image img;
    const uint32_t g = img.partition(0x20000, 0x8000, 0xfffe, 0xfffe);
    Mem m = mem(img);
    Part part{};
    CHECK(find_partition(m, 2, part) && part.base == g && part.global);
}

void reads_the_adsp_ready_bit() {
    Image img;
    const uint32_t p = img.partition(0x10000, 0x8000, 0, 2);
    img.smp2p(img.uncached(p, 443, 340), 2, 0, "slave-kernel", 0x6);  // ready | handover
    Dsp d = probe(mem(img), kAdsp);
    CHECK(d.state == State::kReady && d.value == 0x6);
    img.put32(p + 32 + 16 + 36, 0x1);  // fatal only
    d = probe(mem(img), kAdsp);
    CHECK(d.state == State::kFatal);
    img.put32(p + 32 + 16 + 36, 0x3);  // fatal wins over ready
    CHECK(probe(mem(img), kAdsp).state == State::kFatal);
    img.put32(p + 32 + 16 + 36, 0x0);
    CHECK(probe(mem(img), kAdsp).state == State::kNotReady);
}

void reports_each_missing_step() {
    Image none;
    std::memset(&none.b[kRegion - 0x1000], 0, 4);
    CHECK(probe(mem(none), kAdsp).state == State::kNoTable);
    Image img;
    CHECK(probe(mem(img), kAdsp).state == State::kNoPartition);
    const uint32_t p = img.partition(0x10000, 0x8000, 0, 2);
    CHECK(probe(mem(img), kAdsp).state == State::kNoItem);
    const uint32_t at = img.uncached(p, 443, 340);
    CHECK(probe(mem(img), kAdsp).state == State::kBadItem);  // no "$SMP" yet
    img.smp2p(at, 2, 0, "other-entry", 0x2);
    CHECK(probe(mem(img), kAdsp).state == State::kNoEntry);
    CHECK(probe(mem(img), kCdsp).state == State::kNoPartition);
}

void survives_corrupt_tables() {
    Image img;
    img.put32(kRegion - 0x1000 + 8, 0xffffffff);  // entry count far past the 4 KiB table
    Part part{};
    CHECK(!find_partition(mem(img), 2, part));
    Image big;
    big.partition(kRegion - 0x100, 0x8000, 0, 2);  // partition past the region
    CHECK(!find_partition(mem(big), 2, part));
    Image loop;
    const uint32_t p = loop.partition(0x10000, 0x8000, 0, 2);
    loop.uncached(p, 1, 0x10);
    loop.put32(p + 32 + 4, 0xfffffff0);  // item size that would wrap the walk
    find_partition(mem(loop), 2, part);
    uint32_t off, len;
    CHECK(!find_item(mem(loop), part, 443, off, len));
    Image tail;
    const uint32_t t = tail.partition(0x10000, 0x8000, 0, 2);
    tail.uncached(t, 1, 0x10);
    tail.put32(t + 32 + 4, 0x8000 - 0x10);  // fits the partition size, but not after its header
    find_partition(mem(tail), 2, part);
    CHECK(!find_item(mem(tail), part, 1, off, len));
    Image canary;
    const uint32_t q = canary.partition(0x10000, 0x8000, 0, 2);
    canary.uncached(q, 1, 0x10);
    canary.put16(q + 32, 0x1234);
    find_partition(mem(canary), 2, part);
    CHECK(!find_item(mem(canary), part, 1, off, len));
    // Only a sound walk to the end of the DSP's own partition counts as "not booted".
    CHECK(probe(mem(canary), kAdsp).state == State::kCorrupt && !not_booted(probe(mem(canary), kAdsp)));
    CHECK(!not_booted(probe(mem(loop), kAdsp)) && !not_booted(probe(mem(tail), kAdsp)));
    Image sound;
    sound.uncached(sound.partition(0x10000, 0x8000, 0, 2), 1, 0x10);
    CHECK(not_booted(probe(mem(sound), kAdsp)));
    Image shared;
    shared.uncached(shared.partition(0x10000, 0x8000, 0xfffe, 0xfffe), 1, 0x10);
    CHECK(probe(mem(shared), kAdsp).state == State::kNoItem && !not_booted(probe(mem(shared), kAdsp)));
    Image hdr;
    const uint32_t h = hdr.partition(0x10000, 0x8000, 0, 2);
    hdr.put16(h + 6, 7);  // partition header disagrees with the table about the hosts
    CHECK(!find_partition(mem(hdr), 2, part));
}

void describes_the_smp2p_item() {
    Image img;
    const uint32_t p = img.partition(0x10000, 0x8000, 0, 2);
    const uint32_t at = img.uncached(p, 443, 340);
    Smp2pView v{};
    CHECK(!read_smp2p(mem(img), kAdsp, v));  // no "$SMP" yet
    img.smp2p(at, 2, 0, "slave-kernel", 0x6);
    img.put16(at + 14, 0);  // as after a DSP boot with no apps side: header only
    img.put32(at + 16, 0x2);
    CHECK(read_smp2p(mem(img), kAdsp, v));
    CHECK(v.version == 1 && v.features == 0 && v.local_pid == 2 && v.remote_pid == 0);
    CHECK(v.total == 16 && v.valid == 0 && v.flags == 0x2);
    img.put16(at + 14, 1);
    CHECK(read_smp2p(mem(img), kAdsp, v) && v.valid == 1);
    CHECK(!std::strcmp(v.entry[0].name, "slave-kernel") && v.entry[0].value == 0x6);
    img.put16(at + 14, 0xffff);  // the remote's count is not trusted
    CHECK(read_smp2p(mem(img), kAdsp, v) && v.valid == 16);
}

/* A DSP that runs but waits for the apps side is not "not booted": the fan stays its business. */
void an_item_without_entries_is_not_off() {
    Image img;
    const uint32_t p = img.partition(0x10000, 0x8000, 0, 2);
    const uint32_t at = img.uncached(p, 443, 340);
    img.smp2p(at, 2, 0, "slave-kernel", 0);
    img.put16(at + 14, 0);
    CHECK(probe(mem(img), kAdsp).state == State::kNoEntry);
    CHECK(!not_booted(probe(mem(img), kAdsp)));
}

void reads_the_crash_reason() {
    Image img;
    const uint32_t g = img.partition(0x20000, 0x8000, 0xfffe, 0xfffe);
    Mem m = mem(img);
    char why[16] = "x";
    CHECK(!read_crash_reason(m, kAdsp, why, sizeof(why)) && why[0] == 0);
    const uint32_t at = img.uncached(g, 423, 32);
    std::memcpy(&img.b[at], "err_fatal: audio\x01 pd", 21);
    CHECK(read_crash_reason(m, kAdsp, why, sizeof(why)) && !std::strcmp(why, "err_fatal: audi"));
    std::memcpy(&img.b[at], "a\x01z", 4);
    CHECK(read_crash_reason(m, kAdsp, why, sizeof(why)) && !std::strcmp(why, "a?z"));
    img.b[at] = 0;
    CHECK(!read_crash_reason(m, kAdsp, why, sizeof(why)));
}

}  // namespace

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const std::string s = argv[1];
    if (s == "finds_partition_and_items") finds_partition_and_items();
    else if (s == "falls_back_to_the_global_partition") falls_back_to_the_global_partition();
    else if (s == "reads_the_adsp_ready_bit") reads_the_adsp_ready_bit();
    else if (s == "reports_each_missing_step") reports_each_missing_step();
    else if (s == "survives_corrupt_tables") survives_corrupt_tables();
    else if (s == "describes_the_smp2p_item") describes_the_smp2p_item();
    else if (s == "an_item_without_entries_is_not_off") an_item_without_entries_is_not_off();
    else if (s == "reads_the_crash_reason") reads_the_crash_reason();
    else return 2;
    if (g_fail) return 1;
    std::printf("%s PASS\n", s.c_str());
    return 0;
}
