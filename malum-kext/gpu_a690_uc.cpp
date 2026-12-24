// SPDX-License-Identifier: MIT
#include "gpu_a690_uc.hpp"

namespace malum::a690uc {

namespace {

/* scalars in and out as the selector needs them */
struct Shape {
    uint32_t nin, nout;
    bool sin;
};
constexpr Shape kShape[kSelectors] = {
    {1, 1, false}, {2, 2, false}, {1, 3, false}, {1, 0, false}, {0, 1, true}, {2, 0, false}, {1, 3, false},
};

bool fits32(uint64_t v) noexcept { return v <= 0xffffffffull; }

int submit(a690svc::Service &svc, uint32_t client, const Call &c) noexcept {
    if (c.sin_size < sizeof(SubmitHeader)) return a690svc::kInval;
    SubmitHeader h;
    __builtin_memcpy(&h, c.sin, sizeof h);
    if (h.nib == 0 || h.nib > a690queue::kMaxIbs || h.nbo > a690queue::kMaxBos) return a690svc::kInval;
    const size_t need = sizeof h + size_t(h.nib) * sizeof(a690queue::IbRef) + size_t(h.nbo) * sizeof(uint32_t);
    if (c.sin_size != need) return a690svc::kInval;
    /* copied out of the caller's buffer, so the request cannot change between check and use */
    a690queue::IbRef ibs[a690queue::kMaxIbs];
    uint32_t bos[a690queue::kMaxBos];
    const auto *p = static_cast<const uint8_t *>(c.sin) + sizeof h;
    __builtin_memcpy(ibs, p, h.nib * sizeof(a690queue::IbRef));
    if (h.nbo) __builtin_memcpy(bos, p + h.nib * sizeof(a690queue::IbRef), h.nbo * sizeof(uint32_t));
    uint32_t fence = 0;
    const a690queue::SubmitReq req{ibs, h.nib, h.nbo ? bos : nullptr, h.nbo};
    /* a full ring or a busy GPU makes the submitter wait here, the lock dropped; a GPU that stops making progress
     * is the watchdog's to find (kIo) */
    int rc = svc.submit(client, req, fence);
    for (uint32_t slept = 0; rc == a690svc::kAgain && c.sleep_unlocked && slept < kMaxSubmitWaitUs;) {
        const uint32_t us = c.sleep_unlocked(c.sleep_ctx, kWaitPollUs);
        slept += us ? us : 1;
        rc = svc.submit(client, req, fence);
    }
    if (rc == a690svc::kOk) c.out[0] = fence;
    return rc;
}

} // namespace

bool worth_logging(uint32_t selector, int rc, uint64_t timeout_us) noexcept {
    if (rc == a690svc::kOk || (selector != kSubmit && selector != kWait)) return false;
    return selector == kSubmit || rc != a690svc::kTimeout || timeout_us >= 1000000u;
}

bool LogLimit::allow(uint64_t now_us, uint32_t &dropped) noexcept {
    if (!used || now_us - start >= kWindowUs) {
        start = now_us;
        used = 0;
    }
    if (used == kBurst) {
        ++lost;
        return false;
    }
    ++used;
    dropped = lost;
    lost = 0;
    return true;
}

int dispatch(a690svc::Service &svc, uint32_t client, Call &c) noexcept {
    if (c.selector >= kSelectors) return a690svc::kInval;
    const Shape &s = kShape[c.selector];
    if (c.nin != s.nin || (s.nin && !c.in) || c.nout < s.nout || (s.nout && !c.out) ||
        (s.sin ? !c.sin : c.sin_size != 0)) /* the size says whether there is a structure, the pointer is always set */
        return a690svc::kInval;
    for (uint32_t i = 0; i < c.nin; ++i)
        if (c.selector != kGemNew && !fits32(c.in[i])) return a690svc::kInval;
    if (c.selector == kGemNew && !fits32(c.in[1])) return a690svc::kInval;

    int rc = a690svc::kInval;
    switch (c.selector) {
    case kGetParam:
        rc = svc.get_param(client, static_cast<uint32_t>(c.in[0]), c.out[0]);
        break;
    case kGemNew: {
        uint32_t handle = 0;
        uint64_t iova = 0;
        rc = svc.gem_new(client, c.in[0], static_cast<uint32_t>(c.in[1]), handle, iova);
        if (rc == a690svc::kOk) {
            c.out[0] = handle;
            c.out[1] = iova;
        }
        break;
    }
    case kGemImport: {
        uint32_t handle = 0;
        uint64_t iova = 0, size = 0;
        rc = svc.gem_import(client, static_cast<uint32_t>(c.in[0]), handle, iova, size);
        if (rc == a690svc::kOk) {
            c.out[0] = handle;
            c.out[1] = iova;
            c.out[2] = size;
        }
        break;
    }
    case kGemInfo: {
        a690vm::BoInfo bi{};
        rc = svc.gem_info(client, static_cast<uint32_t>(c.in[0]), bi);
        if (rc == a690svc::kOk) {
            c.out[0] = bi.iova;
            c.out[1] = bi.size;
            c.out[2] = bi.flags;
        }
        break;
    }
    case kGemClose:
        rc = svc.gem_close(client, static_cast<uint32_t>(c.in[0]));
        break;
    case kSubmit:
        rc = submit(svc, client, c);
        break;
    case kWait: {
        if (c.in[1] > kMaxWaitUs) return a690svc::kInval;
        const uint32_t fence = static_cast<uint32_t>(c.in[0]), timeout = static_cast<uint32_t>(c.in[1]);
        for (uint32_t slept = 0;;) {
            rc = svc.poll(client, fence); /* re-checks the client: it may have closed while we slept */
            if (rc != a690svc::kAgain) break;
            if (slept >= timeout || !c.sleep_unlocked) {
                rc = a690svc::kTimeout;
                break;
            }
            const uint32_t us = c.sleep_unlocked(c.sleep_ctx, kWaitPollUs);
            slept = us > timeout - slept ? timeout : slept + (us ? us : 1); /* no overflow, always progresses */
        }
        break;
    }
    }
    c.nout = rc == a690svc::kOk ? s.nout : 0;
    return rc;
}

} // namespace malum::a690uc
