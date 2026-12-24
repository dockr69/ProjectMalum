// SPDX-License-Identifier: MIT
/* Host test: nvme_parallel.hpp with real threads against a model drive that answers out of order, fails commands,
 * loses them, posts strays and may refuse to stop. Every block carries what was last written to it. */

#include "nvme_parallel.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace malum::nvme;
std::atomic<int> g_failures{0};
#define CHECK(cond)                                                                                          \
    do {                                                                                                     \
        if (!(cond)) {                                                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                             \
            ++g_failures;                                                                                    \
        }                                                                                                    \
    } while (0)

struct Sqe {
    uint8_t opc;
    uint16_t cid;
    uint64_t lba, count;
    uint32_t *data; /* one word per block */
};
struct Cqe {
    uint16_t cid, status;
};
constexpr uint32_t kDepth = 64u, kBlocks = 1u << 14;
constexpr uint8_t kWrite = 1u, kRead = 2u;

struct Env {
    using Sqe = ::Sqe;
    using Cqe = ::Cqe;
    using State = parallel::State<Sqe>;

    std::mutex m;
    std::condition_variable_any cv;
    Sqe sq[kDepth]{};
    Cqe cq[kDepth]{};
    uint16_t sq_tail = 0, cq_head = 0;
    uint8_t cq_phase = 1;
    bool is_online = true, reset_due = false, writes_on = false;
    /* the drive */
    std::mutex drive;
    std::vector<Sqe> taken;
    std::atomic<uint32_t> tail{0}, deepest{0};
    uint32_t fetched = 0, cq_tail = 0;
    uint8_t phase = 1;
    std::vector<uint32_t> disk = std::vector<uint32_t>(kBlocks, 0);
    std::atomic<int> lose{0}, fail{0}, stray{0}, resets{0};
    std::atomic<bool> stuck{false}, dead{false}, paused{false}, quit{false};
    uint64_t skew = 0; /* added to the clock: a timeout without waiting for it */

    void lock() { m.lock(); }
    void unlock() { m.unlock(); }
    void unlock_and_sleep(void *) { cv.wait_for(m, std::chrono::milliseconds(1)); m.unlock(); }
    void wake(void *) { cv.notify_all(); }
    void pause() { std::this_thread::yield(); }
    uint64_t now_us() {
        return skew + static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    void barrier() { std::atomic_thread_fence(std::memory_order_seq_cst); }
    uint32_t depth() const { return kDepth; }
    void put(const Sqe &c) {
        sq[sq_tail] = c;
        sq_tail = static_cast<uint16_t>((sq_tail + 1u) % kDepth);
        tail.store(sq_tail, std::memory_order_release);
    }
    volatile Cqe *completions() { return cq; }
    uint16_t &head() { return cq_head; }
    uint8_t &expected_phase() { return cq_phase; }
    void consumed() {}
    bool online() const { return is_online; }
    bool needs_reset() const { return reset_due; }
    void ask_reset() { reset_due = true; }
    bool may_write() const { return writes_on; }
    bool fatal() const { return false; }
    void timed_out(const Sqe &, uint64_t) {}
    void refused(const Sqe &, uint16_t) {}
    void recover() { /* under the lock */
        std::lock_guard<std::mutex> g(drive);
        ++resets;
        reset_due = false;
        if (stuck) {
            writes_on = true;
            is_online = false;
            return;
        }
        taken.clear();
        std::memset(cq, 0, sizeof cq);
        sq_tail = cq_head = 0, cq_phase = 1, fetched = cq_tail = 0, phase = 1;
        tail = 0;
        if (dead) is_online = false;
    }

    void post(uint16_t cid, uint16_t status) {
        cq[cq_tail].cid = cid;
        std::atomic_thread_fence(std::memory_order_release);
        __atomic_store_n(&cq[cq_tail].status, static_cast<uint16_t>(status << 1 | phase), __ATOMIC_RELEASE);
        if (++cq_tail == kDepth) cq_tail = 0, phase ^= 1u;
    }
    void run() {
        std::mt19937 rng(7);
        while (!quit) {
            {
                std::lock_guard<std::mutex> g(drive);
                for (const uint32_t t = tail.load(std::memory_order_acquire); fetched != t; fetched = (fetched + 1u) % kDepth)
                    taken.push_back(sq[fetched]);
                if (taken.size() > deepest) deepest = static_cast<uint32_t>(taken.size());
                if (stray > 0) --stray, post(0xffc1u, 0);
                for (int n = 0; !paused && !taken.empty() && n < 8; ++n) {
                    const size_t k = rng() % taken.size();
                    const Sqe c = taken[k];
                    taken.erase(taken.begin() + static_cast<long>(k));
                    if (lose > 0) { --lose; continue; }
                    if (fail > 0) { --fail, post(c.cid, 0x81); continue; }
                    for (uint64_t i = 0; i < c.count; ++i)
                        if (c.opc == kWrite) disk[c.lba + i] = c.data[i];
                        else c.data[i] = disk[c.lba + i];
                    post(c.cid, 0);
                }
            }
            std::this_thread::yield();
        }
    }
};

using Engine = parallel::Engine<Env>;
struct World {
    Env env;
    Env::State state{};
    Engine e{env, state};
    std::thread drive{[this] { env.run(); }};
    World() { state.poller_max = 1; }
    ~World() { env.quit = true, drive.join(); }

    parallel::Moved rw(bool write, uint64_t lba, uint32_t *data, uint64_t n, uint64_t most, int refuse_at = -1) {
        return e.transfer(n, most, write, [&](int, uint64_t first, uint64_t cnt, Sqe &c) {
            if (refuse_at >= 0 && first >= static_cast<uint64_t>(refuse_at)) return 5;
            c.opc = write ? kWrite : kRead, c.lba = lba + first, c.count = cnt, c.data = data + first;
            return 0;
        });
    }
    /* each thread owns a stripe: what it reads back is what it wrote last */
    void hammer(unsigned threads, unsigned rounds, bool errors) {
        std::vector<std::thread> t;
        for (unsigned id = 0; id < threads; ++id)
            t.emplace_back([this, id, threads, rounds, errors] {
                std::mt19937 rng(id + 1);
                const uint32_t span = kBlocks / threads, base = id * span;
                std::vector<uint32_t> want(span, 0), buf(span);
                rw(true, base, want.data(), span, 16);
                for (unsigned r = 0; r < rounds; ++r) {
                    const uint32_t at = rng() % span, n = 1u + rng() % (span - at);
                    const bool write = rng() & 1u;
                    if (write) for (uint32_t i = 0; i < n; ++i) buf[i] = rng();
                    else std::fill(buf.begin(), buf.end(), 0xdeadu);
                    const parallel::Moved m = rw(write, base + at, buf.data(), n, 1u + rng() % 40u);
                    if (!errors) CHECK(m.end == parallel::End::kOk && m.done == n);
                    CHECK(m.done <= n && (m.end == parallel::End::kOk) == (m.done == n));
                    for (uint32_t i = 0; i < m.done; ++i)
                        if (write) want[at + i] = buf[i];
                        else if (buf[i] != want[at + i]) { CHECK(!"the data read is what was written"); break; }
                    /* a failed write leaves its blocks undefined, as a disk does: write them again */
                    if (write && m.end != parallel::End::kOk) {
                        const parallel::Moved again = rw(true, base + at, buf.data(), n, 16);
                        CHECK(again.end == parallel::End::kOk);
                        std::copy(buf.begin(), buf.begin() + n, want.begin() + at);
                    }
                }
            });
        for (auto &x : t) x.join();
        CHECK(state.io.in_flight() == 0 && state.pollers == 0);
        for (auto &s : state.io.slots) CHECK(s.state == slots::kFree);
    }
};

void wait_for(const std::function<bool()> &f) {
    for (int i = 0; i < 5000 && !f(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(f());
}

} // namespace

int main(int argc, char **argv) {
    const std::string s = argc > 1 ? argv[1] : "";
    World w;
    uint32_t data[4096] = {1, 2, 3, 4, 5, 6, 7, 8};
    if (s == "many") {
        w.hammer(32, 150, false);
        CHECK(w.env.deepest > 16u && w.env.resets == 0);
    } else if (s == "pollers") {
        w.state.poller_max = 4;
        w.hammer(16, 100, false);
    } else if (s == "stray") { /* an answer to nothing: reset, and everything is still right */
        std::thread t([&] { for (int i = 0; i < 5; ++i) w.env.stray = 1, std::this_thread::sleep_for(std::chrono::milliseconds(5)); });
        w.hammer(16, 100, false);
        t.join();
        CHECK(w.env.resets > 0);
    } else if (s == "error") {
        w.env.fail = 1; /* a read is tried again, a refused write is reported */
        CHECK(w.rw(false, 0, data, 8, 8).end == parallel::End::kOk);
        w.env.fail = 1;
        const parallel::Moved m = w.rw(true, 0, data, 64, 8);
        CHECK(m.end == parallel::End::kError && m.done < 64 && m.done % 8 == 0);
        w.env.fail = 2;
        CHECK(w.rw(false, 0, data, 8, 8).end == parallel::End::kError);
        CHECK(w.env.resets == 0);
    } else if (s == "lost" || s == "dead" || s == "stuck") {
        /* one command is never answered; the others wait with it */
        w.env.paused = true;
        parallel::Moved m[6];
        std::vector<std::thread> t;
        for (int i = 0; i < 6; ++i)
            t.emplace_back([&, i] { m[i] = w.rw(i & 1, 100u * i, data + 100 * i, 80, 20); });
        wait_for([&] { std::lock_guard<std::mutex> g(w.env.m); return w.state.io.in_flight() == 24; });
        w.env.dead = s == "dead", w.env.stuck = s == "stuck";
        { std::lock_guard<std::mutex> g(w.env.m); w.env.skew = 60000000; }
        if (s == "lost") wait_for([&] { return w.env.resets > 0; }), w.env.paused = false;
        for (auto &x : t) x.join();
        CHECK(w.env.resets == 1);
        for (const auto &r : m) {
            CHECK(r.end == (s == "lost" ? parallel::End::kOk : s == "dead" ? parallel::End::kError : parallel::End::kHeld));
            CHECK(r.done == (s == "lost" ? 80u : 0u));
        }
        if (s != "lost") { /* nothing more goes to it, and nobody waits */
            const parallel::Moved late = w.rw(true, 0, data, 8, 8);
            CHECK(late.end == parallel::End::kError && late.done == 0);
            CHECK(w.e.acquire() < 0);
        }
        /* what a drive that was not stopped may still read is not handed out again */
        uint32_t kept = 0;
        for (auto &x : w.state.io.slots) kept += x.state != slots::kFree;
        CHECK(kept == (s == "stuck" ? 24u : 0u));
    } else if (s == "refused") { /* the memory of a later part cannot be used: what was done before it counts */
        const parallel::Moved m = w.rw(true, 0, data, 64, 8, 24);
        CHECK(m.end == parallel::End::kRefused && m.code == 5 && m.done == 24);
        CHECK(w.rw(true, 0, data, 64, 8, 0).done == 0 && w.rw(true, 0, data, 0, 8).end == parallel::End::kOk);
    } else if (s == "drain") {
        w.env.paused = true;
        parallel::Moved m;
        std::thread t([&] { m = w.rw(true, 0, data, 8, 8); });
        wait_for([&] { std::lock_guard<std::mutex> g(w.env.m); return w.state.io.in_flight() == 1; });
        { std::lock_guard<std::mutex> g(w.env.m); w.env.is_online = false; }
        CHECK(!w.e.drain(20000));
        w.env.paused = false;
        CHECK(w.e.drain(5000000));
        t.join();
        CHECK(m.end == parallel::End::kOk && w.env.disk[7] == 8 && w.rw(true, 0, data, 8, 8).end == parallel::End::kError);
    } else {
        return 2;
    }
    if (g_failures) return 1;
    std::puts("OK");
    return 0;
}
