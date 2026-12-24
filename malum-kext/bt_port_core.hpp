#pragma once
/* The Q8B serial port behind /dev/cu.BLTH: what bluetoothd writes is framed into HCI packets for the controller
 * (bt_link.hpp), what the controller reports comes back with its H4 type byte. The calls mirror
 * IORS232SerialStreamSync. No kernel calls: Os gives the lock and the waits, so tests/bluetooth_q8b_driver.cpp
 * runs this on the host.
 *
 * struct Os {
 *     void lock(), unlock();
 *     bool sleep(const void *channel);  // releases the lock while waiting; false: the thread was interrupted
 *     void nap(const void *channel, uint32_t us); // the same with a time limit, for the worker
 *     void wake(const void *channel);
 * };
 *
 * One thread, the worker, calls step(). It alone calls Controller::send, without the lock: send() may block and
 * may call received() or ready(). The memory must be zeroed before connect(). */
#include "bt_identity.hpp"
#include "bt_link.hpp"
#include "serial_stream.hpp"

namespace malum::bt::q8b {

enum class Status : uint8_t { kOk, kNotOpen, kExclusive, kAborted, kNotReady, kBadArgument };
enum class Step : uint8_t {
    kIdle,   /* nothing to do until someone wakes the worker */
    kWorked, /* call again */
    kRetry,  /* the controller took nothing; the seam has no "room again" call, so ask again shortly */
};

inline constexpr uint32_t kRxBytes = 32768u, kTxBytes = 8192u;
inline constexpr uint32_t kMaxData = 4096u;    /* the longest ACL or ISO payload sent to the controller */
inline constexpr uint32_t kEventRoom = 2048u;  /* of the RX ring, kept free of data packets */
inline constexpr uint32_t kErrorRoom = 4u;     /* and this for the Hardware Error event at unplug */

template <uint32_t N> struct Ring {
    uint32_t head, count;
    uint8_t data[N];
    uint32_t free() const noexcept { return N - count; }
    void put(uint8_t b) noexcept {
        data[(head + count) % N] = b;
        ++count;
    }
    uint8_t get() noexcept {
        const uint8_t b = data[head];
        head = (head + 1u) % N;
        --count;
        return b;
    }
    void clear() noexcept { head = count = 0u; }
};

template <class Os> class Port {
  public:
    Os &os() noexcept { return os_; }

    /* Before anything else. */
    void connect(const Controller &controller) noexcept {
        controller_ = controller;
        baud_ = 3000000u;
        data_size_ = 16u; /* 8 bits in half-bit units */
        parity_ = 1u;     /* PD_RS232_PARITY_NONE */
        stop_bits_ = 2u;  /* 1 stop bit in half-bit units */
        xon_ = 0x11u;
        xoff_ = 0x13u;
        state_ = serial::kPdRs232SDtr | serial::kPdRs232SRts | serial::kPdRs232SCts | serial::kPdRs232SCar |
                 serial::kPdRs232SDsr;
    }

    /* 0: present the controller's own manufacturer. 0x000f makes it say Broadcom. */
    void set_manufacturer(uint16_t id) noexcept {
        Guard hold(os_);
        manufacturer_ = id;
    }

    /* ---- controller side ---- */

    void received(Packet type, const uint8_t *data, size_t len) noexcept {
        Guard hold(os_);
        if (!data || !well_formed(type, data, len)) {
            ++dropped_;
            return;
        }
        if (type == Packet::kEvent) observe(data, static_cast<uint32_t>(len));
        if (!acquired_ || bluetool_) return; /* BlueTool only hears the answers given here */
        const uint32_t room = (type == Packet::kEvent ? 0u : kEventRoom) + kErrorRoom;
        if (rx_.free() < 1u + len + room) {
            ++dropped_;
            return;
        }
        rx_.put(static_cast<uint8_t>(type));
        for (size_t i = 0; i < len; ++i)
            rx_.put(manufacturer_byte(type, data, len, i));
        announce();
    }

    void ready(bool up) noexcept {
        Guard hold(os_);
        if (up == up_) return;
        up_ = up;
        if (up) {
            if (!published_) publish_ = true;
        } else {
            /* What is queued for the controller is still parsed, then dropped: the stream keeps its framing.
             * To bluetoothd the controller has failed: Hardware Error, code 0. */
            if (acquired_ && !bluetool_ && rx_.free() >= kErrorRoom) {
                static constexpr uint8_t kFailed[kErrorRoom] = {4u, 0x10u, 1u, 0u};
                for (uint8_t b : kFailed)
                    rx_.put(b);
                announce();
            }
        }
        kick();
    }

    /* True once, when the service should be registered. */
    bool take_publish() noexcept {
        Guard hold(os_);
        const bool now = publish_;
        publish_ = false;
        if (now) published_ = true;
        return now;
    }

    /* ---- worker ---- */

    Step step() noexcept {
        os_.lock();
        pending_ = false;
        if (!acquired_ || !active_) return unlocked(Step::kIdle);
        if (!length_ && !assemble()) return unlocked(Step::kIdle);
        if (packet_[0] == static_cast<uint8_t>(Packet::kCommand)) {
            const auto opcode = static_cast<uint16_t>(packet_[1] | (packet_[2] << 8));
            const Rule *rule = decide(opcode, bluetool_);
            if (!noted_) {
                if (is_vendor(opcode))
                    notes_.vendor(opcode, packet_ + 4, packet_[3], rule != nullptr, rule ? rule->status : 0u,
                                  bluetool_);
                noted_ = true;
            }
            if (rule) {
                uint8_t answer[kMaxAnswer];
                const uint32_t n = build_complete(*rule, opcode, answer);
                if (rx_.free() < 1u + n + kErrorRoom) return unlocked(Step::kIdle); /* a read wakes us */
                rx_.put(static_cast<uint8_t>(Packet::kEvent));
                for (uint32_t i = 0; i < n; ++i)
                    rx_.put(answer[i]);
                announce();
                finish_packet();
                return unlocked(Step::kWorked);
            }
        }
        if (!up_) {
            ++dropped_;
            finish_packet();
            return unlocked(Step::kWorked);
        }
        const uint32_t generation = generation_, length = length_;
        const Controller controller = controller_;
        os_.unlock();
        const bool taken = controller.send(controller.ctx, static_cast<Packet>(packet_[0]), packet_ + 1,
                                           length - 1u);
        os_.lock();
        if (generation != generation_) return unlocked(Step::kWorked); /* closed, flushed or unplugged */
        if (!taken) return unlocked(Step::kRetry);
        finish_packet();
        return unlocked(Step::kWorked);
    }

    /* The worker's wait after step() had nothing to do. */
    void idle(uint32_t us) noexcept {
        Guard hold(os_);
        if (!pending_) os_.nap(&pending_, us);
    }

    bool take_note(Note &out) noexcept {
        Guard hold(os_);
        return notes_.take(out);
    }
    uint32_t dropped() noexcept {
        Guard hold(os_);
        return dropped_;
    }
    uint32_t bad_bytes() noexcept {
        Guard hold(os_);
        return bad_bytes_;
    }

    /* ---- serial port ---- */

    Status acquire(bool sleep, bool bluetool) noexcept {
        Guard hold(os_);
        while (acquired_) {
            if (!sleep) return Status::kExclusive;
            if (!os_.sleep(&acquired_)) return Status::kAborted;
        }
        if (!bluetool && !up_) return Status::kNotReady;
        acquired_ = true;
        bluetool_ = bluetool;
        clear();
        os_.wake(&state_);
        kick();
        return Status::kOk;
    }

    Status release() noexcept {
        Guard hold(os_);
        if (!acquired_) return Status::kNotOpen;
        acquired_ = active_ = bluetool_ = false;
        ++session_;
        clear();
        wake_all();
        os_.wake(&acquired_);
        kick();
        return Status::kOk;
    }

    Status set_state(uint32_t state, uint32_t mask) noexcept {
        Guard hold(os_);
        if (!acquired_) return Status::kNotOpen;
        using namespace serial;
        const uint32_t m =
            mask & (kPdSTxEnable | kPdSRxEnable | kPdSTxEvent | kPdSRxEvent | kPdRs232SDtr | kPdRs232SRts);
        state_ = (state_ & ~m) | (state & m);
        os_.wake(&state_);
        return Status::kOk;
    }

    uint32_t get_state() noexcept {
        Guard hold(os_);
        return state();
    }

    Status watch_state(uint32_t *wanted, uint32_t mask) noexcept {
        if (!wanted) return Status::kBadArgument;
        const uint32_t desired = *wanted;
        Guard hold(os_);
        for (;;) {
            const uint32_t now = state();
            const bool open = acquired_ && active_;
            if (!open || (mask & ~(desired ^ now)) != 0u) {
                *wanted = now;
                return open ? Status::kOk : Status::kNotOpen;
            }
            if (!os_.sleep(&state_)) {
                *wanted = state();
                return Status::kAborted;
            }
        }
    }

    uint32_t next_event() noexcept {
        Guard hold(os_);
        return acquired_ && active_ && rx_.count ? serial::kPdEValidDataByte : serial::kPdEEoq;
    }

    Status execute_event(uint32_t event, uint32_t data) noexcept {
        using namespace serial;
        Guard hold(os_);
        if (!acquired_ && event != kPdEActive) return Status::kNotOpen;
        switch (event) {
        case kPdEActive:
            active_ = data != 0u && acquired_;
            if (!active_) wake_all();
            os_.wake(&state_);
            kick();
            break;
        case kPdETxqFlush:
            drop_output();
            os_.wake(&tx_);
            os_.wake(&state_);
            break;
        case kPdERxqFlush:
            rx_.clear();
            os_.wake(&state_);
            kick();
            break;
        case kPdEDataRate:
        case kPdERxDataRate:
            if (data) baud_ = data >> 1; /* there is no baud rate; only reported back */
            break;
        case kPdEDataSize:
        case kPdERxDataSize: data_size_ = data; break;
        case kPdEDataIntegrity:
        case kPdERxDataIntegrity: parity_ = data; break;
        case kPdRs232EStopBits:
        case kPdRs232ERxStopBits: stop_bits_ = data; break;
        case kPdEFlowControl: flow_ = data; break;
        case kPdEDataLatency:
        case kPdEDelay: latency_ = data; break;
        case kPdRs232EXonByte: xon_ = data & 0xffu; break;
        case kPdRs232EXoffByte: xoff_ = data & 0xffu; break;
        default: break;
        }
        return Status::kOk;
    }

    Status request_event(uint32_t event, uint32_t *data) noexcept {
        using namespace serial;
        if (!data) return Status::kBadArgument;
        Guard hold(os_);
        switch (event) {
        case kPdEActive: *data = active_ ? 1u : 0u; break;
        case kPdETxqSize: *data = kTxBytes; break;
        case kPdERxqSize: *data = kRxBytes; break;
        case kPdETxqAvailable: *data = tx_.free(); break;
        case kPdERxqAvailable: *data = rx_.count; break;
        case kPdEDataRate:
        case kPdERxDataRate: *data = baud_ << 1; break;
        case kPdEDataSize:
        case kPdERxDataSize: *data = data_size_; break;
        case kPdEDataIntegrity:
        case kPdERxDataIntegrity: *data = parity_; break;
        case kPdRs232EStopBits:
        case kPdRs232ERxStopBits: *data = stop_bits_; break;
        case kPdEFlowControl: *data = flow_; break;
        case kPdEDataLatency:
        case kPdEDelay: *data = latency_; break;
        case kPdRs232EXonByte: *data = xon_; break;
        case kPdRs232EXoffByte: *data = xoff_; break;
        default: *data = 0u; break;
        }
        return Status::kOk;
    }

    Status dequeue_event(uint32_t *event, uint32_t *data, bool sleep) noexcept {
        if (!event || !data) return Status::kBadArgument;
        Guard hold(os_);
        const uint32_t session = session_;
        *event = serial::kPdEEoq;
        *data = 0u;
        while (!rx_.count || session != session_) {
            if (!acquired_ || !active_ || session != session_) return Status::kNotOpen;
            if (!sleep) return Status::kOk;
            if (!os_.sleep(&rx_)) return Status::kAborted;
        }
        *event = serial::kPdEValidDataByte;
        *data = rx_.get();
        read_done();
        return Status::kOk;
    }

    Status enqueue_data(const uint8_t *buffer, uint32_t size, uint32_t *count, bool sleep) noexcept {
        if (!count || (!buffer && size)) return Status::kBadArgument;
        *count = 0u;
        if (!size) return Status::kOk;
        Guard hold(os_);
        const uint32_t session = session_;
        uint32_t sent = 0u;
        for (;;) {
            if (!acquired_ || !active_ || session != session_) return Status::kNotOpen;
            while (sent < size && tx_.free())
                tx_.put(buffer[sent++]);
            *count = sent;
            os_.wake(&state_);
            kick();
            if (sent == size || !sleep) return Status::kOk;
            if (!os_.sleep(&tx_)) return Status::kAborted;
        }
    }

    Status dequeue_data(uint8_t *buffer, uint32_t size, uint32_t *count, uint32_t min) noexcept {
        if (!count || (!buffer && size)) return Status::kBadArgument;
        *count = 0u;
        if (!size) return Status::kOk;
        uint32_t wanted = min < size ? min : size;
        if (wanted > kRxBytes / 2u) wanted = kRxBytes / 2u;
        Guard hold(os_);
        const uint32_t session = session_;
        while (rx_.count < wanted || session != session_) {
            if (!acquired_ || !active_ || session != session_) return Status::kNotOpen;
            if (!os_.sleep(&rx_)) return Status::kAborted;
        }
        uint32_t got = 0u;
        while (got < size && rx_.count)
            buffer[got++] = rx_.get();
        *count = got;
        if (got) read_done();
        return Status::kOk;
    }

  private:
    struct Guard {
        explicit Guard(Os &o) noexcept : os(o) { os.lock(); }
        ~Guard() { os.unlock(); }
        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;
        Os &os;
    };

    Os os_;
    Controller controller_;
    NoteLog notes_;
    Ring<kRxBytes> rx_;
    Ring<kTxBytes> tx_;
    /* The packet being collected from the TX ring, type byte first. Only the worker writes these bytes, so
     * they stay put while it sends without the lock. */
    uint8_t packet_[5u + kMaxData];
    uint32_t got_, need_, skip_;
    uint32_t length_; /* of the finished packet, 0 while collecting */
    uint32_t session_; /* one per open; a waiter from before a close gives up */
    uint32_t generation_, state_, dropped_, bad_bytes_;
    uint32_t baud_, data_size_, parity_, stop_bits_, flow_, latency_;
    uint8_t xon_, xoff_;
    uint16_t manufacturer_;
    bool noted_, acquired_, active_, bluetool_, up_, publish_, published_, pending_;

    Step unlocked(Step step) noexcept {
        os_.unlock();
        return step;
    }
    void kick() noexcept {
        pending_ = true;
        os_.wake(&pending_);
    }
    void wake_all() noexcept {
        os_.wake(&rx_);
        os_.wake(&tx_);
        os_.wake(&state_);
    }
    void announce() noexcept {
        state_ |= serial::kPdSRxEvent;
        os_.wake(&rx_);
        os_.wake(&state_);
    }
    void read_done() noexcept {
        os_.wake(&state_);
        kick(); /* an answer may be waiting for room */
    }
    void drop_output() noexcept {
        ++generation_;
        tx_.clear();
        got_ = need_ = skip_ = length_ = 0u;
        noted_ = false;
    }
    void clear() noexcept {
        drop_output();
        rx_.clear();
        state_ &= ~serial::kPdSRxEvent;
    }
    void finish_packet() noexcept {
        got_ = need_ = length_ = 0u;
        noted_ = false;
        os_.wake(&state_); /* TxBusy may have cleared */
    }

    uint32_t state() const noexcept {
        using namespace serial;
        uint32_t s = state_;
        if (acquired_) s |= kPdSAcquired;
        if (active_) s |= kPdSActive;
        if (!rx_.count) s |= kPdSRxqEmpty;
        if (rx_.free() < kErrorRoom + 8u) s |= kPdSRxqFull;
        if (!tx_.count) s |= kPdSTxqEmpty;
        if (tx_.count < kTxBytes / 4u) s |= kPdSTxqLowWater;
        if (!tx_.free()) s |= kPdSTxqFull;
        if (tx_.count || length_) s |= kPdSTxBusy;
        return s;
    }

    /* Moves bytes from the TX ring into packet_; true when a packet is complete. */
    bool assemble() noexcept {
        const uint32_t before = tx_.count;
        while (tx_.count && !length_) {
            const uint8_t b = tx_.get();
            if (skip_) {
                --skip_;
                continue;
            }
            if (!got_) {
                if (b < 1u || b > 5u || b == static_cast<uint8_t>(Packet::kEvent)) {
                    ++bad_bytes_; /* cannot start a packet from the host */
                    continue;
                }
                need_ = b == 2u || b == 5u ? 5u : 4u;
            }
            packet_[got_++] = b;
            if (got_ == (packet_[0] == 2u || packet_[0] == 5u ? 5u : 4u)) {
                uint32_t body = packet_[got_ - 1u];
                if (packet_[0] == 2u) body = packet_[3] | (packet_[4] << 8);
                if (packet_[0] == 5u) body = packet_[3] | ((packet_[4] & 0x3fu) << 8);
                if (body > kMaxData) {
                    ++dropped_;
                    skip_ = body;
                    got_ = 0u;
                    continue;
                }
                need_ = got_ + body;
            }
            if (got_ == need_) length_ = got_;
        }
        if (tx_.count != before) {
            os_.wake(&tx_);
            os_.wake(&state_);
        }
        return length_ != 0u;
    }

    static bool well_formed(Packet type, const uint8_t *d, size_t len) noexcept {
        switch (type) {
        case Packet::kEvent: return len >= 2u && len == 2u + d[1];
        case Packet::kAcl: return len >= 4u && len == 4u + (d[2] | (d[3] << 8));
        case Packet::kSco: return len >= 3u && len == 3u + d[2];
        case Packet::kIso: return len >= 4u && len == 4u + (d[2] | ((d[3] & 0x3fu) << 8));
        default: return false; /* a controller sends no commands */
        }
    }

    /* Logs what the controller refuses, and its version. */
    void observe(const uint8_t *e, uint32_t len) noexcept {
        if (e[0] == 0x0eu && len >= 6u) {
            const auto opcode = static_cast<uint16_t>(e[3] | (e[4] << 8));
            if (opcode == 0x1001u) {
                notes_.version(e + 5, len - 5u);
                kick();
            }
            if (e[5] && opcode) {
                notes_.error(opcode, e[5]);
                kick();
            }
        } else if (e[0] == 0x0fu && len == 6u && e[2]) {
            notes_.error(static_cast<uint16_t>(e[4] | (e[5] << 8)), e[2]);
            kick();
        }
    }

    uint8_t manufacturer_byte(Packet type, const uint8_t *d, size_t len, size_t i) const noexcept {
        if (manufacturer_ && type == Packet::kEvent && len >= 14u && d[0] == 0x0eu && d[3] == 0x01u &&
            d[4] == 0x10u && !d[5]) {
            if (i == 10u) return static_cast<uint8_t>(manufacturer_);
            if (i == 11u) return static_cast<uint8_t>(manufacturer_ >> 8);
        }
        return d[i];
    }
};

} // namespace malum::bt::q8b
