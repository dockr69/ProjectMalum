// SPDX-License-Identifier: MIT
/* Host tests for the Q8B Bluetooth serial port (bt_port_core.hpp) and its identity layer (bt_identity.hpp).
 * The port's OS hooks are fakes: "sleeping" runs a step given by the test, which stands for the other threads. */

#include "bt_port_core.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

using namespace malum::bt;
using namespace malum::bt::q8b;
namespace serial = malum::serial;
using Bytes = std::vector<uint8_t>;

#define CHECK(x)                                                                                              \
    do {                                                                                                      \
        if (!(x)) {                                                                                           \
            std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                                      \
            std::exit(1);                                                                                     \
        }                                                                                                     \
    } while (0)

namespace {

struct FakeOs {
    bool held = false;
    int kicks = 0, wakes = 0;
    std::function<void()> asleep; /* what the other threads do while one sleeps; none: interrupted */
    void lock() {
        CHECK(!held);
        held = true;
    }
    void unlock() {
        CHECK(held);
        held = false;
    }
    void wake(const void *) { ++wakes; }
    bool sleep(const void *) {
        CHECK(held);
        if (!asleep) return false;
        auto act = asleep;
        held = false;
        act();
        CHECK(!held);
        held = true;
        return true;
    }
    void nap(const void *, uint32_t) { CHECK(held); }
};

struct Chip {
    std::vector<Bytes> got; /* H4 type byte, then the packet */
    bool full = false;
    std::function<void()> during;
    FakeOs *os = nullptr;
    static bool send(void *ctx, Packet type, const uint8_t *data, size_t len) {
        auto *c = static_cast<Chip *>(ctx);
        CHECK(!c->os->held); /* send() may block and may call back */
        Bytes p{static_cast<uint8_t>(type)};
        p.insert(p.end(), data, data + len);
        if (c->during) {
            auto act = c->during;
            c->during = nullptr;
            act();
        }
        if (c->full) return false;
        c->got.push_back(p);
        return true;
    }
};

struct Rig {
    std::unique_ptr<Port<FakeOs>> port = std::make_unique<Port<FakeOs>>();
    Chip chip;

    explicit Rig(bool up = true) {
        chip.os = &port->os();
        port->connect(Controller{&chip, Chip::send});
        if (up) port->ready(true);
    }
    void open(bool bluetool = false) {
        CHECK(port->acquire(false, bluetool) == Status::kOk);
        CHECK(port->execute_event(serial::kPdEActive, 1) == Status::kOk);
    }
    void run() {
        for (int i = 0; i < 100000; ++i)
            if (port->step() != Step::kWorked) return;
        CHECK(!"the worker never settles");
    }
    uint32_t write(const Bytes &b, bool sleep = false) {
        uint32_t n = 0;
        CHECK(port->enqueue_data(b.data(), static_cast<uint32_t>(b.size()), &n, sleep) == Status::kOk);
        return n;
    }
    Bytes read(uint32_t chunk = 4096) {
        Bytes all, buf(chunk);
        for (;;) {
            uint32_t n = 0;
            CHECK(port->dequeue_data(buf.data(), chunk, &n, 0) == Status::kOk);
            if (!n) return all;
            all.insert(all.end(), buf.begin(), buf.begin() + n);
        }
    }
    void from_chip(Packet t, const Bytes &b) { port->received(t, b.data(), b.size()); }
    std::vector<Note> notes() {
        std::vector<Note> all;
        Note n;
        while (port->take_note(n))
            all.push_back(n);
        return all;
    }
};

Bytes command(uint16_t op, const Bytes &params = {}) {
    Bytes p{1, static_cast<uint8_t>(op), static_cast<uint8_t>(op >> 8), static_cast<uint8_t>(params.size())};
    p.insert(p.end(), params.begin(), params.end());
    return p;
}
Bytes acl(uint16_t len, uint8_t fill = 0x5a) {
    Bytes p{2, 0x40, 0x20, static_cast<uint8_t>(len), static_cast<uint8_t>(len >> 8)};
    p.insert(p.end(), len, fill);
    return p;
}
Bytes cat(std::initializer_list<Bytes> parts) {
    Bytes all;
    for (const auto &p : parts)
        all.insert(all.end(), p.begin(), p.end());
    return all;
}
Bytes tail(const Bytes &p) {
    return Bytes(p.begin() + 1, p.end());
}
Bytes complete(uint16_t op, const Bytes &ret) {
    Bytes e{4, 0x0e, static_cast<uint8_t>(3 + ret.size()), 1, static_cast<uint8_t>(op),
            static_cast<uint8_t>(op >> 8)};
    e.insert(e.end(), ret.begin(), ret.end());
    return e;
}
const Bytes kReset = command(0x0c03);
const Bytes kResetDone = complete(0x0c03, {0});
const Bytes kHardwareError{4, 0x10, 1, 0};

void framing() {
    const std::vector<Bytes> packets{kReset,
                                     command(0x2006, Bytes(15, 7)),
                                     acl(0),
                                     acl(27),
                                     {3, 0x40, 0x00, 3, 1, 2, 3},
                                     {5, 0x40, 0x00, 4, 0x00, 1, 2, 3, 4},
                                     command(0x200c, {1, 0})};
    Bytes stream;
    for (const auto &p : packets)
        stream.insert(stream.end(), p.begin(), p.end());
    for (size_t split = 0; split <= stream.size(); ++split) {
        Rig r;
        r.open();
        r.write(Bytes(stream.begin(), stream.begin() + split));
        r.run();
        r.write(Bytes(stream.begin() + split, stream.end()));
        r.run();
        CHECK(r.chip.got == packets);
    }
    for (size_t chunk : {1u, 2u, 3u, 5u, 11u}) {
        Rig r;
        r.open();
        for (size_t at = 0; at < stream.size(); at += chunk) {
            r.write(Bytes(stream.begin() + at, stream.begin() + std::min(at + chunk, stream.size())));
            r.run();
        }
        CHECK(r.chip.got == packets);
    }
    /* The other direction: the type byte comes back, whatever the reader's buffer. */
    for (uint32_t chunk : {1u, 3u, 4096u}) {
        Rig r;
        r.open();
        r.from_chip(Packet::kEvent, tail(kResetDone));
        r.from_chip(Packet::kAcl, tail(acl(9)));
        r.from_chip(Packet::kSco, {0x40, 0x00, 1, 9});
        r.from_chip(Packet::kIso, {0x40, 0x00, 1, 0x00, 9});
        CHECK(r.read(chunk) == cat({kResetDone, acl(9), {3, 0x40, 0x00, 1, 9}, {5, 0x40, 0x00, 1, 0, 9}}));
        CHECK(r.port->next_event() == serial::kPdEEoq);
        CHECK(r.port->get_state() & serial::kPdSRxqEmpty);
    }
}

void full_tx() {
    Rig r;
    r.open();
    r.chip.full = true;
    std::vector<Bytes> sent;
    Bytes stream;
    for (int i = 0; i < 40; ++i) {
        sent.push_back(acl(1021, static_cast<uint8_t>(i)));
        stream.insert(stream.end(), sent.back().begin(), sent.back().end());
    }
    const uint32_t first = r.write(stream);
    CHECK(first > 0 && first < stream.size());
    CHECK(r.port->get_state() & serial::kPdSTxqFull);
    CHECK(r.port->step() == Step::kWorked || r.port->step() == Step::kRetry);
    while (r.port->step() == Step::kWorked) {}
    CHECK(r.port->step() == Step::kRetry && r.chip.got.empty());
    /* A writer that may sleep gets everything through once the controller takes packets again. */
    r.chip.full = false;
    r.port->os().asleep = [&] { r.run(); };
    CHECK(r.write(Bytes(stream.begin() + first, stream.end()), true) == stream.size() - first);
    r.run();
    CHECK(r.chip.got == sent);
    CHECK(r.port->get_state() & serial::kPdSTxqEmpty);
    /* Interrupted while waiting: what was taken is reported. */
    r.chip.full = true;
    r.port->os().asleep = nullptr;
    uint32_t n = 0;
    CHECK(r.port->enqueue_data(stream.data(), static_cast<uint32_t>(stream.size()), &n, true) ==
          Status::kAborted);
    CHECK(n > 0 && n < stream.size());
}

void full_rx() {
    Rig r;
    r.open();
    const Bytes data = acl(1021);
    for (int i = 0; i < 100; ++i)
        r.from_chip(Packet::kAcl, tail(data));
    CHECK(r.port->dropped() > 0);
    r.from_chip(Packet::kEvent, tail(kResetDone)); /* room is kept for events */
    const Bytes all = r.read(777);
    CHECK((all.size() - kResetDone.size()) % data.size() == 0); /* whole packets or nothing */
    for (size_t at = 0; at + kResetDone.size() < all.size(); at += data.size())
        CHECK(Bytes(all.begin() + at, all.begin() + at + data.size()) == data);
    CHECK(Bytes(all.end() - kResetDone.size(), all.end()) == kResetDone);
    /* Events fill up too; an answer to a vendor command then waits instead of getting lost. */
    for (int i = 0; i < 6000; ++i)
        r.from_chip(Packet::kEvent, tail(kResetDone));
    r.write(command(0xfc4e, {0, 0, 0, 0}));
    r.run();
    const Bytes rest = r.read();
    CHECK(rest.size() % kResetDone.size() == 0);
    r.run();
    CHECK(r.read() == complete(0xfc4e, {0}));
    /* The unplug report always fits. */
    for (int i = 0; i < 6000; ++i)
        r.from_chip(Packet::kEvent, tail(kResetDone));
    r.port->ready(false);
    const Bytes last = r.read();
    CHECK(Bytes(last.end() - 4, last.end()) == kHardwareError);
}

void reopen() {
    Rig r;
    CHECK(r.port->execute_event(serial::kPdETxqFlush, 0) == Status::kNotOpen);
    uint32_t n = 0;
    CHECK(r.port->enqueue_data(kReset.data(), 4, &n, false) == Status::kNotOpen);
    r.open();
    CHECK(r.port->acquire(false, false) == Status::kExclusive);
    r.write({1, 0x03}); /* half a command */
    r.run();
    r.from_chip(Packet::kEvent, tail(kResetDone));
    CHECK(r.port->release() == Status::kOk && r.port->release() == Status::kNotOpen);
    r.from_chip(Packet::kEvent, tail(kResetDone)); /* nobody holds the port */
    r.open();
    CHECK(r.read().empty());
    r.write(kReset);
    r.run();
    CHECK(r.chip.got.size() == 1 && r.chip.got[0] == kReset);
    /* Closed while the controller takes a packet: nothing of the old client is left, the new one is served. */
    r.chip.got.clear();
    r.chip.full = true;
    r.chip.during = [&] {
        CHECK(r.port->release() == Status::kOk);
        r.open();
        r.write(command(0x1001));
    };
    r.write(command(0x0c01, Bytes(8, 1)));
    r.port->step();
    r.chip.full = false;
    r.run();
    CHECK(r.chip.got.size() == 1 && r.chip.got[0] == command(0x1001));
    /* A sleeping reader and a sleeping second client see the close. */
    r.port->os().asleep = [&] { r.port->release(); };
    uint8_t buf[8];
    CHECK(r.port->dequeue_data(buf, sizeof(buf), &n, 1) == Status::kNotOpen);
    r.open();
    CHECK(r.port->acquire(true, false) == Status::kOk); /* released while waiting */
    r.port->os().asleep = nullptr;
    CHECK(r.port->acquire(true, false) == Status::kAborted);
    CHECK(r.port->execute_event(serial::kPdEActive, 1) == Status::kOk);
    CHECK(r.port->dequeue_data(buf, sizeof(buf), &n, 1) == Status::kAborted);
    uint32_t state = 0;
    CHECK(r.port->watch_state(&state, serial::kPdSRxqEmpty) == Status::kAborted);
    state = serial::kPdSRxqEmpty;
    CHECK(r.port->watch_state(&state, serial::kPdSRxqEmpty) == Status::kOk);
    r.port->os().asleep = [&] { r.from_chip(Packet::kEvent, tail(kResetDone)); };
    CHECK(r.port->dequeue_data(buf, sizeof(buf), &n, 7) == Status::kOk && n == 7);
    uint32_t event = 0, data = 0;
    r.port->os().asleep = [&] { r.from_chip(Packet::kEvent, tail(kResetDone)); };
    CHECK(r.port->dequeue_event(&event, &data, true) == Status::kOk);
    CHECK(event == serial::kPdEValidDataByte && data == 4);
}

void waiting_across() {
    /* A writer asleep while the port is closed and opened again must not write into the new session. */
    Rig r;
    r.open();
    r.chip.full = true;
    Bytes stream;
    for (int i = 0; i < 20; ++i) {
        const Bytes p = acl(1021);
        stream.insert(stream.end(), p.begin(), p.end());
    }
    r.port->os().asleep = [&] {
        r.port->release();
        r.open();
    };
    uint32_t n = 0;
    CHECK(r.port->enqueue_data(stream.data(), static_cast<uint32_t>(stream.size()), &n, true) ==
          Status::kNotOpen);
    r.chip.full = false;
    r.run();
    CHECK(r.chip.got.empty());
    uint8_t buf[8];
    r.port->os().asleep = [&] {
        r.port->release();
        r.open();
        r.from_chip(Packet::kEvent, tail(kResetDone));
    };
    CHECK(r.port->dequeue_data(buf, sizeof(buf), &n, 1) == Status::kNotOpen && n == 0);
    CHECK(r.read() == kResetDone);
    /* Waiting for the transmitter to drain ends when it has. */
    r.write(kReset);
    int before = 0;
    r.port->os().asleep = [&] {
        before = r.port->os().wakes;
        r.run();
        CHECK(r.port->os().wakes > before);
    };
    uint32_t state = 0;
    CHECK(r.port->watch_state(&state, serial::kPdSTxBusy) == Status::kOk);
}

/* Unplugged in the middle of a write: the stream keeps its framing. */
void unplug_mid_packet() {
    Rig r;
    r.open();
    const Bytes data = acl(100);
    r.write(Bytes(data.begin(), data.begin() + 10));
    r.run();
    r.port->ready(false);
    r.write(Bytes(data.begin() + 10, data.end()));
    r.run();
    r.port->ready(true);
    r.write(kReset);
    r.run();
    CHECK(r.chip.got.size() == 1 && r.chip.got[0] == kReset && r.port->bad_bytes() == 0);
}

void unplug() {
    Rig cold(false);
    CHECK(!cold.port->take_publish());
    CHECK(cold.port->acquire(false, false) == Status::kNotReady);
    cold.port->ready(true);
    CHECK(cold.port->take_publish() && !cold.port->take_publish());

    Rig r;
    CHECK(r.port->take_publish());
    r.open();
    r.chip.full = true;
    r.write(cat({acl(50), acl(50)}));
    r.run();
    r.chip.during = [&] { r.port->ready(false); };
    r.port->step();
    r.chip.full = false;
    r.run();
    CHECK(r.chip.got.empty());
    CHECK(r.read() == kHardwareError);
    r.port->ready(false); /* told once */
    r.write(kReset);      /* like a UART with a dead chip behind it: taken and lost */
    r.run();
    r.write(command(0xfc79));
    r.run();
    CHECK(r.chip.got.empty());
    CHECK(r.read() == complete(0xfc79, {0, 0x5c, 0, 0, 0, 0, 0}));
    CHECK(r.port->release() == Status::kOk);
    CHECK(r.port->acquire(false, false) == Status::kNotReady);
    CHECK(r.port->acquire(false, true) == Status::kOk && r.port->release() == Status::kOk);
    r.port->ready(true);
    CHECK(!r.port->take_publish()); /* published once */
    r.open();
    r.write(kReset);
    r.run();
    CHECK(r.chip.got.size() == 1);
}

void vendor() {
    struct Case {
        uint16_t op;
        Bytes params, ret;
    };
    const Case cases[] = {
        {0xfc01, {1, 2, 3, 4, 5, 6}, {0}},
        {0xfc18, {0, 0, 0xc0, 0xc6, 0x2d, 0}, {0}},
        {0xfc1c, {1, 2, 0, 1, 1}, {0}},
        {0xfc1d, {}, {0, 1, 0, 0, 0, 0}},
        {0xfc27, Bytes(12, 0), {0}},
        {0xfc2e, {}, {0}},
        {0xfc4c, {0, 0, 0x20, 0, 9}, {0}},
        {0xfc4e, {0xff, 0xff, 0xff, 0xff}, {0}},
        {0xfc79, {}, {0, 0x5c, 0, 0, 0, 0, 0}},
        {0xfce9, {1}, {1}}, /* unlisted: Unknown HCI Command */
        {0xfd4e, {2, 0}, {1}},
        {0xfc6f, {1}, {1}},
    };
    for (const auto &c : cases) {
        Rig r;
        r.open();
        r.write(command(c.op, c.params));
        r.run();
        CHECK(r.chip.got.empty());
        CHECK(r.read() == complete(c.op, c.ret));
        const auto notes = r.notes();
        CHECK(notes.size() == 1 && notes[0].kind == Note::kVendor && notes[0].answered);
        CHECK(notes[0].opcode == c.op && notes[0].size == c.params.size());
        CHECK(Bytes(notes[0].bytes, notes[0].bytes + notes[0].size) == c.params);
    }
    /* Standard commands go to the chip, also those the BlueTool probe answers itself. */
    Rig r;
    r.open();
    r.write(cat({kReset, command(0x1001), command(0x2003)}));
    r.run();
    CHECK(r.chip.got.size() == 3 && r.read().empty() && r.notes().empty());
}

void bluetool() {
    Rig r;
    r.open(true);
    r.write(kReset);
    r.run();
    CHECK(r.read() == kResetDone);
    r.write(command(0xfc79));
    r.run();
    CHECK(r.read() == Bytes({4, 14, 10, 1, 0x79, 0xfc, 0, 0x5c, 0, 0, 0, 0, 0}));
    r.write(command(0x1001));
    r.run();
    CHECK(r.read() == Bytes({4, 0x0e, 0x0c, 1, 1, 0x10, 0, 8, 0, 0, 8, 0x0f, 0, 0x86, 0}));
    CHECK(r.chip.got.empty());
    r.write(command(0x1009));
    r.run();
    CHECK(r.chip.got.size() == 1);
    r.from_chip(Packet::kEvent, tail(complete(0x1009, {0, 1, 2, 3, 4, 5, 6}))); /* BlueTool only hears us */
    CHECK(r.read().empty());
}

void chip_reports() {
    Rig r;
    r.open();
    const Bytes version = complete(0x1001, {0, 0x0d, 1, 2, 0x0d, 0x46, 0x00, 3, 4});
    r.from_chip(Packet::kEvent, tail(version));
    CHECK(r.read() == version);
    auto notes = r.notes();
    CHECK(notes.size() == 1 && notes[0].kind == Note::kVersion && notes[0].size == 9);
    r.from_chip(Packet::kEvent, tail(complete(0x2005, {0x0c})));
    r.from_chip(Packet::kEvent, {0x0f, 4, 0x02, 1, 0x05, 0x04});
    r.from_chip(Packet::kEvent, tail(kResetDone));
    notes = r.notes();
    CHECK(notes.size() == 2);
    CHECK(notes[0].kind == Note::kError && notes[0].opcode == 0x2005 && notes[0].status == 0x0c);
    CHECK(notes[1].kind == Note::kError && notes[1].opcode == 0x0405 && notes[1].status == 0x02);
    r.read();
    /* Presenting another manufacturer is one setting. */
    r.port->set_manufacturer(0x000f);
    r.from_chip(Packet::kEvent, tail(version));
    CHECK(r.read() == complete(0x1001, {0, 0x0d, 1, 2, 0x0d, 0x0f, 0x00, 3, 4}));
}

void log_bound() {
    Rig r;
    r.open();
    size_t lines = 0;
    for (int i = 0; i < 50; ++i) {
        r.write(command(0xfc4c, {static_cast<uint8_t>(i)}));
        r.run();
        r.read();
        lines += r.notes().size();
    }
    CHECK(lines == kNotesPerOpcode);
    for (uint16_t op = 0xfd00; op < 0xfe00; ++op) {
        r.write(command(op, Bytes(255, 1)));
        r.run();
        r.read();
        for (const auto &n : r.notes()) {
            CHECK(n.size == sizeof(n.bytes) && n.total == 255);
            ++lines;
        }
    }
    CHECK(lines == kVendorNotes);
    for (int i = 0; i < 500; ++i) {
        r.from_chip(Packet::kEvent, tail(complete(0x2005, {0x0c})));
        r.read();
        lines += r.notes().size();
    }
    CHECK(lines == kVendorNotes + kErrorNotes);
}

void malformed() {
    Rig r;
    r.open();
    r.write({0x00, 0xff, 0x04}); /* nothing a host may send */
    r.write(kReset);
    r.run();
    CHECK(r.chip.got.size() == 1 && r.chip.got[0] == kReset && r.port->bad_bytes() == 3);
    r.chip.got.clear();
    r.write(acl(5000)); /* longer than the port takes: skipped as one packet */
    r.run();
    r.write(kReset);
    r.run();
    CHECK(r.chip.got.size() == 1 && r.chip.got[0] == kReset);
    const uint32_t before = r.port->dropped();
    r.from_chip(Packet::kEvent, {});
    r.from_chip(Packet::kEvent, {0x0e});
    r.from_chip(Packet::kEvent, {0x0e, 5, 1});
    r.from_chip(Packet::kAcl, {1, 2, 9, 0, 1});
    r.from_chip(Packet::kSco, {1, 2});
    r.from_chip(Packet::kIso, {1, 2, 3});
    r.from_chip(Packet::kCommand, tail(kReset));
    r.from_chip(static_cast<Packet>(9), {1, 2, 3});
    r.port->received(Packet::kEvent, nullptr, 4);
    CHECK(r.read().empty() && r.port->dropped() == before + 9);
    uint32_t n = 7;
    CHECK(r.port->enqueue_data(nullptr, 4, &n, false) == Status::kBadArgument);
    CHECK(r.port->enqueue_data(nullptr, 0, &n, false) == Status::kOk && n == 0);
    CHECK(r.port->dequeue_data(nullptr, 4, &n, 0) == Status::kBadArgument);
    CHECK(r.port->watch_state(nullptr, 1) == Status::kBadArgument);

    /* Random bytes, opens, closes and unplugs: no crash, and what reaches the chip is well formed. */
    uint32_t seed = 1;
    auto random = [&](uint32_t bound) {
        seed = seed * 1103515245u + 12345u;
        return (seed >> 8) % bound;
    };
    Rig f;
    f.open();
    for (int i = 0; i < 20000; ++i) {
        Bytes b(random(40));
        for (auto &x : b)
            x = static_cast<uint8_t>(random(3) ? random(6) : random(256));
        uint32_t taken = 0;
        switch (random(12)) {
        case 0: f.port->release(); break;
        case 1:
            if (f.port->acquire(false, random(2)) == Status::kOk)
                CHECK(f.port->execute_event(serial::kPdEActive, 1) == Status::kOk);
            break;
        case 2: f.port->ready(random(4) != 0); break;
        case 3: f.from_chip(static_cast<Packet>(random(7)), b); break;
        case 4: f.chip.full = random(3) == 0; break;
        case 5: {
            uint8_t out[64];
            (void)f.port->dequeue_data(out, sizeof(out), &taken, 0);
            break;
        }
        case 6: (void)f.port->execute_event(random(2) ? serial::kPdETxqFlush : serial::kPdERxqFlush, 0); break;
        default: (void)f.port->enqueue_data(b.data(), static_cast<uint32_t>(b.size()), &taken, false); break;
        }
        f.port->step();
        f.notes();
    }
    for (const auto &p : f.chip.got) {
        CHECK(p.size() >= 4);
        const size_t expect = p[0] == 1 ? 4u + p[3] : p[0] == 3 ? 4u + p[3]
                              : p[0] == 2 ? 5u + (p[3] | (p[4] << 8)) : 5u + (p[3] | ((p[4] & 0x3f) << 8));
        CHECK(p.size() == expect);
    }
}

} // namespace

int main(int argc, char **argv) {
    const struct {
        const char *name;
        void (*run)();
    } cases[] = {{"framing", framing},   {"full_tx", full_tx}, {"full_rx", full_rx},
                 {"reopen", reopen},     {"unplug", unplug},
                 {"waiting_across", waiting_across}, {"unplug_mid_packet", unplug_mid_packet},   {"vendor", vendor},
                 {"bluetool", bluetool}, {"chip_reports", chip_reports},
                 {"log_bound", log_bound}, {"malformed", malformed}};
    for (const auto &c : cases)
        if (argc == 2 && !std::strcmp(argv[1], c.name)) {
            c.run();
            return 0;
        }
    std::fprintf(stderr, "unknown case\n");
    return 2;
}
