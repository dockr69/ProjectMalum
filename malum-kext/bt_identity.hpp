#pragma once
/* What the Q8B port answers in the controller's place, and what it writes to the log. macOS talks to a Broadcom
 * chip on the Pi 5; the controller here is a MediaTek MT7925, which must not get Broadcom's vendor commands
 * (their numbers may mean something else to it). Which commands bluetoothd really needs, and with what answer,
 * is unproven: change kVendorRules after reading the [Q8B-BT] lines of a board run. Free of kernel calls. */
#include <stddef.h>
#include <stdint.h>

namespace malum::bt::q8b {

enum class Action : uint8_t { kAnswer, kPass };

struct Rule {
    uint16_t opcode;
    Action action;
    uint8_t status;
    uint8_t count; /* return parameters after the status */
    uint8_t ret[8];
};

/* 0xfc79 and the two BlueTool probes are the Pi 5 driver's answers. The others succeed without doing anything:
 * they set up a Broadcom UART, firmware, address or voice route, which have no counterpart here. */
inline constexpr Rule kVendorRules[] = {
    {0xfc01u, Action::kAnswer, 0, 0, {}},                    /* write BD_ADDR: the chip keeps its own */
    {0xfc18u, Action::kAnswer, 0, 0, {}},                    /* UART baud rate */
    {0xfc1cu, Action::kAnswer, 0, 0, {}},                    /* write SCO route */
    {0xfc1du, Action::kAnswer, 0, 5, {1, 0, 0, 0, 0}},       /* read SCO route: over HCI (assumed layout) */
    {0xfc27u, Action::kAnswer, 0, 0, {}},                    /* sleep mode */
    {0xfc2eu, Action::kAnswer, 0, 0, {}},                    /* download mode */
    {0xfc4cu, Action::kAnswer, 0, 0, {}},                    /* write RAM */
    {0xfc4eu, Action::kAnswer, 0, 0, {}},                    /* launch RAM */
    {0xfc79u, Action::kAnswer, 0, 6, {0x5c, 0, 0, 0, 0, 0}}, /* verbose config: chip ID 0x5c */
};
/* Any other vendor command: Unknown HCI Command, as from a chip that lacks it. */
inline constexpr Rule kUnlistedVendor = {0u, Action::kAnswer, 0x01u, 0, {}};

/* Only while BlueTool holds the port: with these its firmware check ends without writing anything. */
inline constexpr Rule kBlueToolRules[] = {
    {0x0c03u, Action::kAnswer, 0, 0, {}},
    {0x1001u, Action::kAnswer, 0, 8, {0x08, 0, 0, 0x08, 0x0f, 0, 0x86, 0}},
};

inline constexpr bool is_vendor(uint16_t opcode) noexcept {
    return (opcode >> 10) == 0x3fu;
}

/* The answer to give, or nullptr: the command goes to the controller. */
inline const Rule *decide(uint16_t opcode, bool bluetool) noexcept {
    if (bluetool)
        for (const Rule &r : kBlueToolRules)
            if (r.opcode == opcode) return &r;
    if (!is_vendor(opcode)) return nullptr;
    const Rule *rule = &kUnlistedVendor;
    for (const Rule &r : kVendorRules)
        if (r.opcode == opcode) rule = &r;
    return rule->action == Action::kAnswer ? rule : nullptr;
}

inline constexpr uint32_t kMaxAnswer = 6u + 8u;

/* A Command Complete event without the H4 type byte. */
inline uint32_t build_complete(const Rule &rule, uint16_t opcode, uint8_t (&out)[kMaxAnswer]) noexcept {
    out[0] = 0x0eu;
    out[1] = static_cast<uint8_t>(4u + rule.count);
    out[2] = 1u; /* one more command may be sent */
    out[3] = static_cast<uint8_t>(opcode);
    out[4] = static_cast<uint8_t>(opcode >> 8);
    out[5] = rule.status;
    for (uint32_t i = 0; i < rule.count; ++i)
        out[6u + i] = rule.ret[i];
    return 6u + rule.count;
}

/* One log line. */
struct Note {
    enum Kind : uint8_t {
        kVendor,  /* a vendor command; bytes: its parameters */
        kError,   /* the controller refused a command */
        kVersion, /* its answer to Read Local Version; bytes: status and version */
    };
    Kind kind;
    bool answered, bluetool;
    uint8_t status;
    uint16_t opcode;
    uint16_t total; /* parameter bytes; `size` of them are kept */
    uint8_t size;
    uint8_t bytes[32];
};

inline constexpr uint32_t kNotesPerOpcode = 4u; /* lines for one vendor command */
inline constexpr uint32_t kVendorNotes = 200u;
inline constexpr uint32_t kErrorNotes = 64u;
inline constexpr uint32_t kVersionNotes = 4u;

/* Bounds the log and holds its lines until the worker prints them. */
class NoteLog {
  public:
    void vendor(uint16_t opcode, const uint8_t *params, uint32_t count, bool answered, uint8_t status,
                bool bluetool) noexcept {
        if (vendor_ >= kVendorNotes || !first_few(opcode)) return;
        ++vendor_;
        push(Note::kVendor, opcode, params, count, answered, status, bluetool);
    }
    void error(uint16_t opcode, uint8_t status) noexcept {
        if (errors_ >= kErrorNotes) return;
        ++errors_;
        push(Note::kError, opcode, nullptr, 0u, false, status, false);
    }
    void version(const uint8_t *ret, uint32_t count) noexcept {
        if (versions_ >= kVersionNotes) return;
        ++versions_;
        push(Note::kVersion, 0x1001u, ret, count, false, 0u, false);
    }
    bool take(Note &out) noexcept {
        if (!count_) return false;
        out = ring_[head_];
        head_ = (head_ + 1u) % kRing;
        --count_;
        return true;
    }

  private:
    static constexpr uint32_t kRing = 32u, kOpcodes = 64u;
    Note ring_[kRing];
    uint32_t head_, count_, vendor_, errors_, versions_, opcodes_;
    uint16_t opcode_[kOpcodes];
    uint8_t lines_[kOpcodes];

    bool first_few(uint16_t opcode) noexcept {
        for (uint32_t i = 0; i < opcodes_; ++i)
            if (opcode_[i] == opcode) {
                if (lines_[i] >= kNotesPerOpcode) return false;
                ++lines_[i];
                return true;
            }
        if (opcodes_ < kOpcodes) {
            opcode_[opcodes_] = opcode;
            lines_[opcodes_++] = 1u;
        }
        return true;
    }
    /* A full ring drops the new line: the first ones say the most. */
    void push(Note::Kind kind, uint16_t opcode, const uint8_t *bytes, uint32_t count, bool answered,
              uint8_t status, bool bluetool) noexcept {
        if (count_ >= kRing) return;
        Note &n = ring_[(head_ + count_) % kRing];
        n.kind = kind;
        n.answered = answered;
        n.bluetool = bluetool;
        n.status = status;
        n.opcode = opcode;
        n.total = static_cast<uint16_t>(count);
        n.size = static_cast<uint8_t>(count < sizeof(n.bytes) ? count : sizeof(n.bytes));
        for (uint32_t i = 0; i < n.size; ++i)
            n.bytes[i] = bytes[i];
        ++count_;
    }
};

} // namespace malum::bt::q8b
