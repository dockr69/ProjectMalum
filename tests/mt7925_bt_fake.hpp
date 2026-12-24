// A fake MT7925 for tests/mt7925_bt.cpp: registers, WMT download with acknowledgements, HCI reset and version.
#pragma once
#include "mt7925_bt.hpp"

#include <cstring>
#include <deque>
#include <string>
#include <vector>

namespace fake {

using namespace malum;
using namespace malum::mt7925bt;
using Bytes = std::vector<uint8_t>;

struct Device {
    uint32_t chip = 0x7925, fw_version = 0x0, flavor = 0x0;
    // faults
    bool mute_wmt = false, mute_hci = false, short_register = false;
    int wmt_event_len = -1;        // cut or pad every WMT event to this many bytes
    int wmt_wrong_op = 0;
    int section_status = 0;        // flag of the answer to a section announcement: 0 load, 1 busy, 2 done
    int busy_polls = 0;            // that many "busy" answers before section_status
    int block_status = 0;          // flag of the answer to a data block
    uint8_t hci_status = 0;
    bool command_status = false;   // answer HCI commands with a Command Status event
    int unplug_after_commands = -1;
    bool gone = false;
    int empty_polls = 1;           // WMT polls that find nothing before the event is there
    uint32_t event_mps = 16;
    int tx_slots = 4;

    // what happened
    std::vector<std::string> trace;
    std::vector<Bytes> announces;
    std::vector<uint8_t> loaded;   // data blocks, concatenated
    std::vector<int> flags;
    std::vector<Bytes> acl_out, commands;
    std::deque<Bytes> events, acls; // transfers waiting on the IN endpoints
    Bytes wmt_event;
    int polls_left = 0;
    uint64_t clock = 0;
    int command_count = 0;
    std::string log;

    // received by the host side
    std::vector<std::pair<bt::Packet, Bytes>> received;
    std::vector<bool> ready;

    void event_in(const Bytes &e) {
        for (size_t at = 0; at < e.size(); at += event_mps)
            events.emplace_back(e.begin() + at, e.begin() + std::min(e.size(), at + event_mps));
    }

    void wmt(const Bytes &c) {
        const uint8_t op = c[4], flag = c[7];
        const Bytes data(c.begin() + 8, c.end());
        uint8_t status = 0;
        if (op == kWmtPatchDownload && flag == 0) {
            announces.push_back(data);
            trace.push_back("announce");
            status = uint8_t(busy_polls > 0 ? (--busy_polls, 1) : section_status);
        } else if (op == kWmtPatchDownload) {
            loaded.insert(loaded.end(), data.begin(), data.end());
            flags.push_back(flag);
            status = uint8_t(block_status);
        } else if (op == 6) {
            trace.push_back(data == Bytes{1} && flag == 0 ? "enable" : "bad-func-ctrl");
        }
        wmt_event = {0xe4, 5, 2, uint8_t(op + wmt_wrong_op), 1, 0, status};
        if (op == 6) wmt_event = {0xe4, 7, 2, uint8_t(op + wmt_wrong_op), 3, 0, 0, 0x04, 0x04};
        if (wmt_event_len >= 0) wmt_event.resize(size_t(wmt_event_len), 0);
        polls_left = empty_polls;
    }

    void hci(const Bytes &c) {
        const uint16_t opcode = uint16_t(c[0] | c[1] << 8);
        if (opcode == 0xfc6f) return wmt(c);
        commands.push_back(c);
        trace.push_back(opcode == 0x0c03 ? "reset" : opcode == 0x1001 ? "version" : "command");
        if (mute_hci) return;
        if (command_status) return event_in({0x0f, 4, hci_status, 1, c[0], c[1]});
        if (opcode == 0x0c03) event_in({0x0e, 4, 1, c[0], c[1], hci_status});
        if (opcode == 0x1001)
            event_in({0x0e, 12, 1, c[0], c[1], hci_status, 13, 0x34, 0x12, 13, 70, 0, 0x78, 0x56});
    }

    static Device &of(void *p) { return *static_cast<Device *>(p); }

    static Io control_in(void *p, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t *data,
                         uint16_t len, uint32_t *got) {
        Device &d = of(p);
        if (d.gone) return Io::kGone;
        if (type == 0xc0 && req == 0x63) {
            const uint32_t reg = uint32_t(value) << 16 | index;
            const uint32_t v = reg == 0x70010200 ? d.chip : reg == 0x80021004 ? d.fw_version : d.flavor;
            for (int i = 0; i < 4 && i < len; ++i) data[i] = uint8_t(v >> (8 * i));
            *got = d.short_register ? 2 : 4;
            return Io::kOk;
        }
        if (type == 0xc0 && req == 1 && value == 0x30) {
            *got = 0;
            if (d.mute_wmt || d.wmt_event.empty()) return Io::kOk;
            if (d.polls_left > 0) {
                --d.polls_left;
                return Io::kOk;
            }
            *got = uint32_t(d.wmt_event.size());
            std::memcpy(data, d.wmt_event.data(), std::min<size_t>(len, d.wmt_event.size()));
            d.wmt_event.clear();
            return Io::kOk;
        }
        return Io::kError;
    }

    static Io control_out(void *p, uint8_t type, uint8_t req, uint16_t value, uint16_t index, const uint8_t *data,
                          uint16_t len) {
        Device &d = of(p);
        if (d.unplug_after_commands >= 0 && d.command_count++ >= d.unplug_after_commands) d.gone = true;
        if (d.gone) return Io::kGone;
        if (type == 0x5e && req == 2) {
            const bool ok = value == 0x7401 && index == 0x1890 && len == 4 && data[0] == 1 && data[2] == 1;
            d.trace.push_back(ok ? "ep-reset" : "bad-uhw-write");
            return Io::kOk;
        }
        if (type != 0x20 || req != 0 || value != 0 || index != 0 || len < 3) return Io::kError;
        d.hci(Bytes(data, data + len));
        return Io::kOk;
    }

    static Io take(Device &d, std::deque<Bytes> &q, uint8_t *data, uint32_t cap, uint32_t *got) {
        if (d.gone) return Io::kGone;
        if (q.empty()) return Io::kNone;
        *got = uint32_t(q.front().size());
        std::memcpy(data, q.front().data(), std::min<size_t>(cap, q.front().size()));
        q.pop_front();
        return Io::kOk;
    }
    static Io interrupt_in(void *p, uint8_t *data, uint32_t cap, uint32_t *got) {
        return take(of(p), of(p).events, data, cap, got);
    }
    static Io bulk_in(void *p, uint8_t *data, uint32_t cap, uint32_t *got) {
        return take(of(p), of(p).acls, data, cap, got);
    }
    static Io bulk_out(void *p, const uint8_t *data, uint32_t len) {
        Device &d = of(p);
        if (d.gone) return Io::kGone;
        if (d.tx_slots <= 0) return Io::kNone;
        --d.tx_slots;
        d.acl_out.emplace_back(data, data + len);
        return Io::kOk;
    }
    static void sleep_us(void *p, uint32_t us) { of(p).clock += us; }
    static uint64_t now_us(void *p) { return of(p).clock += 10; }
    static void note(void *p, const char *fmt, uint32_t a, uint32_t b) {
        char line[200];
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
        std::snprintf(line, sizeof(line), fmt, a, b);
#pragma GCC diagnostic pop
        of(p).log += line;
    }
    static void on_received(void *p, bt::Packet type, const uint8_t *data, size_t len) {
        of(p).received.emplace_back(type, Bytes(data, data + len));
    }
    static void on_ready(void *p, bool up) { of(p).ready.push_back(up); }

    Usb usb() { return {this, control_in, control_out, interrupt_in, bulk_in, bulk_out, sleep_us, now_us, note}; }
    bt::Host host() { return {this, on_received, on_ready}; }
};

}  // namespace fake
