// Run one DWC3 device-mode case per host unittest (tests/test_q8b_usb.py).
#include "dwc3_proto.hpp"
#include "usb_mac.hpp"

#include <cstdio>
#include <cstring>

using namespace malum::dwc3;

#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr)) {                                                                                       \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                          \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

static bool trb_setup() {
    const Trb t = make_trb(0x123456780ull, 64, TrbType::ControlSetup, true, true, false);
    CHECK(t.bpl == 0x23456780u);
    CHECK(t.bph == 0x1u);
    CHECK(t.size == 0x40u);
    CHECK(t.ctrl == 0x823u);
    CHECK(trb_owned_by_hw(t));
    Trb done = t;
    done.ctrl &= ~1u;
    done.size = 0xff000010u;
    CHECK(!trb_owned_by_hw(done));
    CHECK(trb_remaining(done) == 0x10u);
    const Trb n = make_trb(0x1000, 512, TrbType::Normal, false, false, true);
    CHECK(n.ctrl == 0x15u);
    return true;
}

static bool phys_eps() {
    CHECK(phys_ep(0, false) == 0);
    CHECK(phys_ep(0, true) == 1);
    CHECK(phys_ep(1, true) == 3);
    CHECK(phys_ep(2, false) == 4);
    return true;
}

static bool decode_events() {
    Event e = decode_event(0x00000101u);
    CHECK(e.device && e.type == 1);
    e = decode_event(0x00000201u);
    CHECK(e.device && e.type == 2);
    e = decode_event(0x00000042u);
    CHECK(!e.device && e.ep == 1 && e.type == 1);
    e = decode_event(0x000020c0u);
    CHECK(!e.device && e.ep == 0 && e.type == 3 && e.status == 2);
    e = decode_event(0x12340003u);
    CHECK(e.device && e.type == 0 && e.info == 0x34);
    e = decode_event(0xabcd0004u);
    CHECK(!e.device && e.ep == 2 && e.param == 0xabcd);
    return true;
}

static bool depcfg_bulk_in() {
    DepCmd c = depcfg(3, 2, 512, 1, 0, false);
    CHECK(c.par0 == 0x21004u);
    CHECK(c.par1 == 0x6000100u);
    CHECK(c.cmd == 0x401u);
    c = depcfg(0, 0, 64, 0, 0, false);
    CHECK(c.par0 == 0x200u);
    CHECK(c.par1 == 0x500u);
    c = depcfg(1, 0, 64, 0, 0, true);
    CHECK(c.par0 == 0x80000200u);
    CHECK(c.par1 == 0x2000500u);
    CHECK(depxfercfg().cmd == 0x402u && depxfercfg().par0 == 1u);
    CHECK(depstartcfg().cmd == 0x409u);
    CHECK(set_stall().cmd == 0x404u && clear_stall().cmd == 0x405u);
    return true;
}

static bool start_end_transfer() {
    DepCmd c = start_transfer(0x80001000ull);
    CHECK(c.par0 == 0u && c.par1 == 0x80001000u && c.cmd == 0x406u);
    c = start_transfer(0x123456780ull);
    CHECK(c.par0 == 1u && c.par1 == 0x23456780u);
    CHECK(end_transfer(2, true).cmd == 0x20d08u);
    CHECK(end_transfer(2, false).cmd == 0x20508u);
    return true;
}

static bool ep0_plans() {
    const uint8_t get_desc[8] = {0x80, 0x06, 0x00, 0x01, 0x00, 0x00, 0x12, 0x00};
    Ep0Plan p = ep0_plan(get_desc);
    CHECK(p.has_data && p.data_in && p.length == 18 && !p.status_in &&
          p.status_type == TrbType::ControlStatus3);
    const uint8_t set_addr[8] = {0x00, 0x05, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00};
    p = ep0_plan(set_addr);
    CHECK(!p.has_data && p.length == 0 && p.status_in && p.status_type == TrbType::ControlStatus2);
    const uint8_t class_out[8] = {0x21, 0x20, 0x00, 0x00, 0x00, 0x00, 0x07, 0x00};
    p = ep0_plan(class_out);
    CHECK(p.has_data && !p.data_in && p.length == 7 && p.status_in &&
          p.status_type == TrbType::ControlStatus3);
    return true;
}

static bool zlp() {
    CHECK(zlp_needed(512, 512));
    CHECK(zlp_needed(1024, 512));
    CHECK(!zlp_needed(600, 512));
    CHECK(!zlp_needed(0, 512));
    CHECK(!zlp_needed(64, 0));
    return true;
}

static bool mac() {
    uint8_t a[6], b[6], c[6];
    const uint8_t s1[] = {'S', '1', '2', '3'}, s2[] = {'S', '1', '2', '4'};
    malum::usb_mac::derive(s1, sizeof(s1), a);
    malum::usb_mac::derive(s1, sizeof(s1), b);
    malum::usb_mac::derive(s2, sizeof(s2), c);
    CHECK(std::memcmp(a, b, 6) == 0);
    CHECK(std::memcmp(a, c, 6) != 0);
    CHECK((a[0] & 0x03u) == 0x02u);
    malum::usb_mac::derive(nullptr, 0, a);
    const uint8_t fallback[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    CHECK(std::memcmp(a, fallback, 6) == 0);
    uint8_t host[6];
    malum::usb_mac::host_of(a, host);
    CHECK(std::memcmp(a, host, 5) == 0 && host[5] == (a[5] ^ 1u));
    return true;
}

struct Case {
    const char *name;
    bool (*fn)();
};

static const Case kCases[] = {
    {"trb_setup", trb_setup},
    {"phys_ep", phys_eps},
    {"decode_events", decode_events},
    {"depcfg_bulk_in", depcfg_bulk_in},
    {"start_and_end_transfer", start_end_transfer},
    {"ep0_plan", ep0_plans},
    {"zlp_needed", zlp}, {"mac", mac},
};

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    for (const Case &c : kCases)
        if (std::strcmp(c.name, argv[1]) == 0) return c.fn() ? 0 : 1;
    std::fprintf(stderr, "unknown case %s\n", argv[1]);
    return 2;
}
