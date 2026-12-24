// SPDX-License-Identifier: MIT
#pragma once
/* Many I/O commands in flight on one NVMe queue, without an interrupt: whoever waits for a command polls for all of
 * them. The method is nvme_bcm2712.cpp's; here it is free of kernel calls (tests/nvme_parallel_driver.cpp).
 *
 * One lock covers the slots, the SQ tail and the CQ head, and is never held during a wait. At most poller_max waiters
 * poll; the others sleep, for 1 ms at most, so a missed wakeup costs no more than that.
 *
 * Env, all but lock/pause/now_us/barrier/completions called with the lock held:
 *   Sqe, Cqe; depth(); put(sqe): into the SQ, and the doorbell; completions(), head(), expected_phase(): the CQ;
 *   consumed(): the CQ doorbell; barrier(): orders reads of what the drive wrote; online(); needs_reset();
 *   ask_reset(); recover(): resets the controller, clears needs_reset, and leaves online() false if it did not come
 *   back; may_write(): it did not stop and may still access what it was given; fatal(): it reports a fatal error;
 *   timed_out(sqe, us), refused(sqe, status): for the log; lock(); unlock(); wake(channel);
 *   unlock_and_sleep(channel): queues the wait before the unlock; pause(); now_us(). */

#include <stdint.h>

#include "nvme_io_slots.hpp"

namespace malum::nvme::parallel {

inline constexpr uint32_t kSlots = 63u;  /* a queue of 64 entries holds one command less */
inline constexpr uint32_t kWindow = 8u;  /* commands of one request at a time */
inline constexpr uint64_t kStallUs = 5000000u, kLimitUs = 10000000u; /* no answer to any command; to this one */

enum class End {
    kOk,
    kError,
    kAborted, /* a reset ended it; the drive has let go of its memory */
    kHeld,    /* the drive was not stopped and may still access its memory */
    kRefused, /* the caller could not make a command */
};

/* Zero is its initial state, but for poller_max. */
template <typename Sqe> struct State {
    slots::Table<kSlots> io;
    uint32_t pollers, poller_max, free_waiters;
    uint64_t progress_us; /* the last time the drive answered something */
    uint8_t sleeping[kSlots];
    Sqe sent[kSlots];
};

struct Moved {
    End end;
    int code;      /* of a refusal */
    uint64_t done; /* blocks from the start that are certain */
};

template <typename Env> class Engine {
    using Sqe = typename Env::Sqe;
    using Cqe = typename Env::Cqe;

    Env &env_;
    State<Sqe> &s_;

    struct Guard {
        Env &e;
        explicit Guard(Env &env) noexcept : e(env) { e.lock(); }
        ~Guard() { e.unlock(); }
        Guard(const Guard &) = delete;
        Guard &operator=(const Guard &) = delete;
    };

    void wake_done_locked() noexcept {
        for (uint32_t j = 0; j < kSlots; ++j)
            if (s_.sleeping[j] && s_.io.done(static_cast<int>(j))) {
                s_.sleeping[j] = 0u;
                env_.wake(&s_.sleeping[j]);
            }
    }
    void collect_locked() noexcept {
        uint32_t strays = 0u;
        const uint32_t n = slots::reap(env_.completions(), env_.depth(), env_.head(), env_.expected_phase(), s_.io,
                                       strays, [this] { env_.barrier(); });
        if (strays) env_.ask_reset(); /* an answer to nothing we asked: the queues are out of step */
        if (!n) return;
        env_.consumed();
        __atomic_store_n(&s_.progress_us, env_.now_us(), __ATOMIC_RELAXED);
        wake_done_locked();
    }
    /* What was answered before the reset counts; the rest is over. */
    void recover_locked() noexcept {
        collect_locked();
        env_.recover();
        s_.io.fail_issued();
        wake_done_locked();
    }
    void reap_locked() noexcept {
        collect_locked();
        if (env_.needs_reset() && env_.online()) recover_locked();
    }
    void poll() noexcept {
        env_.barrier();
        if ((env_.completions()[env_.head()].status & 1u) != env_.expected_phase()) return; /* a hint only */
        Guard g(env_);
        reap_locked();
    }
    bool stalled(uint64_t start) const noexcept {
        const uint64_t progress = __atomic_load_n(&s_.progress_us, __ATOMIC_RELAXED), now = env_.now_us();
        const uint64_t since = progress > start ? progress : start;
        if (since >= now) return false; /* another waiter reaped after this one read the clock */
        return now - since >= kStallUs || now - start >= kLimitUs;
    }

public:
    Engine(Env &env, State<Sqe> &state) noexcept : env_(env), s_(state) {}

    /* A slot; -1: none is free, -2: the drive is offline. */
    int try_acquire() noexcept {
        Guard g(env_);
        return env_.online() ? s_.io.try_acquire() : -2;
    }
    /* Waits for one, negative once the drive is offline. Only for a caller that holds none. */
    int acquire() noexcept {
        for (;;) {
            env_.lock();
            const int i = env_.online() ? s_.io.try_acquire() : -2;
            if (i != -1) {
                env_.unlock();
                return i;
            }
            __atomic_add_fetch(&s_.free_waiters, 1u, __ATOMIC_RELAXED);
            env_.unlock_and_sleep(&s_.free_waiters);
            __atomic_sub_fetch(&s_.free_waiters, 1u, __ATOMIC_RELAXED);
        }
    }
    void release(int i) noexcept {
        Guard g(env_);
        s_.io.release(i);
        if (__atomic_load_n(&s_.free_waiters, __ATOMIC_RELAXED)) env_.wake(&s_.free_waiters);
    }

    /* False: the drive is offline and never saw the command. */
    bool issue(int i, Sqe cmd) noexcept {
        Guard g(env_);
        if (env_.needs_reset() && env_.online()) recover_locked();
        if (!env_.online()) return false;
        if (s_.io.in_flight() == 0u) __atomic_store_n(&s_.progress_us, env_.now_us(), __ATOMIC_RELAXED);
        cmd.cid = s_.io.issue(i);
        s_.sent[i] = cmd;
        env_.put(cmd);
        return true;
    }

    /* Waits for slot i's command. A timeout resets the controller, which ends every command in flight. */
    End await(int i) noexcept {
        const uint64_t start = env_.now_us();
        bool polling = false;
        while (!s_.io.done(i)) {
            if (polling) {
                poll();
                if (s_.io.done(i)) break;
            } else {
                env_.lock();
                reap_locked();
                if (s_.io.done(i)) {
                    env_.unlock();
                    break;
                }
                if (s_.pollers < s_.poller_max) {
                    ++s_.pollers;
                    polling = true;
                    env_.unlock();
                } else {
                    s_.sleeping[i] = 1u;
                    env_.unlock_and_sleep(&s_.sleeping[i]);
                    __atomic_store_n(&s_.sleeping[i], 0u, __ATOMIC_RELAXED);
                    if (s_.io.done(i)) break;
                }
            }
            if (stalled(start)) {
                Guard g(env_);
                reap_locked();
                if (s_.io.done(i)) break;
                if (!stalled(start)) continue; /* another waiter reaped some just now */
                env_.timed_out(s_.sent[i], env_.now_us() - start);
                recover_locked();
                break;
            }
            if (polling) env_.pause();
        }
        Guard g(env_);
        if (polling) { /* the CQ goes to a waiter whose command is still in flight */
            --s_.pollers;
            for (uint32_t j = 0; j < kSlots; ++j)
                if (s_.sleeping[j] && !s_.io.done(static_cast<int>(j))) {
                    env_.wake(&s_.sleeping[j]);
                    break;
                }
        }
        const uint16_t status = s_.io.slots[i].status;
        if (status == 0u) return End::kOk;
        if (status == slots::kAborted) return env_.may_write() ? End::kHeld : End::kAborted;
        env_.refused(s_.sent[i], status);
        if (env_.fatal()) env_.ask_reset();
        return End::kError;
    }

    /* One command of its own: make(slot, sqe) fills it in, take(slot) reads what came back. Once more if a reset
     * ended it, so only for what may be repeated. */
    template <typename Make, typename Take> bool run(Make &&make, Take &&take) noexcept {
        const int i = acquire();
        if (i < 0) return false;
        Sqe cmd{};
        make(i, cmd);
        End end = issue(i, cmd) ? await(i) : End::kError;
        if (end == End::kAborted) end = issue(i, cmd) ? await(i) : End::kError;
        if (end == End::kOk) take(i);
        if (end != End::kHeld) release(i); /* else the drive may still read the slot's page */
        return end == End::kOk;
    }

    /* `count` blocks in commands of at most `most`, some at a time. make(slot, first, n, sqe) returns 0, or a code
     * that ends the request there. A read is tried again after any error; a write only if a reset ended it: the same
     * data goes to the same place, and the request is still open, so nothing newer can be there. */
    template <typename Make>
    Moved transfer(uint64_t count, uint64_t most, bool is_write, Make &&make) noexcept {
        struct Part {
            int slot;
            uint64_t first, n;
        } part[kWindow];
        uint32_t head = 0u, used = 0u;
        uint64_t next = 0u, good = count;
        Moved out{End::kOk, 0, 0u};

        const auto fail = [&](uint64_t at, End end, int code) {
            if (out.end == End::kHeld) return;
            if (end == End::kHeld || at < good) out.end = end, out.code = code;
            if (at < good) good = at;
        };
        const auto finish_oldest = [&] {
            const Part p = part[head];
            head = (head + 1u) % kWindow;
            --used;
            End end = await(p.slot);
            if (end == End::kAborted || (end == End::kError && !is_write)) {
                Sqe again{};
                end = make(p.slot, p.first, p.n, again) == 0 && issue(p.slot, again) ? await(p.slot) : End::kError;
            }
            if (end != End::kHeld) release(p.slot);
            if (end != End::kOk) fail(p.first, end == End::kAborted ? End::kError : end, 0);
        };
        while (next < count && out.end == End::kOk) {
            if (used == kWindow) finish_oldest();
            int i = try_acquire();
            if (i == -1) { /* none is free: one of ours ends, or those of others do */
                if (used) {
                    finish_oldest();
                    continue;
                }
                i = acquire();
            }
            if (i < 0) {
                fail(next, End::kError, 0);
                break;
            }
            const uint64_t n = count - next < most ? count - next : most;
            Sqe cmd{};
            const int code = make(i, next, n, cmd);
            if (code != 0 || !issue(i, cmd)) {
                release(i);
                fail(next, code ? End::kRefused : End::kError, code);
                break;
            }
            part[(head + used) % kWindow] = {i, next, n};
            ++used;
            next += n;
        }
        while (used)
            finish_oldest();
        if (out.end != End::kOk && next < good) good = next;
        out.done = good;
        return out;
    }

    /* Until nothing is in flight; false if that took too long. */
    bool drain(uint64_t timeout_us) noexcept {
        for (const uint64_t start = env_.now_us();;) {
            {
                Guard g(env_);
                collect_locked();
                if (s_.io.in_flight() == 0u) return true;
            }
            if (env_.now_us() - start >= timeout_us) return false;
            env_.pause();
        }
    }
};

} // namespace malum::nvme::parallel
