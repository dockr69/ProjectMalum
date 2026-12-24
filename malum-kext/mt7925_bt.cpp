/* MT7925 USB Bluetooth bring-up and HCI data path; see mt7925_bt.hpp. */
#include "mt7925_bt.hpp"

namespace malum::mt7925bt {

namespace {

constexpr uint8_t kVendorIn = 0xc0, kClassOut = 0x20, kUhwOut = 0x5e;
constexpr uint8_t kReqRegister = 0x63, kReqUhwWrite = 0x02, kReqWmtEvent = 0x01;
constexpr uint16_t kWmtEventValue = 0x30, kWmtEventSize = 64;
constexpr uint32_t kRegChipId = 0x70010200, kRegFwVersion = 0x80021004, kRegFlavor = 0x70010020;
constexpr uint32_t kRegEpReset = 0x74011890, kEpResetInOut = 0x00010001;
constexpr uint8_t kWmtEventCode = 0xe4, kWmtFuncCtrl = 0x06;
constexpr uint8_t kWmtBusy = 1, kWmtDone = 2; /* flag of a patch download answer; anything else: not loaded */
constexpr uint32_t kBusyTries = 20u, kBusySleepUs = 100000u, kActivationUs = 100000u;
/* WMT polling: short at first, as Linux; an event that takes longer does not need a spinning thread. */
constexpr uint32_t kPollUs = 500u, kQuickPolls = 20u, kSlowPollUs = 2000u;
constexpr uint16_t kHciReset = 0x0c03, kHciReadLocalVersion = 0x1001, kVendorEventOpcode = 0xfc5d;
constexpr uint8_t kEvCommandComplete = 0x0e, kEvCommandStatus = 0x0f;
constexpr uint32_t kTransfersPerPoll = 16u;

uint16_t le16(const uint8_t *p) {
    return uint16_t(p[0] | p[1] << 8);
}
void copy(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0; i < n; ++i)
        dst[i] = src[i];
}
Fault fault(Io io, Fault otherwise) {
    return io == Io::kGone ? Fault::kGone : otherwise;
}

} // namespace

const char *fault_name(Fault f) noexcept {
    switch (f) {
    case Fault::kOk:
        return "ok";
    case Fault::kGone:
        return "device gone";
    case Fault::kRegisterRead:
        return "register read failed";
    case Fault::kWrongChip:
        return "not an MT7925";
    case Fault::kNoFirmware:
        return "no firmware";
    case Fault::kBadFirmware:
        return "bad firmware image";
    case Fault::kWmtSend:
        return "WMT command not sent";
    case Fault::kWmtPoll:
        return "WMT event read failed";
    case Fault::kWmtTimeout:
        return "no WMT event";
    case Fault::kWmtShort:
        return "WMT event too short";
    case Fault::kWmtOversized:
        return "WMT event too long";
    case Fault::kWmtBadEvent:
        return "not a WMT event";
    case Fault::kWmtWrongOp:
        return "WMT event for another command";
    case Fault::kSectionBusy:
        return "section stayed busy";
    case Fault::kBlockRefused:
        return "firmware block refused";
    case Fault::kEndpointReset:
        return "endpoint reset option not written";
    case Fault::kHciSend:
        return "HCI command not sent";
    case Fault::kHciTimeout:
        return "no HCI event";
    case Fault::kHciMalformed:
        return "HCI reply too short";
    case Fault::kHciStatus:
        return "HCI command failed";
    case Fault::kInterruptIn:
        return "interrupt IN failed";
    case Fault::kBulkIn:
        return "bulk IN failed";
    }
    return "unknown";
}

bool Assembler::feed(const uint8_t *&p, uint32_t &n, bool &bad) noexcept {
    bad = false;
    for (;;) {
        uint32_t need = hdr;
        if (have >= hdr) {
            need = hdr + (wide ? le16(buf + 2) : buf[1]);
            if (need > cap) {
                bad = true;
                have = 0u;
                n = 0u;
                return false;
            }
            if (have == need) return true;
        }
        if (!n) return false;
        const uint32_t take = need - have < n ? need - have : n;
        copy(buf + have, p, take);
        have += take;
        p += take;
        n -= take;
    }
}

void Driver::init(const Usb &usb, const bt::Host &host) noexcept {
    usb_ = usb;
    host_ = host;
    __atomic_store_n(&up_, false, __ATOMIC_RELEASE);
    waiting_ = 0u;
    answered_ = false;
    answer_fault_ = Fault::kOk;
    dead_ = Fault::kOk;
    event_ = {event_buf_, sizeof(event_buf_), 2u, false};
    acl_ = {acl_buf_, sizeof(acl_buf_), 4u, true};
}

Fault Driver::read_register(uint32_t reg, uint32_t &value) noexcept {
    uint8_t b[4] = {};
    uint32_t got = 0u;
    const Io io =
        usb_.control_in(usb_.ctx, kVendorIn, kReqRegister, uint16_t(reg >> 16), uint16_t(reg), b, 4u, &got);
    if (io != Io::kOk || got != 4u) return fault(io, Fault::kRegisterRead);
    value = le16(b) | uint32_t(le16(b + 2)) << 16;
    return Fault::kOk;
}

/* Sends one WMT command and polls endpoint 0 for its event. */
Fault Driver::wmt(uint8_t *cmd, size_t len, uint8_t &flag, uint16_t *status) noexcept {
    if (!len) return Fault::kBadFirmware;
    Io io = usb_.control_out(usb_.ctx, kClassOut, 0u, 0u, 0u, cmd, uint16_t(len));
    if (io != Io::kOk) return fault(io, Fault::kWmtSend);
    const uint64_t deadline = usb_.now_us(usb_.ctx) + kWmtTimeoutUs;
    uint8_t ev[kWmtEventSize];
    uint32_t got = 0u;
    for (uint32_t polls = 0u;; ++polls) {
        got = 0u;
        io = usb_.control_in(usb_.ctx, kVendorIn, kReqWmtEvent, kWmtEventValue, 0u, ev, kWmtEventSize, &got);
        if (io == Io::kGone) return Fault::kGone;
        if (io == Io::kOk && got) break;
        if (usb_.now_us(usb_.ctx) >= deadline) return io == Io::kError ? Fault::kWmtPoll : Fault::kWmtTimeout;
        usb_.sleep_us(usb_.ctx, polls < kQuickPolls ? kPollUs : kSlowPollUs);
    }
    /* event code, length, then dir, op, LE16 length, flag */
    if (got > kWmtEventSize) return Fault::kWmtOversized;
    if (got < 7u || 2u + ev[1] > got) return Fault::kWmtShort;
    if (ev[0] != kWmtEventCode) return Fault::kWmtBadEvent;
    if (ev[3] != cmd[4]) return Fault::kWmtWrongOp;
    flag = ev[6];
    if (status) *status = got >= 9u ? uint16_t(ev[7] << 8 | ev[8]) : uint16_t(0u);
    return Fault::kOk;
}

Fault Driver::download(const Firmware &fw) noexcept {
    Image img{};
    if (parse(fw.data, fw.size, img) != Err::kOk) return Fault::kBadFirmware;
    note("[Q8B-BT] firmware: %u bytes, %u section(s)\n", uint32_t(fw.size), img.sections);
    Section s{};
    for (uint32_t i = 0; i < img.sections; ++i) /* all of them before the first byte is sent */
        if (section(fw.data, fw.size, i, s) != Err::kOk) return Fault::kBadFirmware;
    uint8_t cmd[kMaxCommand];
    uint32_t blocks = 0u;
    for (uint32_t i = 0; i < img.sections; ++i) {
        (void)section(fw.data, fw.size, i, s);
        if (!s.dl_size) continue;
        uint8_t flag = 0u;
        for (uint32_t tries = 0u;; ++tries) {
            if (tries == kBusyTries) return Fault::kSectionBusy;
            const size_t len = announce(s, cmd, sizeof(cmd));
            if (const Fault f = wmt(cmd, len, flag, nullptr); f != Fault::kOk) return f;
            if (flag != kWmtBusy) break;
            usb_.sleep_us(usb_.ctx, kBusySleepUs);
        }
        if (flag == kWmtDone) {
            note("[Q8B-BT] section %u: already loaded\n", i);
            continue;
        }
        note("[Q8B-BT] section %u: %u bytes\n", i, s.dl_size);
        Chunker chunks{s.payload, s.dl_size};
        const uint8_t *data = nullptr;
        uint16_t dlen = 0u;
        uint8_t kind = 0u;
        while (chunks.next(data, dlen, kind)) {
            const size_t len = wmt_command(kWmtPatchDownload, kind, data, dlen, cmd, sizeof(cmd));
            if (const Fault f = wmt(cmd, len, flag, nullptr); f != Fault::kOk) return f;
            if (flag == kWmtBusy) return Fault::kBlockRefused;
            ++blocks;
        }
    }
    note("[Q8B-BT] firmware downloaded: %u block(s)\n", blocks);
    return Fault::kOk;
}

/* One command without parameters, then events until its Command Complete. */
Fault Driver::command(uint16_t opcode) noexcept {
    const uint8_t cmd[3] = {uint8_t(opcode), uint8_t(opcode >> 8), 0u};
    waiting_ = opcode;
    answered_ = false;
    const Io sent = usb_.control_out(usb_.ctx, kClassOut, 0u, 0u, 0u, cmd, 3u);
    if (sent != Io::kOk) return fault(sent, Fault::kHciSend);
    const uint64_t deadline = usb_.now_us(usb_.ctx) + kHciTimeoutUs;
    while (!answered_) {
        uint32_t got = 0u;
        const Io io = usb_.interrupt_in(usb_.ctx, event_rx_, sizeof(event_rx_), &got);
        if (io == Io::kGone) return Fault::kGone;
        if (io == Io::kError || (io == Io::kOk && got > sizeof(event_rx_))) return Fault::kInterruptIn;
        if (io == Io::kOk) {
            const uint8_t *p = event_rx_;
            bool bad = false;
            while (event_.feed(p, got, bad)) {
                on_event();
                event_.reset();
            }
        }
        if (!answered_) {
            if (usb_.now_us(usb_.ctx) >= deadline) return Fault::kHciTimeout;
            if (io == Io::kNone) usb_.sleep_us(usb_.ctx, 1000u);
        }
    }
    waiting_ = 0u;
    return answer_fault_;
}

void Driver::on_event() noexcept {
    const uint8_t *e = event_.buf;
    const uint32_t len = event_.have;
    if (waiting_) {
        if (e[0] == kEvCommandComplete && len >= 5u && le16(e + 3) == waiting_) {
            reply_len_ = len - 5u < sizeof(reply_) ? len - 5u : uint32_t(sizeof(reply_));
            copy(reply_, e + 5, reply_len_);
            answer_fault_ = !reply_len_ ? Fault::kHciMalformed : reply_[0] ? Fault::kHciStatus : Fault::kOk;
            answered_ = true;
            waiting_ = 0u;
        } else if (e[0] == kEvCommandStatus && len >= 6u && le16(e + 4) == waiting_ && e[2]) {
            answer_fault_ = Fault::kHciStatus;
            answered_ = true;
            waiting_ = 0u;
        } else {
            note("[Q8B-BT] event 0x%02x while waiting for 0x%04x\n", e[0], waiting_);
        }
        return;
    }
    if (!up()) return;
    if (e[0] == kEvCommandComplete && len >= 5u && le16(e + 3) == kVendorEventOpcode) return;
    deliver(bt::Packet::kEvent, e, len);
}

void Driver::on_acl() noexcept {
    /* handle values the firmware uses for its logs and dumps, not for connections */
    const uint16_t handle = le16(acl_.buf);
    if (handle == 0xfc6f || handle == 0x05ff || handle == 0x05fe || handle == 0x2efd) return;
    deliver(bt::Packet::kAcl, acl_.buf, acl_.have);
}

void Driver::deliver(bt::Packet type, const uint8_t *data, uint32_t len) noexcept {
    if (host_.received) host_.received(host_.ctx, type, data, len);
}

Fault Driver::steps(FirmwareFn firmware) noexcept {
    uint32_t chip = 0u, version = 0u, flavor = 0u;
    if (const Fault f = read_register(kRegChipId, chip); f != Fault::kOk) return f;
    if (const Fault f = read_register(kRegFwVersion, version); f != Fault::kOk) return f;
    if (const Fault f = read_register(kRegFlavor, flavor); f != Fault::kOk) return f;
    note("[Q8B-BT] chip 0x%x, firmware version 0x%x\n", chip, version);
    note("[Q8B-BT] firmware flavor register 0x%x\n", flavor);
    char name[64];
    if (!firmware_name(chip, version, name, sizeof(name))) return Fault::kWrongChip;
    const Firmware fw = firmware ? firmware(name) : Firmware{nullptr, 0u};
    if (!fw.data || !fw.size) return Fault::kNoFirmware;
    if (const Fault f = download(fw); f != Fault::kOk) return f;
    usb_.sleep_us(usb_.ctx, kActivationUs);

    uint8_t word[4] = {uint8_t(kEpResetInOut), uint8_t(kEpResetInOut >> 8), uint8_t(kEpResetInOut >> 16),
                       uint8_t(kEpResetInOut >> 24)};
    const Io io = usb_.control_out(usb_.ctx, kUhwOut, kReqUhwWrite, uint16_t(kRegEpReset >> 16),
                                   uint16_t(kRegEpReset), word, 4u);
    if (io != Io::kOk) return fault(io, Fault::kEndpointReset);

    uint8_t cmd[16];
    const uint8_t on = 1u;
    uint8_t flag = 0u;
    uint16_t status = 0u;
    const size_t len = wmt_command(kWmtFuncCtrl, 0u, &on, 1u, cmd, sizeof(cmd));
    if (const Fault f = wmt(cmd, len, flag, &status); f != Fault::kOk) return f;
    /* Only logged: what the chip puts here on success is unknown, the HCI reset is the test. */
    note("[Q8B-BT] function enable answered: flag 0x%x, status 0x%x\n", flag, status);

    if (const Fault f = command(kHciReset); f != Fault::kOk) return f;
    note("[Q8B-BT] HCI reset answered\n");
    if (const Fault f = command(kHciReadLocalVersion); f != Fault::kOk) return f;
    /* status, HCI version, revision, LMP version, manufacturer, LMP subversion */
    if (reply_len_ < 9u) return Fault::kHciMalformed;
    note("[Q8B-BT] local version: HCI 0x%x, manufacturer 0x%x\n", reply_[1], le16(reply_ + 5));
    note("[Q8B-BT] HCI revision 0x%x, LMP subversion 0x%x\n", le16(reply_ + 2), le16(reply_ + 7));
    return Fault::kOk;
}

Fault Driver::bring_up(FirmwareFn firmware) noexcept {
    const Fault f = steps(firmware);
    waiting_ = 0u;
    if (f != Fault::kOk) {
        dead_ = f;
        return f;
    }
    __atomic_store_n(&up_, true, __ATOMIC_RELEASE);
    if (host_.ready) host_.ready(host_.ctx, true);
    return f;
}

void Driver::down() noexcept {
    if (!up()) return;
    __atomic_store_n(&up_, false, __ATOMIC_RELEASE);
    if (host_.ready) host_.ready(host_.ctx, false);
}

Fault Driver::poll() noexcept {
    if (dead_ != Fault::kOk) return dead_;
    for (int bulk = 0; bulk < 2; ++bulk) {
        Assembler &a = bulk ? acl_ : event_;
        uint8_t *const rx = bulk ? acl_rx_ : event_rx_;
        const uint32_t cap = bulk ? kAclTransfer : kEventTransfer;
        for (uint32_t i = 0; i < kTransfersPerPoll; ++i) {
            uint32_t got = 0u;
            const Io io =
                bulk ? usb_.bulk_in(usb_.ctx, rx, cap, &got) : usb_.interrupt_in(usb_.ctx, rx, cap, &got);
            if (io == Io::kNone) break;
            if (io != Io::kOk || got > cap) {
                dead_ = fault(io, bulk ? Fault::kBulkIn : Fault::kInterruptIn);
                down();
                return dead_;
            }
            const uint8_t *p = rx;
            bool bad = false;
            while (a.feed(p, got, bad)) {
                bulk ? on_acl() : on_event();
                a.reset();
            }
            if (bad) note("[Q8B-BT] oversized packet dropped (bulk %u)\n", uint32_t(bulk));
        }
    }
    return Fault::kOk;
}

bool Driver::send(bt::Packet type, const uint8_t *data, size_t len) noexcept {
    if (!up()) return false;
    if (type == bt::Packet::kCommand && data && len >= 3u && len <= kMaxCommand && len == 3u + data[2])
        return usb_.control_out(usb_.ctx, kClassOut, 0u, 0u, 0u, data, uint16_t(len)) == Io::kOk;
    if (type == bt::Packet::kAcl && data && len >= 4u && len <= kMaxAcl && len == 4u + le16(data + 2))
        return usb_.bulk_out(usb_.ctx, data, uint32_t(len)) == Io::kOk;
    note("[Q8B-BT] cannot send packet type %u of %u bytes: dropped\n", uint32_t(type), uint32_t(len));
    return true;
}

Layout find_layout(const uint8_t *cfg, uint32_t len, LogFn log, void *ctx) noexcept {
    Layout out{}, cur{};
    bool ours = false;
    Endpoint *last = nullptr;
    auto close = [&]() noexcept {
        if (ours && !out.found && cur.interrupt_in.address && cur.bulk_in.address && cur.bulk_out.address) {
            out = cur;
            out.found = true;
        }
        ours = false;
    };
    for (uint32_t pos = 0u; pos + 2u <= len;) {
        const uint8_t *d = cfg + pos;
        const uint32_t dlen = d[0];
        if (dlen < 2u || dlen > len - pos) break;
        pos += dlen;
        if (d[1] == 0x04u && dlen >= 9u) { /* interface */
            close();
            cur = {};
            cur.interface_number = d[2];
            ours = d[3] == 0u && d[5] == 0xe0u && d[6] == 0x01u && d[7] == 0x01u;
            last = nullptr;
            if (log) {
                log(ctx, "[Q8B-BT] if 0x%x alt 0x%x\n", d[2], d[3]);
                log(ctx, "[Q8B-BT]   class 0x%06x, %u endpoint(s)\n", uint32_t(d[5]) << 16 | d[6] << 8 | d[7],
                    d[4]);
            }
        } else if (d[1] == 0x05u && dlen >= 7u) { /* endpoint */
            const Endpoint ep{d[2], d[6], uint16_t(le16(d + 4) & 0x7ffu), 0u};
            const uint8_t kind = d[3] & 0x3u;
            const bool in = (d[2] & 0x80u) != 0u;
            if (log) {
                log(ctx, "[Q8B-BT]   ep 0x%02x attributes 0x%x\n", d[2], d[3]);
                log(ctx, "[Q8B-BT]     max packet %u, interval %u\n", ep.mps, ep.interval);
            }
            last = nullptr;
            if (!ours || !(d[2] & 0x0fu) || !ep.mps) continue; /* number 0 is the control endpoint */
            if (kind == 3u && in) last = &cur.interrupt_in;
            if (kind == 2u) last = in ? &cur.bulk_in : &cur.bulk_out;
            if (last) *last = ep;
        } else if (d[1] == 0x30u && dlen >= 6u && last) { /* SuperSpeed companion */
            last->burst = d[2] & 0x0fu;
            last = nullptr;
        }
    }
    close();
    return out;
}

bool parse_fw_place(const uint8_t reg[16], uint64_t &pa, size_t &size) noexcept {
    uint64_t a = 0u, n = 0u;
    for (int i = 7; i >= 0; --i) {
        a = a << 8 | reg[i];
        n = n << 8 | reg[8 + i];
    }
    if (!a || (a & 0x3fffu) || !n || n > kMaxFirmwareSize || a + n < a) return false;
    pa = a;
    size = size_t(n);
    return true;
}

bool file_is(const char file[kFileNameSize], const char *path) noexcept {
    const char *name = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/') name = p + 1;
    for (uint32_t i = 0u; i < kFileNameSize; ++i) {
        if (file[i] != name[i]) return false;
        if (!file[i]) return true;
    }
    return false;
}

bool known_device(uint16_t vid, uint16_t pid) noexcept {
    if (vid == 0x0e8d) return true;
    static constexpr uint32_t kIds[] = {
        0x0489e0fa, 0x0489e10f, 0x0489e110, 0x0489e111, 0x0489e113, 0x0489e116, 0x0489e118,
        0x0489e11e, 0x0489e124, 0x0489e139, 0x0489e13a, 0x0489e14e, 0x0489e14f, 0x0489e150,
        0x0489e151, 0x13d33588, 0x13d33602, 0x13d33603, 0x13d33604, 0x13d33608, 0x13d33609,
        0x13d33613, 0x13d33625, 0x13d33627, 0x13d33628, 0x13d33630, 0x13d33631, 0x2c7c7009,
    };
    const uint32_t id = uint32_t(vid) << 16 | pid;
    for (const uint32_t k : kIds)
        if (k == id) return true;
    return false;
}

} // namespace malum::mt7925bt
