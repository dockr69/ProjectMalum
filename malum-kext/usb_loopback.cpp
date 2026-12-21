/* QEMU test backend for the Q8B USB gadget (built only with build_malum_kext.py --usb-loopback): a scripted
 * host that attaches, resets, and sends the setup packets a Mac sends while it enumerates and configures the
 * device. Every endpoint 0 and IN transfer completes in full at once; bulk OUT transfers stay pending (the host
 * never sends data). It proves the Apple side (family, configuration, NCM function), not any hardware. */

#include "usb_loopback.hpp"
#include "usbdev_abi.hpp"
#include "vma2_kpi.hpp"

namespace ravyn::usb_loopback {

namespace {

using usbdev_q8b::UsbHw;

constexpr uint32_t kRing = 64u;
constexpr uint32_t kStepMs = 10u;
constexpr uint32_t kSetupWaitMs = 3000u;

struct Done {
    uint8_t addr;
    uint32_t len, ticket;
};

IOLock *g_lock = nullptr;
Done g_ring[kRing]{};
uint32_t g_head = 0u, g_count = 0u;
uint32_t g_starts[32]{}; /* accepted queue calls per physical endpoint: the completion tickets */
volatile bool g_ready = false;
volatile bool g_connected = false;
volatile bool g_idle = true;

/* GET_DESCRIPTOR device (64), SET_ADDRESS 7, device (18), configuration (9, 255), SET_CONFIGURATION 1, and
 * SET_INTERFACE 1 alt 1 (the NCM data interface's active setting). */
const uint8_t kScript[][8] = {
    {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x40, 0x00}, {0x00, 0x05, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00}, {0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0x09, 0x00},
    {0x80, 0x06, 0x00, 0x02, 0x00, 0x00, 0xff, 0x00}, {0x00, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0x01, 0x0b, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00},
};

bool hw_activate(uint8_t, uint8_t, uint16_t) noexcept {
    return true;
}
void hw_nothing(uint8_t) noexcept {}
bool hw_queue(uint8_t addr, uint64_t, uint32_t len, bool) noexcept {
    uint32_t &starts = g_starts[((addr & 0x0fu) << 1) | (addr >> 7)];
    if ((addr & 0x7fu) != 0u && !(addr & 0x80u)) { /* bulk/interrupt OUT: no host data */
        ++starts;
        return true;
    }
    kpi_IOLockLock(g_lock);
    const bool room = g_count < kRing;
    if (room) {
        g_ring[(g_head + g_count) % kRing] = Done{addr, len, ++starts};
        ++g_count;
    }
    kpi_IOLockUnlock(g_lock);
    return room;
}
void hw_stall(uint8_t addr, bool on) noexcept {
    if (on) klog("[Q8B-USB] loopback: ep 0x%02x stalled\n", addr);
}
void hw_set_address(uint8_t addr) noexcept {
    klog("[Q8B-USB] loopback: address %u\n", addr);
}
void hw_connect(bool on) noexcept {
    g_connected = on;
}
void hw_ep0_idle() noexcept {
    g_idle = true;
}
void hw_ready() noexcept {
    g_ready = true;
}
bool hw_halt() noexcept { /* no DMA: the loopback copies under the host thread */
    g_connected = false;
    return true;
}

/* Sleeps in steps until `flag` is set, at most `ms`. */
bool wait_for(const volatile bool &flag, uint32_t ms) noexcept {
    for (uint32_t t = 0u; !flag; t += 100u) {
        if (t >= ms) return false;
        kpi_IOSleep(100u);
    }
    return true;
}

bool pop(Done &d) noexcept {
    kpi_IOLockLock(g_lock);
    const bool any = g_count != 0u;
    if (any) {
        d = g_ring[g_head];
        g_head = (g_head + 1u) % kRing;
        --g_count;
    }
    kpi_IOLockUnlock(g_lock);
    return any;
}

void pump() noexcept {
    Done d{};
    while (pop(d))
        usbdev_q8b::on_complete(d.addr, d.len, true, d.ticket);
}

/* Pumps completions until the control transfer is over, at most kSetupWaitMs. */
bool wait_idle() noexcept {
    for (uint32_t t = 0u; t < kSetupWaitMs; t += kStepMs) {
        pump();
        if (g_idle) return true;
        kpi_IOSleep(kStepMs);
    }
    return false;
}

void host_thread(void *) noexcept {
    if (!wait_for(g_ready, 60000u)) {
        klog("[Q8B-USB] loopback: the controller never became ready\n");
        return;
    }
    klog("[Q8B-USB] loopback: cable attached\n");
    usbdev_q8b::on_cable(true);
    if (!wait_for(g_connected, 10000u)) {
        klog("[Q8B-USB] loopback: the controller never went on the bus\n");
        return;
    }
    klog("[Q8B-USB] loopback: on the bus, resetting\n");
    usbdev_q8b::on_reset();
    usbdev_q8b::on_connect_done(usbdev::abi::kSpeedHigh);
    for (const auto &setup : kScript) {
        if (!wait_idle())
            klog("[Q8B-USB] loopback: control transfer still running, sending the next setup\n");
        g_idle = false;
        klog("[Q8B-USB] loopback: setup %02x %02x %02x%02x\n", setup[0], setup[1], setup[3], setup[2]);
        usbdev_q8b::on_setup(setup);
    }
    if (!wait_idle()) klog("[Q8B-USB] loopback: last control transfer did not finish\n");
    for (uint32_t t = 0u; t < 30000u; t += kStepMs) { /* keep completing interrupt IN notifications */
        pump();
        kpi_IOSleep(kStepMs);
    }
    klog("[Q8B-USB] loopback: host done\n");
}

} // namespace

UsbHw backend() noexcept {
    if (!g_lock) {
        g_lock = kpi_IOLockAlloc();
        (void)kpi_IOCreateThread(host_thread, nullptr);
    }
    return UsbHw{hw_activate,    hw_nothing, hw_nothing,  hw_queue, hw_stall,
                 hw_set_address, hw_connect, hw_ep0_idle, hw_ready, hw_halt};
}

} // namespace ravyn::usb_loopback
