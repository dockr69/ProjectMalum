/* Host scenarios for malum-kext/q8b_usb_host: power preflight and the apps_smmu bypass of the host stream. */
#include "q8b_usb_host.hpp"

#include <cstdio>
#include <cstring>

using namespace ravyn::q8b_usb_host;

#define CHECK(c)                                                                                                  \
    do {                                                                                                          \
        if (!(c)) {                                                                                               \
            std::printf("line %d: %s\n", __LINE__, #c);                                                           \
            return 1;                                                                                             \
        }                                                                                                         \
    } while (0)

int main() {
    const uint32_t on = 1u << 31;
    CHECK(power_problems(on, 0x1, 0x1, 0x1) == 0);
    CHECK(power_problems(0, 0x1, 0x1, 0x1) == 1);            /* GDSC collapsed */
    CHECK(power_problems(on, on | 1u, 0x1, 0x1) == 2);       /* master CLK_OFF */
    CHECK(power_problems(on, 0x1, on, on) == (4u | 8u));     /* both AXI branches off */

    static uint32_t gr0[0x1000 / 4];
    int32_t idx = 0;
    /* CLIENTPD: everything bypasses */
    std::memset(gr0, 0, sizeof gr0);
    gr0[0] = 1u;
    CHECK(bypass_stream(gr0, kSid, &idx) == Dma::Bypass && idx == -1);
    /* a translating group for 0x800 at index 5, another stream at 4: only 5 changes, CBNDX kept */
    std::memset(gr0, 0, sizeof gr0);
    gr0[0x20 / 4] = 16;                       /* NUMSMRG */
    gr0[0x800 / 4 + 4] = (1u << 31) | 0x820;  /* SMR4: the gadget */
    gr0[0xc00 / 4 + 4] = 0x00000003;          /* translate, bank 3 */
    gr0[0x800 / 4 + 5] = (1u << 31) | 0x800;  /* SMR5: the host */
    gr0[0xc00 / 4 + 5] = 0x00000007;          /* translate, bank 7 */
    CHECK(bypass_stream(gr0, kSid, &idx) == Dma::Switched && idx == 5);
    CHECK(gr0[0xc00 / 4 + 5] == ((1u << 16) | 7u) && gr0[0xc00 / 4 + 4] == 3u);
    CHECK(bypass_stream(gr0, kSid, &idx) == Dma::Bypass); /* now it does */
    /* a write that does not stick (an SMMU owned by a hypervisor): reported, not taken for success */
    gr0[0xc00 / 4 + 5] = 0x00000007;
    CHECK(bypass_stream(gr0, kSid, &idx, [](volatile uint32_t *, uint32_t) {}) == Dma::WriteIgnored && idx == 5);
    /* no group, USFCFG set: unmatched streams fault */
    std::memset(gr0, 0, sizeof gr0);
    gr0[0] = 1u << 10;
    gr0[0x20 / 4] = 16;
    CHECK(bypass_stream(gr0, kSid, &idx) == Dma::Unmatched);
    /* masked SMR covering 0x800-0x80f plus an exact one: two groups, left alone */
    gr0[0x800 / 4 + 0] = (1u << 31) | (0xfu << 16) | 0x800;
    gr0[0x800 / 4 + 1] = (1u << 31) | 0x800;
    CHECK(bypass_stream(gr0, kSid, &idx) == Dma::Multiple && gr0[0xc00 / 4] == 0);
    std::printf("q8b_usb_host PASS\n");
    return 0;
}
