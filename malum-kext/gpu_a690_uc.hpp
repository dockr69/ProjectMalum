// SPDX-License-Identifier: MIT
#pragma once
/* P3, the A690 user client's method table, KPI-free: decodes an externalMethod call (selector, scalars, one
 * input structure) into a690svc::Service calls. Every count and size must match exactly and every scalar that
 * names a 32-bit quantity must fit in 32 bits, so a malformed call never reaches the service. The IOKit part
 * (the IOUserClient, its lock around the service, mapping a buffer for clientMemoryForType) stays outside.
 *
 * Selectors (scalars in -> scalars out):
 *   0 GET_PARAM  param                    -> value
 *   1 GEM_NEW    size, msm flags          -> handle, iova
 *   2 GEM_INFO   handle                   -> iova, size, buffer flags
 *   3 GEM_CLOSE  handle                   -> -
 *   4 SUBMIT     structure SubmitHeader + IbRef[nib] + uint32_t bos[nbo] -> fence
 *   5 WAIT       fence, timeout_us (<= kMaxWaitUs) -> -
 *   6 GEM_IMPORT IOSurface id              -> handle, iova, size
 * SUBMIT and WAIT never sleep with the caller's lock held: between polls it calls Call::sleep_unlocked, which drops the
 * user client's lock, sleeps and takes it again (without that callback a pending fence is kTimeout at once). */

#include <stddef.h>
#include <stdint.h>

#include "gpu_a690_service.hpp"

namespace malum::a690uc {

enum : uint32_t { kGetParam = 0, kGemNew = 1, kGemInfo = 2, kGemClose = 3, kSubmit = 4, kWait = 5, kGemImport = 6,
                  kSelectors = 7 };
inline constexpr uint32_t kMaxWaitUs = 10u * 1000u * 1000u, kWaitPollUs = 50;
/* SUBMIT waits for its turn this long before it returns kAgain (the caller then calls again). */
inline constexpr uint32_t kMaxSubmitWaitUs = 2u * 1000u * 1000u;

struct SubmitHeader {
    uint32_t nib, nbo;
};
static_assert(sizeof(a690queue::IbRef) == 16, "IbRef is part of the user ABI");

struct Call {
    uint32_t selector;
    const uint64_t *in;
    uint32_t nin;
    uint64_t *out;
    uint32_t nout; /* capacity in, count written out */
    const void *sin;
    size_t sin_size;
    void *sleep_ctx;
    /* sleeps about `us` with the lock dropped; returns the microseconds it actually slept (the wait timeout
     * counts those) */
    uint32_t (*sleep_unlocked)(void *ctx, uint32_t us);
};

/* IOReturn for an a690svc code (kIOReturnError for anything unknown). */
constexpr uint32_t to_ioreturn(int rc) noexcept {
    switch (rc) {
    case a690svc::kOk: return 0;
    case a690svc::kNoEnt: return 0xe00002f0u;   /* kIOReturnNotFound */
    case a690svc::kNoMem: return 0xe00002bdu;   /* kIOReturnNoMemory */
    case a690svc::kBusy: return 0xe00002d5u;    /* kIOReturnBusy */
    case a690svc::kInval: return 0xe00002c2u;   /* kIOReturnBadArgument */
    case a690svc::kNoSpc: return 0xe00002beu;   /* kIOReturnNoResources */
    case a690svc::kAgain: return 0xe00002d8u;   /* kIOReturnNotReady */
    case a690svc::kTimeout: return 0xe00002d6u; /* kIOReturnTimeout */
    case a690svc::kIo: return 0xe00002cau;      /* kIOReturnIOError */
    default: return 0xe00002bcu;                /* kIOReturnError */
    }
}

/* Whether an answer goes to the kernel log: every refused SUBMIT and failed WAIT (without one nobody learns why a
 * program lost its device). A wait that merely timed out counts from one second on, shorter ones are polls. */
bool worth_logging(uint32_t selector, int rc, uint64_t timeout_us) noexcept;

/* At most kBurst lines per kWindowUs; `dropped` gets the number suppressed since the last allowed one. */
struct LogLimit {
    static constexpr uint32_t kBurst = 8;
    static constexpr uint64_t kWindowUs = 5u * 1000u * 1000u;
    uint64_t start = 0;
    uint32_t used = 0, lost = 0;
    bool allow(uint64_t now_us, uint32_t &dropped) noexcept;
};

/* a690svc error codes; kInval for an unknown selector or a malformed call. */
int dispatch(a690svc::Service &svc, uint32_t client, Call &call) noexcept;

} // namespace malum::a690uc
