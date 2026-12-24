// SPDX-License-Identifier: MIT
#include "gpu_a690_service.hpp"

#include "placement_new.hpp" /* placement new only */

namespace malum::a690svc {

namespace {

constexpr uint32_t kPollUs = 50;

/* client id = generation << 16 | slot + 1; vm id for fault decoding = the same */
constexpr uint32_t make_id(uint32_t slot, uint16_t gen) noexcept { return uint32_t(gen) << 16 | (slot + 1); }

int vm_err(int rc) noexcept {
    switch (rc) {
    case a690vm::kOk: return kOk;
    case a690vm::kNoEnt: return kNoEnt;
    case a690vm::kNoMem: return kNoMem;
    case a690vm::kBusy: return kBusy;
    case a690vm::kNoSpc: return kNoSpc;
    case a690vm::kTimeout: return kTimeout;
    default: return kInval;
    }
}

int queue_err(int rc) noexcept {
    switch (rc) {
    case a690queue::kOk: return kOk;
    case a690queue::kNoEnt: return kNoEnt;
    case a690queue::kIo: return kIo;
    case a690queue::kAgain: return kAgain;
    case a690queue::kTimeout: return kTimeout;
    default: return kInval;
    }
}

} // namespace

Service::Client *Service::find(uint32_t client) noexcept {
    const uint32_t idx = (client & 0xffffu) - 1, gen = client >> 16;
    if ((client & 0xffffu) == 0 || idx >= kMaxClients || gen == 0) return nullptr;
    Client &c = clients_[idx];
    return c.live && c.gen == gen ? &c : nullptr;
}

void Service::destroy(Client &c) noexcept {
    if (c.vm) {
        c.vm->destroy();
        c.vm->~Vm();
        obj_.free(obj_.ctx, c.vm, sizeof(a690vm::Vm));
    }
    const uint16_t gen = c.gen;
    c = Client{};
    c.gen = gen;
}

int Service::open(uint32_t &client, uint64_t owner) noexcept {
    reap();
    uint32_t idx = kMaxClients;
    for (uint32_t i = 0; i < kMaxClients; ++i)
        if (!clients_[i].live && !clients_[i].zombie) {
            idx = i;
            break;
        }
    uint32_t held = 0; /* zombies count: their slots and tables are not free yet */
    for (const Client &o : clients_) held += owner && o.owner == owner && (o.live || o.zombie);
    if (idx == kMaxClients || held >= kMaxClientsPerProcess) return kNoSpc;
    void *mem = obj_.alloc(obj_.ctx, sizeof(a690vm::Vm));
    if (!mem) return kNoMem;
    auto *vm = new (mem) a690vm::Vm();
    if (vm->init(smmu_, mem_, 0) != a690vm::kOk) {
        vm->~Vm();
        obj_.free(obj_.ctx, mem, sizeof(a690vm::Vm));
        return kNoMem;
    }
    Client &c = clients_[idx];
    const uint16_t gen = static_cast<uint16_t>(c.gen + 1 == 0x10000 ? 1 : c.gen + 1);
    c = Client{vm, 0, 0, false, false, gen, true, false, false, owner, 0, 0, {}, 0, 0};
    client = make_id(idx, gen);
    return kOk;
}

int Service::close(uint32_t client) noexcept {
    Client *c = find(client);
    if (!c) return kNoEnt;
    uint32_t seqno = 0;
    const int rc = retire(*c->vm, seqno);
    c->live = false;
    c->zombie = true;
    /* without the switch on the ring the table may stay current until the GPU is reset */
    c->retiring = rc == a690queue::kOk;
    c->retire_seqno = seqno;
    if (rc != a690queue::kOk) return queue_err(rc);
    reap();
    return kOk;
}

int Service::get_param(uint32_t client, uint32_t param, uint64_t &value) noexcept {
    if (!find(client)) return kNoEnt;
    switch (param) {
    case kParamGpuId: value = kGpuId; return kOk;
    case kParamGmemSize: value = kGmemSize; return kOk;
    case kParamChipId: value = kChipId; return kOk;
    case kParamGmemBase: value = kGmemBase; return kOk;
    case kParamPriorities: value = 1; return kOk;
    case kParamFaults: value = find(client)->faults; return kOk;
    case kParamVaStart: value = a690vm::kVaBase; return kOk;
    case kParamVaSize: value = a690vm::kVaSize; return kOk;
    default: return kInval;
    }
}

int Service::gem_new(uint32_t client, uint64_t size, uint32_t flags, uint32_t &handle, uint64_t &iova) noexcept {
    Client *c = find(client);
    if (!c) return kNoEnt;
    if ((flags & ~(kMsmBoGpuReadOnly | kMsmBoCacheMask)) != 0) return kInval;
    uint32_t vflags = (flags & kMsmBoGpuReadOnly) ? a690vm::kBoGpuReadOnly : 0;
    switch (flags & kMsmBoCacheMask) {
    case 0:
    case kMsmBoWc:
    case kMsmBoUncached: vflags |= a690vm::kBoCpuWc; break;
    case kMsmBoCached: vflags |= a690vm::kBoCpuCached; break;
    default: return kInval; /* two modes, or CACHED_COHERENT (no evidence for a coherent CPU path here) */
    }
    c->vm->reap(q_.completed());
    return vm_err(c->vm->bo_new(size, vflags, handle, iova));
}

int Service::gem_import(uint32_t client, uint32_t surface, uint32_t &handle, uint64_t &iova,
                        uint64_t &size) noexcept {
    Client *c = find(client);
    if (!c) return kNoEnt;
    if (surface == 0 || !mem_.open_surface) return kInval;
    c->vm->reap(q_.completed());
    uint64_t bytes = 0;
    const uint64_t cookie = mem_.open_surface(mem_.ctx, client, surface, &bytes);
    if (cookie == 0) return kNoEnt;
    /* the screen's memory is mapped write-combined by its other users: no cached alias of it */
    const uint32_t mode = surface == kScreenSurface ? a690vm::kBoCpuWc
                          : mem_.coherent_surfaces     ? a690vm::kBoCpuCached | a690vm::kBoGpuCoherent
                                                       : a690vm::kBoCpuCached;
    if (const int rc = c->vm->bo_adopt(cookie, bytes, mode, handle, iova); rc != a690vm::kOk)
        return vm_err(rc);
    size = bytes;
    return kOk;
}

int Service::gem_info(uint32_t client, uint32_t handle, a690vm::BoInfo &out) noexcept {
    Client *c = find(client);
    if (!c) return kNoEnt;
    return vm_err(c->vm->bo_info(handle, out));
}

int Service::gem_close(uint32_t client, uint32_t handle) noexcept {
    Client *c = find(client);
    if (!c) return kNoEnt;
    return vm_err(c->vm->bo_close(handle, q_.completed()));
}

int Service::submit(uint32_t client, const a690queue::SubmitReq &req, uint32_t &fence) noexcept {
    Client *c = find(client);
    if (!c) return kNoEnt;
    if (c->banned) return kIo;
    reap();
    if (q_.dead()) {
        c->ticket = 0;
        return kIo;
    }
    /* at its own limit: not in line, it holds nobody back */
    if (c->nsent >= kMaxInFlight && !gpu_ring::fence_passed(q_.completed(), c->sent[c->nsent % kMaxInFlight])) {
        c->ticket = 0;
        return kAgain;
    }
    const uint64_t now = q_.now_us();
    const int rc = behind(*c, now) ? kAgain : queue_err(q_.submit(*c->vm, client, req, fence));
    if (rc == kAgain) {
        if (!c->ticket) c->ticket = ++tickets_;
        c->seen_us = now;
    } else {
        c->ticket = 0;
    }
    if (rc == kOk) {
        c->sent[c->nsent % kMaxInFlight] = fence;
        c->nsent = c->nsent + 1 == 2 * kMaxInFlight ? kMaxInFlight : c->nsent + 1;
        c->last_seqno = fence;
        c->submitted = true;
        owner_[fence % kOwnerSlots] = client;
    }
    return rc;
}

bool Service::behind(const Client &c, uint64_t now) const noexcept {
    for (const Client &o : clients_)
        if (&o != &c && o.live && !o.banned && o.ticket && now - o.seen_us < kWaiterStaleUs &&
            (!c.ticket || o.ticket < c.ticket))
            return true;
    return false;
}

int Service::poll(uint32_t client, uint32_t fence) noexcept {
    if (!find(client)) return kNoEnt;
    if (!gpu_ring::fence_passed(q_.last(), fence)) return kInval;
    if (lost(fence)) return kIo;
    if (!gpu_ring::fence_passed(q_.completed(), fence)) return q_.dead() ? kIo : kAgain;
    reap();
    return kOk;
}

int Service::wait(uint32_t client, uint32_t fence, uint32_t timeout_us) noexcept {
    if (!find(client)) return kNoEnt;
    if (lost(fence)) return kIo;
    const int rc = q_.wait(fence, timeout_us, kPollUs);
    reap();
    return queue_err(rc);
}

bool Service::lost(uint32_t fence) const noexcept {
    for (uint32_t i = 0; i < nlost_; ++i)
        if (!gpu_ring::fence_passed(lost_[i].from, fence) && gpu_ring::fence_passed(lost_[i].to, fence)) return true;
    return false;
}

bool Service::may_reset() const noexcept { return q_.dead() && may_revive(); }

uint32_t Service::reset_begin() noexcept {
    const Lost l{q_.completed(), q_.last()};
    if (l.from != l.to) {
        if (nlost_ == kLostRanges) {
            lost_[0].to = lost_[1].to; /* merge the two oldest */
            for (uint32_t i = 1; i + 1 < nlost_; ++i) lost_[i] = lost_[i + 1];
            --nlost_;
        }
        lost_[nlost_++] = l;
    }
    for (Client &c : clients_) /* the culprit was counted when the hang was declared */
        if (c.live && !c.banned && c.submitted && !gpu_ring::fence_passed(l.from, c.last_seqno)) ++c.faults;
    return l.to;
}

void Service::reset_done() noexcept {
    q_.restart();
    watching_ = false;
    for (Client &c : clients_) c.nsent = 0; /* nothing is outstanding */
    for (Client &c : clients_)
        if (c.zombie && c.retiring) c.retire_seqno = q_.last(); /* the reset took the GPU off every table */
    reap();
}

void Service::hang() noexcept {
    hang_us_[nhangs_++ % (kMaxRevives + 1)] = now_us_;
    const uint32_t done = q_.completed();
    culprit_ = done != q_.last() ? owner_[(done + 1) % kOwnerSlots] : 0;
    q_.fail();
    if (Client *c = find(culprit_)) {
        c->banned = true;
        ++c->faults;
    }
}

int Service::retire(a690vm::Vm &vm, uint32_t &seqno) noexcept {
    const uint32_t before = q_.last();
    const int rc = q_.retire_vm(vm, seqno);
    if (rc == a690queue::kOk && seqno != before) owner_[seqno % kOwnerSlots] = 0; /* the service's own */
    return rc;
}

bool Service::may_revive() const noexcept {
    if (nhangs_ <= kMaxRevives) return true;
    /* the (kMaxRevives + 1)-th most recent hang must have left the window */
    const uint64_t oldest = hang_us_[nhangs_ % (kMaxRevives + 1)];
    return now_us_ - oldest > kReviveWindowUs;
}

void Service::watchdog(uint64_t now_us) noexcept {
    const uint32_t done = q_.completed();
    now_us_ = now_us;
    if (q_.dead() && done == q_.last() && may_revive()) q_.revive(); /* finished after all */
    if (q_.dead() || done == q_.last()) { /* stopped, or nothing outstanding */
        watching_ = false;
        return;
    }
    if (!watching_ || done != seen_fence_) {
        watching_ = true;
        seen_fence_ = done;
        seen_us_ = now_us;
        return;
    }
    if (now_us - seen_us_ >= kHangUs) {
        hang();
        watching_ = false;
    }
}

void Service::reap() noexcept {
    const uint32_t done = q_.completed();
    for (Client &c : clients_) {
        if (c.live) {
            c.vm->reap(done);
        } else if (c.zombie && !c.retiring && !q_.dead()) {
            /* the switch off its table could not be queued at close: try again */
            uint32_t seqno = 0;
            if (retire(*c.vm, seqno) == a690queue::kOk) {
                c.retiring = true;
                c.retire_seqno = seqno;
            }
        } else if (c.zombie && c.retiring && gpu_ring::fence_passed(done, c.retire_seqno)) {
            destroy(c);
        }
    }
}

State Service::state(uint32_t client) noexcept {
    State st{q_.completed(), q_.last(), q_.ring_space(), 0, 0, q_.dead()};
    for (const Client &c : clients_) st.waiting += c.live && c.ticket;
    if (const Client *c = find(client))
        for (uint32_t i = 0; i < kMaxInFlight && i < c->nsent; ++i)
            st.outstanding += !gpu_ring::fence_passed(st.completed, c->sent[i]);
    return st;
}

bool Service::banned(uint32_t client) const noexcept {
    const uint32_t idx = (client & 0xffffu) - 1u, gen = client >> 16;
    if ((client & 0xffffu) == 0 || idx >= kMaxClients || gen == 0) return false;
    const Client &c = clients_[idx];
    return c.live && c.gen == gen && c.banned;
}

uint32_t Service::clients() const noexcept {
    uint32_t n = 0;
    for (const Client &c : clients_) n += c.live;
    return n;
}

uint32_t Service::zombies() const noexcept {
    uint32_t n = 0;
    for (const Client &c : clients_) n += c.zombie;
    return n;
}

void Service::shutdown() noexcept {
    for (Client &c : clients_)
        if (c.live || c.zombie) destroy(c);
}

} // namespace malum::a690svc
