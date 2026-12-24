/* malum-wifid: joins one WPA2-PSK network with the Q8B's Wi-Fi driver (boot-arg malum_q8b_wifi=1) and runs the
 * handshakes. Root only. Reads name and password from a root-only file (malum_wifi_conf.hpp); logs neither, nor
 * any address. It also puts the Wi-Fi service at the end of the network service order, so that the default route
 * stays with Ethernet. Build on the Mac:
 *   clang++ -std=c++20 -O2 -arch arm64 malum-wifid.cpp malum_wpa.cpp ../wlan_frames.cpp \
 *       -framework IOKit -framework CoreFoundation -framework SystemConfiguration -o malum-wifid
 * Joined on the board on 2026-12-24. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <SystemConfiguration/SystemConfiguration.h>
#include <signal.h>
#include <stdio.h>

#include "../malum_wifi_q8b_abi.h"
#include "../wlan_frames.hpp"
#include "malum_wifi_conf.hpp"

namespace {

namespace wpa = malum::wpa;
namespace conf = malum::wifi_conf;

constexpr unsigned kTickUs = 20000, kHandshakeTicks = 500 /* 10 s */, kRetrySeconds = 5, kMaxRetrySeconds = 60;
volatile sig_atomic_t g_stop = 0;

void stop(int) {
    g_stop = 1;
}

bool call(io_connect_t c, uint32_t selector, const void *in, size_t n, void *out = nullptr, size_t m = 0) {
    size_t got = m;
    return IOConnectCallStructMethod(c, selector, in, n, out, out ? &got : nullptr) == KERN_SUCCESS && got == m;
}

io_connect_t open_driver(io_service_t &service) {
    service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(MWQ_SERVICE));
    io_connect_t c = IO_OBJECT_NULL;
    if (service && IOServiceOpen(service, mach_task_self(), 0, &c) != KERN_SUCCESS) c = IO_OBJECT_NULL;
    return c;
}

/* The interface's name, from the registry below the controller. */
CFStringRef bsd_name(io_service_t service) {
    return static_cast<CFStringRef>(IORegistryEntrySearchCFProperty(
        service, kIOServicePlane, CFSTR("BSD Name"), kCFAllocatorDefault, kIORegistryIterateRecursively));
}

/* Moves every service on `bsd` to the end of the current set's order. False if there is none yet. */
bool rank_last(CFStringRef bsd) {
    SCPreferencesRef prefs = SCPreferencesCreate(nullptr, CFSTR("malum-wifid"), nullptr);
    if (!prefs) return false;
    bool found = false;
    SCNetworkSetRef set = SCNetworkSetCopyCurrent(prefs);
    CFArrayRef services = set ? SCNetworkSetCopyServices(set) : nullptr;
    CFArrayRef order = set ? SCNetworkSetGetServiceOrder(set) : nullptr;
    CFMutableArrayRef moved = order ? CFArrayCreateMutableCopy(nullptr, 0, order) : nullptr;
    for (CFIndex i = 0; services && moved && i < CFArrayGetCount(services); ++i) {
        auto s = static_cast<SCNetworkServiceRef>(CFArrayGetValueAtIndex(services, i));
        SCNetworkInterfaceRef iface = SCNetworkServiceGetInterface(s);
        CFStringRef name = iface ? SCNetworkInterfaceGetBSDName(iface) : nullptr;
        if (!name || !CFEqual(name, bsd)) continue;
        CFStringRef id = SCNetworkServiceGetServiceID(s);
        const CFIndex at = CFArrayGetFirstIndexOfValue(moved, CFRangeMake(0, CFArrayGetCount(moved)), id);
        if (at >= 0) CFArrayRemoveValueAtIndex(moved, at);
        CFArrayAppendValue(moved, id);
        found = true;
    }
    if (found && !CFEqual(moved, order) &&
        !(SCNetworkSetSetServiceOrder(set, moved) && SCPreferencesCommitChanges(prefs) &&
          SCPreferencesApplyChanges(prefs)))
        fprintf(stderr, "malum-wifid: the service order could not be changed\n");
    if (moved) CFRelease(moved);
    if (services) CFRelease(services);
    if (set) CFRelease(set);
    CFRelease(prefs);
    return found;
}

/* One frame of the handshake: answer first, then the keys, then the port. */
void on_frame(io_connect_t c, wpa::Handshake &h, const mwq_frame &in, bool &complete) {
    static wpa::Action a;
    if (!wpa::handle(h, in.data, in.len <= MWQ_FRAME_MAX ? in.len : 0, a)) {
        if (a.note) printf("malum-wifid: EAPOL frame dropped: %s\n", a.note);
        return;
    }
    static mwq_frame out;
    memset(&out, 0, sizeof(out));
    out.len = a.reply_len;
    memcpy(out.data, a.reply, a.reply_len);
    bool ok = call(c, MWQ_SEND_EAPOL, &out, sizeof(out));
    if (a.install_ptk || a.install_gtk) usleep(10000); /* let the answer leave before the key changes */
    mwq_key k = {};
    if (ok && a.install_ptk) {
        k.pairwise = 1;
        memcpy(k.key, a.tk, sizeof(k.key));
        ok = call(c, MWQ_SET_KEY, &k, sizeof(k));
    }
    if (ok && a.install_gtk) {
        k = {};
        k.index = a.gtk_index;
        memcpy(k.key, a.gtk, sizeof(k.key));
        memcpy(k.rsc, a.rsc, sizeof(k.rsc));
        ok = call(c, MWQ_SET_KEY, &k, sizeof(k));
    }
    if (ok && a.complete && call(c, MWQ_AUTHORIZE, nullptr, 0)) complete = true;
    if (!ok) printf("malum-wifid: the driver refused a frame or a key\n");
    wpa::wipe(&k, sizeof(k));
    wpa::wipe(&a, sizeof(a));
}

/* Joins and stays until the link goes down. True if the handshake completed. */
bool session(io_connect_t c, const conf::Config &cfg) {
    mwq_join j = {};
    j.ssid_len = static_cast<uint32_t>(cfg.ssid_len);
    memcpy(j.ssid, cfg.ssid, cfg.ssid_len);
    static mwq_state st;
    const bool joined = call(c, MWQ_JOIN, &j, sizeof(j));
    if (!call(c, MWQ_STATE, nullptr, 0, &st, sizeof(st)) || st.abi != MWQ_ABI) {
        printf("malum-wifid: the driver does not answer, or speaks another ABI\n");
        return false;
    }
    if (!joined) {
        printf("malum-wifid: join failed: step %u, reason %u, status %u\n", st.fail, st.reason, st.status);
        return false;
    }
    static wpa::Handshake h;
    uint8_t own_rsn[malum::wlan::kRsnElement];
    malum::wlan::build_rsn(own_rsn);
    wpa::start(h, cfg.pmk, st.bssid, st.own, own_rsn, sizeof(own_rsn), st.rsn,
               st.rsn_len <= MWQ_RSN_MAX ? st.rsn_len : 0);
    printf("malum-wifid: associated, waiting for the handshake\n");
    bool complete = false, up = false;
    for (unsigned tick = 0; !g_stop; ++tick) {
        static mwq_frame in;
        while (call(c, MWQ_READ_EAPOL, nullptr, 0, &in, sizeof(in)) && in.len)
            on_frame(c, h, in, complete);
        if (complete && !up) {
            up = true;
            printf("malum-wifid: connected\n");
        }
        if (tick % 10 == 0 && (!call(c, MWQ_STATE, nullptr, 0, &st, sizeof(st)) || st.state < MWQ_ASSOCIATED)) {
            printf("malum-wifid: link down: step %u, reason %u\n", st.fail, st.reason);
            break;
        }
        if (!up && tick >= kHandshakeTicks) {
            printf("malum-wifid: no handshake (wrong password?)\n");
            break;
        }
        fflush(stdout);
        usleep(kTickUs);
    }
    wpa::wipe(&h, sizeof(h));
    (void)call(c, MWQ_LEAVE, nullptr, 0);
    return up;
}

} // namespace

int main(int argc, char **argv) {
    if (geteuid() != 0) {
        fprintf(stderr, "malum-wifid: run as root\n");
        return 1;
    }
    static conf::Config cfg;
    const char *path = argc > 1 ? argv[1] : conf::kDefaultPath;
    if (const char *why = conf::load(path, 0, cfg)) {
        fprintf(stderr, "malum-wifid: %s: %s\n", path, why);
        return 1;
    }
    io_service_t service = IO_OBJECT_NULL;
    const io_connect_t c = open_driver(service);
    if (!c) {
        fprintf(stderr, "malum-wifid: no driver (boot-arg malum_q8b_wifi=1?)\n");
        return 1;
    }
    signal(SIGINT, stop);
    signal(SIGTERM, stop);
    bool ranked = false;
    for (unsigned wait = kRetrySeconds; !g_stop;) {
        if (!ranked) {
            if (CFStringRef bsd = bsd_name(service)) {
                ranked = rank_last(bsd);
                CFRelease(bsd);
            }
            if (!ranked) printf("malum-wifid: no network service for the interface yet\n");
        }
        wait = session(c, cfg) ? kRetrySeconds : (wait * 2 < kMaxRetrySeconds ? wait * 2 : kMaxRetrySeconds);
        fflush(stdout);
        for (unsigned i = 0; i < wait && !g_stop; ++i)
            sleep(1);
    }
    IOServiceClose(c);
    IOObjectRelease(service);
    wpa::wipe(&cfg, sizeof(cfg));
    return 0;
}
