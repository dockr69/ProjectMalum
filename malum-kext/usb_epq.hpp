#pragma once
/* The per-endpoint request FIFO under usbdev_q8b: one transfer in flight, the rest queued. KPI-free so the host
 * tests drive it (tests/usb_epq_driver.cpp). Everything runs on the controller's work loop.
 *
 * - Each start the hardware accepts gets the next ticket (starts); a completion names the ticket of the
 *   transfer it ends, so one the hardware reported before an abort cannot end the request queued after it.
 * - While a request is handed back (complete) or the queue is flushed, nothing starts: the owner may queue
 *   again from inside its completion, and that request waits for the kick that follows. */

#include <stdint.h>

namespace ravyn::usbdev_q8b {

inline constexpr uint32_t kQueueDepth = 16u;

struct EpQueue {
    void *q[kQueueDepth];
    uint32_t head, count;
    bool busy, hold;
    uint32_t starts; /* hardware starts accepted on this endpoint: the ticket of the one in flight */
};

struct EpOps {
    /* Starts tag on the hardware: 0, or the status to hand it back with. */
    int32_t (*start)(uint8_t addr, void *tag) noexcept;
    /* Hands tag back to its owner, who may queue again from inside. */
    void (*complete)(uint8_t addr, void *tag, uint32_t actual, int32_t status) noexcept;
};

inline void epq_finish(EpQueue &e, uint8_t addr, uint32_t actual, int32_t status, const EpOps &ops) noexcept {
    if (e.count == 0u) return;
    void *tag = e.q[e.head];
    e.head = (e.head + 1u) % kQueueDepth;
    --e.count;
    e.busy = false;
    const bool held = e.hold;
    e.hold = true;
    ops.complete(addr, tag, actual, status);
    e.hold = held;
}

/* Starts the head request unless one is in flight; a refused one is handed back and the next tried, at most
 * kQueueDepth times, so an owner that requeues every failure cannot spin. */
inline void epq_kick(EpQueue &e, uint8_t addr, const EpOps &ops) noexcept {
    for (uint32_t tries = 0u; tries < kQueueDepth && !e.busy && !e.hold && e.count != 0u; ++tries) {
        e.busy = true;
        const int32_t err = ops.start(addr, e.q[e.head]);
        if (err == 0) {
            ++e.starts;
            return;
        }
        e.busy = false;
        epq_finish(e, addr, 0u, err, ops);
    }
}

inline bool epq_enqueue(EpQueue &e, uint8_t addr, void *tag, const EpOps &ops) noexcept {
    if (e.count == kQueueDepth) return false;
    e.q[(e.head + e.count) % kQueueDepth] = tag;
    ++e.count;
    epq_kick(e, addr, ops);
    return true;
}

/* The hardware finished the transfer with this ticket: hand it back and start the next. False for a stale
 * completion (nothing in flight, or another transfer's ticket), which is dropped. */
inline bool epq_done(EpQueue &e, uint8_t addr, uint32_t actual, int32_t status, uint32_t ticket,
                     const EpOps &ops) noexcept {
    if (!e.busy || ticket != e.starts) return false;
    epq_finish(e, addr, actual, status, ops);
    epq_kick(e, addr, ops);
    return true;
}

/* Hands back every request queued when it is called (the hardware has already ended the one in flight);
 * those queued again meanwhile stay, and start now only if restart. */
inline void epq_flush(EpQueue &e, uint8_t addr, int32_t status, bool restart, const EpOps &ops) noexcept {
    const bool held = e.hold;
    e.hold = true;
    for (uint32_t n = e.count; n != 0u && e.count != 0u; --n)
        epq_finish(e, addr, 0u, status, ops);
    e.busy = false;
    e.hold = held;
    if (restart) epq_kick(e, addr, ops);
}

} // namespace ravyn::usbdev_q8b
