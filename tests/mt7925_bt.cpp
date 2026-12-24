// Host scenarios for malum-kext/mt7925_bt (MT7925 USB Bluetooth bring-up and data path) against a fake device.
// Usage: mt7925_bt <scenario> [firmware file]; prints "<scenario> PASS" on success.
#include <cstdio>

#include "mt7925_bt_fake.hpp"

using namespace fake;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);              \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

Bytes g_image;
std::string g_name;
Firmware supply(const char *name) noexcept {
    g_name = name;
    return {g_image.empty() ? nullptr : g_image.data(), g_image.size()};
}

void put32(Bytes &v, size_t at, uint32_t x) {
    for (int i = 0; i < 4; ++i) v[at + i] = uint8_t(x >> (8 * i));
}

// Sections of 600, 0 and 100 bytes.
Bytes image() {
    const std::vector<uint32_t> sizes{600, 0, 100};
    const size_t maps = kHeaderSize + kGlobalSize + kSectionMapSize * sizes.size();
    Bytes v(maps + 700, 0);
    put32(v, kHeaderSize + 12, uint32_t(sizes.size()));
    size_t off = maps;
    for (size_t i = 0; i < sizes.size(); ++i) {
        const size_t m = kHeaderSize + kGlobalSize + kSectionMapSize * i;
        put32(v, m + 4, uint32_t(off));
        put32(v, m + 16, sizes[i]);
        for (size_t k = 20; k < 64; ++k) v[m + k] = uint8_t(k + i);
        for (uint32_t k = 0; k < sizes[i]; ++k) v[off + k] = uint8_t(k * 7 + i);
        off += sizes[i];
    }
    return v;
}

struct Rig {
    Device dev;
    Driver drv;
    Rig() {
        g_image = image();
        drv.init(dev.usb(), dev.host());
    }
    Fault up() { return drv.bring_up(supply); }
};

void brings_up_in_order() {
    Rig r;
    CHECK(r.up() == Fault::kOk);
    CHECK(r.drv.up() && r.dev.ready == std::vector<bool>{true});
    CHECK(r.dev.trace == (std::vector<std::string>{"announce", "announce", "ep-reset", "enable", "reset", "version"}));
    CHECK(g_name == "mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin");
    CHECK(r.dev.announces.size() == 2 && r.dev.announces[0].size() == 53 && r.dev.announces[0][0] == 0);
    CHECK(std::memcmp(r.dev.announces[0].data() + 1, g_image.data() + 96 + kSectionSpecOffset, 52) == 0);
    CHECK(r.dev.flags == (std::vector<int>{1, 2, 3, 1}));
    CHECK(r.dev.loaded == Bytes(g_image.end() - 700, g_image.end()));
    CHECK(r.dev.received.empty());  // answers to the driver's own commands stay here
    CHECK(r.dev.log.find("[Q8B-BT] chip 0x7925") != std::string::npos);
    CHECK(r.dev.log.find("manufacturer 0x46") != std::string::npos);
}

void skips_loaded_and_waits_for_busy() {
    Rig done;
    done.dev.section_status = 2;
    CHECK(done.up() == Fault::kOk && done.dev.loaded.empty() && done.dev.announces.size() == 2);
    Rig busy;
    busy.dev.busy_polls = 3;
    CHECK(busy.up() == Fault::kOk && busy.dev.announces.size() == 5 && busy.dev.clock >= 300000);
    Rig stuck;
    stuck.dev.section_status = 1;
    CHECK(stuck.up() == Fault::kSectionBusy && stuck.dev.announces.size() == 20);
    CHECK(!stuck.drv.up() && stuck.dev.ready.empty());
}

void no_answer_is_bounded() {
    Rig w;
    w.dev.mute_wmt = true;
    CHECK(w.up() == Fault::kWmtTimeout);
    CHECK(w.dev.clock >= kWmtTimeoutUs && w.dev.clock < 2 * kWmtTimeoutUs);
    Rig h;
    h.dev.mute_hci = true;
    CHECK(h.up() == Fault::kHciTimeout);
    CHECK(h.dev.clock >= kHciTimeoutUs && h.dev.clock < 2 * kHciTimeoutUs);
    CHECK(h.dev.ready.empty());
}

void failure_status_is_named() {
    Rig block;
    block.dev.block_status = 1;
    CHECK(block.up() == Fault::kBlockRefused && block.dev.flags.size() == 1);
    Rig reset;
    reset.dev.hci_status = 0x0c;
    CHECK(reset.up() == Fault::kHciStatus);
    Rig cs;
    cs.dev.command_status = true;
    cs.dev.hci_status = 0x01;
    CHECK(cs.up() == Fault::kHciStatus);
    Rig chip;
    chip.dev.chip = 0x7961;
    CHECK(chip.up() == Fault::kWrongChip && chip.dev.trace.empty());
    Rig none;
    g_image.clear();
    CHECK(none.up() == Fault::kNoFirmware);
    Rig bad;
    g_image.resize(200);
    CHECK(bad.up() == Fault::kBadFirmware && bad.dev.announces.empty());
    Rig tail;
    g_image.resize(g_image.size() - 1);  // the last section is cut: nothing of the image is sent
    CHECK(tail.up() == Fault::kBadFirmware && tail.dev.announces.empty());
    CHECK(std::string(fault_name(Fault::kBadFirmware)) != fault_name(Fault::kNoFirmware));
    for (int i = 0; i <= int(Fault::kBulkIn); ++i)
        for (int k = 0; k < i; ++k) CHECK(std::string(fault_name(Fault(i))) != fault_name(Fault(k)));
}

void short_and_oversized_answers() {
    Rig reg;
    reg.dev.short_register = true;
    CHECK(reg.up() == Fault::kRegisterRead);
    Rig cut;
    cut.dev.wmt_event_len = 6;
    CHECK(cut.up() == Fault::kWmtShort);
    Rig big;
    big.dev.wmt_event_len = 80;
    CHECK(big.up() == Fault::kWmtOversized);
    Rig op;
    op.dev.wmt_wrong_op = 1;
    CHECK(op.up() == Fault::kWmtWrongOp);
    Rig reply;  // a Command Complete too short for the version
    reply.dev.mute_hci = true;
    reply.dev.events.push_back({0x0e, 4, 1, 0x03, 0x0c, 0});
    reply.dev.events.push_back({0x0e, 4, 1, 0x01, 0x10, 0});
    CHECK(reply.up() == Fault::kHciMalformed);
}

void unplug_in_the_middle() {
    Rig mid;
    mid.dev.unplug_after_commands = 3;
    CHECK(mid.up() == Fault::kGone && mid.dev.ready.empty() && !mid.drv.up());
    Rig later;
    CHECK(later.up() == Fault::kOk);
    later.dev.gone = true;
    CHECK(later.drv.poll() == Fault::kGone);
    CHECK(later.drv.poll() == Fault::kGone);
    CHECK(later.dev.ready == (std::vector<bool>{true, false}));
    const uint8_t cmd[] = {0x03, 0x0c, 0};
    CHECK(!later.drv.send(bt::Packet::kCommand, cmd, 3));
}

Bytes event(uint8_t code, size_t params) {
    Bytes e{code, uint8_t(params)};
    for (size_t i = 0; i < params; ++i) e.push_back(uint8_t(i));
    return e;
}
Bytes acl(uint16_t handle, size_t n) {
    Bytes a{uint8_t(handle), uint8_t(handle >> 8), uint8_t(n), uint8_t(n >> 8)};
    for (size_t i = 0; i < n; ++i) a.push_back(uint8_t(i * 3));
    return a;
}

void reassembles_split_and_joined_packets() {
    Rig r;
    CHECK(r.up() == Fault::kOk);
    const Bytes big = event(0xff, 255), a = event(0x13, 5), b = event(0x05, 4);
    r.dev.event_in(big);
    Bytes joined = a;
    joined.insert(joined.end(), b.begin(), b.end());
    r.dev.events.push_back(joined);
    r.dev.events.push_back({});         // zero-length packet
    r.dev.events.push_back({a[0]});     // header split
    r.dev.events.emplace_back(a.begin() + 1, a.end());
    const Bytes data = acl(0x2001, 1000);
    r.dev.acls.emplace_back(data.begin(), data.begin() + 3);
    r.dev.acls.emplace_back(data.begin() + 3, data.begin() + 515);
    r.dev.acls.emplace_back(data.begin() + 515, data.end());
    for (int i = 0; i < 8; ++i) CHECK(r.drv.poll() == Fault::kOk);
    std::vector<Bytes> ev, ac;
    for (auto &[type, bytes] : r.dev.received) (type == bt::Packet::kEvent ? ev : ac).push_back(bytes);
    CHECK(ev == (std::vector<Bytes>{big, a, b, a}));
    CHECK(ac == std::vector<Bytes>{data});
}

void drops_what_cannot_be_delivered() {
    Rig r;
    CHECK(r.up() == Fault::kOk);
    r.dev.acls.push_back({0x01, 0x00, 0xff, 0xff, 1, 2, 3});  // longer than any buffer
    r.dev.acls.push_back(acl(0x05ff, 8));                     // firmware log, not a connection
    r.dev.acls.push_back(acl(0xfc6f, 8));
    r.dev.event_in({0x0e, 4, 1, 0x5d, 0xfc, 0});              // the vendor completion Linux filters
    r.dev.acls.push_back(acl(0x0001, 4));
    for (int i = 0; i < 4; ++i) CHECK(r.drv.poll() == Fault::kOk);
    CHECK(r.dev.received.size() == 1 && r.dev.received[0].second == acl(0x0001, 4));
    CHECK(r.dev.log.find("dropped") != std::string::npos);
    r.dev.acls.push_back(Bytes(kAclTransfer + 1, 0));  // a transfer longer than the buffer
    CHECK(r.drv.poll() == Fault::kBulkIn && r.dev.ready.back() == false);
}

void sends_commands_and_acl() {
    Rig r;
    const Bytes cmd{0x05, 0x0c, 1, 0}, data = acl(0x2001, 27);
    CHECK(!r.drv.send(bt::Packet::kCommand, cmd.data(), cmd.size()));  // not up yet
    CHECK(r.up() == Fault::kOk);
    CHECK(r.drv.send(bt::Packet::kCommand, cmd.data(), cmd.size()) && r.dev.commands.back() == cmd);
    r.dev.tx_slots = 1;
    CHECK(r.drv.send(bt::Packet::kAcl, data.data(), data.size()) && r.dev.acl_out.back() == data);
    CHECK(!r.drv.send(bt::Packet::kAcl, data.data(), data.size()));  // full: later
    r.dev.tx_slots = 4;
    const size_t commands = r.dev.commands.size(), sent = r.dev.acl_out.size();
    CHECK(r.drv.send(bt::Packet::kCommand, cmd.data(), cmd.size() - 1));  // wrong length: dropped
    CHECK(r.drv.send(bt::Packet::kAcl, data.data(), 2));
    CHECK(r.drv.send(bt::Packet::kSco, data.data(), data.size()));
    CHECK(r.drv.send(bt::Packet::kAcl, nullptr, 8));
    CHECK(r.dev.commands.size() == commands && r.dev.acl_out.size() == sent);
    Rig portless;
    portless.drv.init(portless.dev.usb(), bt::Host{nullptr, nullptr, nullptr});
    CHECK(portless.up() == Fault::kOk);
    portless.dev.event_in(event(0x13, 5));
    CHECK(portless.drv.poll() == Fault::kOk);
}

Bytes config(bool cut_bulk_out = false) {
    Bytes c{9, 2, 0, 0, 3, 1, 0, 0xe0, 50};
    auto itf = [&](uint8_t n, uint8_t alt, uint8_t eps, uint8_t cls) {
        c.insert(c.end(), {9, 4, n, alt, eps, cls, 1, 1, 0});
    };
    auto ep = [&](uint8_t addr, uint8_t attr, uint16_t mps, uint8_t ival) {
        c.insert(c.end(), {7, 5, addr, attr, uint8_t(mps), uint8_t(mps >> 8), ival});
    };
    itf(1, 0, 2, 0xe0), ep(0x83, 1, 0, 1), ep(0x03, 1, 0, 1);  // isochronous first: not ours
    itf(0, 0, 3, 0xe0), ep(0x81, 3, 16, 1), ep(0x82, 2, 512, 0);
    if (!cut_bulk_out) ep(0x02, 2, 512, 0);
    itf(0, 1, 1, 0xe0), ep(0x84, 3, 64, 4);
    c[2] = uint8_t(c.size());
    return c;
}

void finds_the_interface() {
    Device d;
    const Bytes c = config();
    const Layout l = find_layout(c.data(), uint32_t(c.size()), Device::note, &d);
    CHECK(l.found && l.interface_number == 0);
    CHECK(l.interrupt_in.address == 0x81 && l.interrupt_in.mps == 16 && l.interrupt_in.interval == 1);
    CHECK(l.bulk_in.address == 0x82 && l.bulk_out.address == 0x02 && l.bulk_out.mps == 512);
    CHECK(d.log.find("if 0x1 alt 0x0") != std::string::npos && d.log.find("ep 0x84") != std::string::npos);
    const Bytes part = config(true);
    CHECK(!find_layout(part.data(), uint32_t(part.size()), nullptr, nullptr).found);
    for (uint32_t n = 0; n < c.size(); ++n) {  // every truncation, in a buffer of exactly that size
        const Bytes t(c.begin(), c.begin() + n);
        find_layout(t.data(), n, nullptr, nullptr);
    }
    Bytes zero = c;
    zero[9] = 0;
    CHECK(!find_layout(zero.data(), uint32_t(zero.size()), nullptr, nullptr).found);
    CHECK(known_device(0x0e8d, 0x7925) && known_device(0x13d3, 0x3608) && known_device(0x0489, 0xe111));
    CHECK(!known_device(0x13d3, 0x3563) && !known_device(0x1a86, 0x8091));
}

void reads_the_bundle_node() {
    uint8_t reg[16] = {0, 0x40, 0x12, 0x80, 0, 0, 0, 0, 0x2f, 0xd8, 0x06, 0, 0, 0, 0, 0};
    uint64_t pa = 0;
    size_t size = 0;
    CHECK(parse_fw_place(reg, pa, size) && pa == 0x80124000 && size == 448559);
    uint8_t bad[16];
    auto with = [&](uint64_t a, uint64_t n) {
        for (int i = 0; i < 8; ++i) bad[i] = uint8_t(a >> (8 * i)), bad[8 + i] = uint8_t(n >> (8 * i));
        return parse_fw_place(bad, pa, size);
    };
    CHECK(!with(0, 100) && !with(0x80124000, 0) && !with(0x80124000, (4u << 20) + 1));
    CHECK(!with(0xffffffffffffc000, 0x8000) && !with(0x80124001, 100));
    char file[64] = "BT_RAM_CODE_MT7925_1_1_hdr.bin";
    CHECK(file_is(file, "mediatek/mt7925/BT_RAM_CODE_MT7925_1_1_hdr.bin"));
    CHECK(!file_is(file, "mediatek/mt7925/BT_RAM_CODE_MT7925_1_2_hdr.bin"));
    CHECK(!file_is(file, "BT_RAM_CODE_MT7925_1_1_hdr.bin.old"));
    for (char &ch : file) ch = 'x';  // not terminated
    CHECK(!file_is(file, "mediatek/mt7925/xxxx"));
}

void real_firmware(const char *path) {
    Rig r;
    FILE *f = std::fopen(path, "rb");
    CHECK(f != nullptr);
    if (!f) return;
    g_image.clear();
    for (int c; (c = std::fgetc(f)) != EOF;) g_image.push_back(uint8_t(c));
    std::fclose(f);
    CHECK(r.up() == Fault::kOk);
    Image img{};
    CHECK(parse(g_image.data(), g_image.size(), img) == Err::kOk);
    Bytes want;
    size_t sections = 0;
    for (uint32_t i = 0; i < img.sections; ++i) {
        Section s{};
        CHECK(section(g_image.data(), g_image.size(), i, s) == Err::kOk);
        if (!s.dl_size) continue;
        ++sections;
        want.insert(want.end(), s.payload, s.payload + s.dl_size);
    }
    CHECK(sections && r.dev.announces.size() == sections && r.dev.loaded == want);
    std::printf("real firmware %s: %zu of %u sections, %zu bytes, %zu blocks\n", img.datetime, sections,
                img.sections, r.dev.loaded.size(), r.dev.flags.size());
}

}  // namespace

int main(int argc, char **argv) {
    const std::string name = argc > 1 ? argv[1] : "";
    const std::pair<const char *, void (*)()> all[] = {
#define S(f) {#f, f}
        S(brings_up_in_order), S(skips_loaded_and_waits_for_busy), S(no_answer_is_bounded),
        S(failure_status_is_named), S(short_and_oversized_answers), S(unplug_in_the_middle),
        S(reassembles_split_and_joined_packets), S(drops_what_cannot_be_delivered), S(sends_commands_and_acl),
        S(finds_the_interface), S(reads_the_bundle_node),
    };
    bool ran = false;
    if (name == "real_firmware" && argc > 2) real_firmware(argv[2]), ran = true;
    for (auto &[n, f] : all)
        if (name == n) f(), ran = true;
    if (!ran) return 2;
    if (!g_fail) std::printf("%s PASS\n", name.c_str());
    return g_fail != 0;
}
