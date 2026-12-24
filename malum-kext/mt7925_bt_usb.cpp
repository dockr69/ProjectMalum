/* Binds mt7925_bt (bring-up and data path) to the xHCI driver. The controller's worker reports completions under
 * its lock; one thread of this file runs the bring-up and hands packets to the port outside that lock. */
#include "mt7925_bt_usb.hpp"

#include "device_memory.hpp"
#include "vma2_kpi.hpp"

namespace malum::bt_usb {

__attribute__((weak)) mt7925bt::Firmware firmware(const char *) noexcept {
    return {nullptr, 0u};
}
__attribute__((weak)) bt::Host port_attach(const bt::Controller &) noexcept {
    return {nullptr, nullptr, nullptr};
}

namespace {

using mt7925bt::Io;
namespace raw = xhci::raw;

constexpr uint32_t kTransfers = 4u;    /* queued per pipe */
constexpr uint32_t kSlotBytes = 2048u; /* buffer of one bulk or event transfer */
enum Pipe : uint32_t { kEventPipe, kAclInPipe, kAclOutPipe, kPipes };
constexpr uint8_t kEpBulkOut = 2u, kEpBulkIn = 6u, kEpInterruptIn = 7u; /* xHCI endpoint types */
constexpr uint32_t kCodeSuccess = 1u, kCodeShort = 13u;

struct State {
    IOLock *send_lock; /* the port's send() against re-initialising the driver */
    mt7925bt::Driver driver;
    /* all below: under the controller lock */
    bool present, failed, memory;
    uint32_t generation, driver_generation;
    uint8_t hc, slot;
    uint8_t dci[kPipes];
    raw::Ring ring[kPipes];
    raw::Page data[kPipes];
    uint32_t xfer[kPipes];                 /* TRB length of the IN pipes */
    uint32_t queued[kPipes], done[kPipes]; /* IN: done - taken wait; OUT: queued - done are busy */
    uint32_t taken[kPipes];
    uint32_t length[kPipes][kTransfers];
};
State *g_bt = nullptr;

uint8_t *buffer(Pipe p, uint32_t n) {
    return g_bt->data[p].va + (n % kTransfers) * kSlotBytes;
}
uint64_t buffer_dma(Pipe p, uint32_t n) {
    return g_bt->data[p].dma + (n % kTransfers) * kSlotBytes;
}

void queue_locked(Pipe p, uint32_t n, uint32_t len) {
    raw::queue_locked(g_bt->hc, g_bt->slot, g_bt->dci[p], g_bt->ring[p], buffer_dma(p, n), len);
}

/* Takes the controller lock; false when the device this driver was started for is not there any more. */
struct Locked {
    const uint8_t hc;
    bool ok;
    Locked() noexcept : hc(g_bt->hc) {
        raw::lock(hc);
        ok = g_bt->present && g_bt->generation == g_bt->driver_generation && raw::online_locked(hc);
    }
    ~Locked() { raw::unlock(hc); }
};

Io control_in(void *, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint8_t *data, uint16_t len,
              uint32_t *got) {
    Locked l;
    if (!l.ok) return Io::kGone;
    *got = 0u;
    return raw::control_locked(l.hc, g_bt->slot, type, req, value, index, len, data, got) ? Io::kOk
                                                                                          : Io::kError;
}

Io control_out(void *, uint8_t type, uint8_t req, uint16_t value, uint16_t index, const uint8_t *data,
               uint16_t len) {
    uint8_t copy[mt7925bt::kMaxCommand]; /* the driver's transfer takes a writable buffer */
    if (len > sizeof(copy)) return Io::kError;
    mem_copy(copy, data, len);
    Locked l;
    if (!l.ok) return Io::kGone;
    uint32_t got = 0u;
    return raw::control_locked(l.hc, g_bt->slot, type, req, value, index, len, copy, &got) ? Io::kOk
                                                                                           : Io::kError;
}

Io receive(Pipe p, uint8_t *data, uint32_t cap, uint32_t *got) {
    Locked l;
    if (!l.ok) return Io::kGone;
    if (g_bt->failed) return Io::kError;
    if (g_bt->done[p] == g_bt->taken[p]) return Io::kNone;
    const uint32_t n = g_bt->taken[p], len = g_bt->length[p][n % kTransfers];
    __asm__ volatile("dsb ld" ::: "memory");
    mem_copy(data, buffer(p, n), len < cap ? len : cap);
    *got = len;
    ++g_bt->taken[p];
    queue_locked(p, n, g_bt->xfer[p]);
    return Io::kOk;
}
Io interrupt_in(void *, uint8_t *data, uint32_t cap, uint32_t *got) {
    return receive(kEventPipe, data, cap, got);
}
Io bulk_in(void *, uint8_t *data, uint32_t cap, uint32_t *got) {
    return receive(kAclInPipe, data, cap, got);
}

Io bulk_out(void *, const uint8_t *data, uint32_t len) {
    Locked l;
    if (!l.ok) return Io::kGone;
    if (g_bt->failed || len > kSlotBytes) return Io::kError;
    const uint32_t n = g_bt->queued[kAclOutPipe];
    if (n - g_bt->done[kAclOutPipe] >= kTransfers) return Io::kNone;
    mem_copy(buffer(kAclOutPipe, n), data, len);
    ++g_bt->queued[kAclOutPipe];
    queue_locked(kAclOutPipe, n, len);
    return Io::kOk;
}

void sleep_us(void *, uint32_t us) {
    if (us < 1000u)
        udelay(us);
    else
        kpi_IOSleep(us / 1000u);
}
uint64_t now_us(void *) {
    return now_usec();
}
void log_line(void *, const char *fmt, uint32_t a, uint32_t b) {
    klog(fmt, a, b);
}

bool send(void *, bt::Packet type, const uint8_t *data, size_t len) {
    kpi_IOLockLock(g_bt->send_lock);
    const bool taken = g_bt->driver.send(type, data, len);
    kpi_IOLockUnlock(g_bt->send_lock);
    return taken;
}

void thread(void *) {
    const mt7925bt::Usb usb{nullptr,  control_in, control_out, interrupt_in, bulk_in,
                            bulk_out, sleep_us,   now_us,      log_line};
    const bt::Host host = port_attach(bt::Controller{nullptr, send});
    klog("[Q8B-BT] serial port side: %s\n", host.received ? "attached" : "missing, bring-up only");
    for (;;) {
        if (g_bt->driver.up()) {
            const mt7925bt::Fault f = g_bt->driver.poll();
            if (f != mt7925bt::Fault::kOk) klog("[Q8B-BT] stopped: %s\n", mt7925bt::fault_name(f));
            kpi_IOSleep(2u);
            continue;
        }
        raw::lock(g_bt->hc);
        const bool fresh = g_bt->present && g_bt->generation != g_bt->driver_generation;
        raw::unlock(g_bt->hc);
        if (!fresh) {
            kpi_IOSleep(100u);
            continue;
        }
        kpi_IOLockLock(g_bt->send_lock);
        raw::lock(g_bt->hc);
        g_bt->driver_generation = g_bt->generation;
        raw::unlock(g_bt->hc);
        g_bt->driver.init(usb, host);
        kpi_IOLockUnlock(g_bt->send_lock);
        klog("[Q8B-BT] bring-up starts\n");
        const uint64_t start = now_usec();
        const mt7925bt::Fault f = g_bt->driver.bring_up(firmware);
        const auto ms = static_cast<uint32_t>((now_usec() - start) / 1000u);
        if (f == mt7925bt::Fault::kOk)
            klog("[Q8B-BT] controller is up after %u ms\n", ms);
        else
            klog("[Q8B-BT] bring-up failed after %u ms: %s\n", ms, mt7925bt::fault_name(f));
    }
}

bool create_state() {
    auto *s = static_cast<State *>(kpi_IOMallocData(sizeof(State)));
    if (!s) return false;
    mem_zero(s, sizeof(State));
    s->send_lock = kpi_IOLockAlloc();
    if (!s->send_lock) return false;
    g_bt = s;
    return true;
}

uint32_t round_up(uint32_t n, uint32_t mps) {
    return (n + mps - 1u) / mps * mps;
}

/* As the HID path of the xHCI driver: the interval is 125 us << exponent. */
uint8_t interval_exponent(uint8_t speed, uint8_t interval) {
    if (speed >= 3u) return interval ? static_cast<uint8_t>(interval - 1u) : 6u;
    const uint32_t frames = interval ? interval * 8u : 64u;
    uint8_t e = 3u;
    while (e < 10u && (2u << e) <= frames)
        ++e;
    return e;
}

} // namespace

void offer_locked(const raw::Device &dev, uint16_t vid, uint16_t pid, const uint8_t *cfg,
                  uint32_t len) noexcept {
    int on = 0;
    if (!kpi_PE_parse_boot_argn("malum_bt", &on, sizeof(on)) || on != 1) return;
    const mt7925bt::Layout l = mt7925bt::find_layout(cfg, len, nullptr, nullptr);
    const bool known = mt7925bt::known_device(vid, pid);
    if (!l.found && !known) return;
    klog("[Q8B-BT] device %04x:%04x slot %u speed %u\n", vid, pid, dev.slot, dev.speed);
    (void)mt7925bt::find_layout(cfg, len, log_line, nullptr);
    if (!l.found || !known) {
        klog("[Q8B-BT] not taken: %s\n", known ? "no Bluetooth interface" : "not a known MT7925 id");
        return;
    }
    if (!g_bt && !create_state()) {
        klog("[Q8B-BT] out of memory\n");
        return;
    }
    if (g_bt->present) {
        klog("[Q8B-BT] a controller is already attached\n");
        return;
    }
    g_bt->hc = dev.hc; /* from here on the slot's teardown frees what is allocated */
    g_bt->slot = dev.slot;
    g_bt->memory = true;
    const mt7925bt::Endpoint *ep[kPipes] = {&l.interrupt_in, &l.bulk_in, &l.bulk_out};
    static constexpr uint8_t kTypes[kPipes] = {kEpInterruptIn, kEpBulkIn, kEpBulkOut};
    raw::Endpoint xep[kPipes];
    for (uint32_t p = 0u; p < kPipes; ++p) {
        if (ep[p]->mps > 1024u) {
            klog("[Q8B-BT] endpoint 0x%02x: max packet %u\n", ep[p]->address, ep[p]->mps);
            return;
        }
        if (!raw::alloc_page_locked(g_bt->ring[p].page) || !raw::alloc_page_locked(g_bt->data[p])) {
            klog("[Q8B-BT] out of memory\n");
            return;
        }
        g_bt->ring[p].enq = 0u;
        g_bt->ring[p].pcs = 1u;
        g_bt->queued[p] = g_bt->done[p] = g_bt->taken[p] = 0u;
        const uint8_t a = ep[p]->address;
        g_bt->dci[p] = static_cast<uint8_t>((a & 0x0fu) * 2u + (a >> 7));
        xep[p] = {g_bt->dci[p],
                  kTypes[p],
                  p == kEventPipe ? interval_exponent(dev.speed, ep[p]->interval) : uint8_t(0u),
                  ep[p]->mps,
                  ep[p]->burst,
                  g_bt->ring[p].page.dma};
    }
    /* Linux's transfer sizes (260 and 1028 bytes), rounded up so that no packet can overrun them. */
    g_bt->xfer[kEventPipe] = round_up(260u, l.interrupt_in.mps);
    g_bt->xfer[kAclInPipe] = round_up(1028u, l.bulk_in.mps);
    g_bt->failed = false;
    if (!raw::configure_locked(dev, xep, kPipes)) {
        klog("[Q8B-BT] CONFIGURE_ENDPOINT failed\n");
        return;
    }
    g_bt->present = true;
    for (uint32_t n = 0u; n < kTransfers; ++n) {
        queue_locked(kEventPipe, n, g_bt->xfer[kEventPipe]);
        queue_locked(kAclInPipe, n, g_bt->xfer[kAclInPipe]);
    }
    const bool first = g_bt->generation == 0u;
    ++g_bt->generation;
    if (first) kpi_IOCreateThread(thread, nullptr);
}

void transfer_event_locked(uint8_t hc, uint8_t slot, uint8_t dci, uint32_t code, uint32_t residual) noexcept {
    if (!g_bt || !g_bt->present || g_bt->hc != hc || g_bt->slot != slot) return;
    for (uint32_t p = 0u; p < kPipes; ++p) {
        if (g_bt->dci[p] != dci) continue;
        if (code != kCodeSuccess && code != kCodeShort) {
            if (!g_bt->failed) klog("[Q8B-BT] endpoint %u: completion code %u\n", dci, code);
            g_bt->failed = true; /* no stall recovery: the driver stops */
        } else if (p == kAclOutPipe) {
            if (g_bt->done[p] != g_bt->queued[p]) ++g_bt->done[p];
        } else if (g_bt->done[p] - g_bt->taken[p] < kTransfers) {
            const uint32_t n = g_bt->done[p] % kTransfers;
            g_bt->length[p][n] = g_bt->xfer[p] - (residual < g_bt->xfer[p] ? residual : g_bt->xfer[p]);
            ++g_bt->done[p];
        }
        return;
    }
}

void slot_gone_locked(uint8_t hc, uint8_t slot, bool disabled) noexcept {
    if (!g_bt || !g_bt->memory || g_bt->hc != hc || g_bt->slot != slot) return;
    g_bt->present = false;
    g_bt->memory = false;
    for (uint32_t p = 0u; p < kPipes; ++p) {
        if (disabled) {
            raw::free_page_locked(g_bt->ring[p].page);
            raw::free_page_locked(g_bt->data[p]);
        }
        g_bt->ring[p].page = {};
        g_bt->data[p] = {};
    }
    klog("[Q8B-BT] unplugged\n");
}

} // namespace malum::bt_usb
