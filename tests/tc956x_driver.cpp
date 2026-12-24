// The TC956x Ethernet driver (malum-kext/tc956x_*) against a register model, one scenario per host unittest
// (tests/test_q8b_eth.py). BAR0 and BAR4 are sparse maps; every write and every delay goes into one ordered
// log, so scenarios can check the order Linux uses and the delay totals between two writes.
#include "qep8121_phy.hpp"
#include "tc956x_diag.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace malum::tc956x;

#define CHECK(expr)                                                                                          \
    do {                                                                                                     \
        if (!(expr)) {                                                                                       \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr);                                          \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

struct Event {
    int bar; // 0, 4, or -1 for a delay
    uint32_t off, val;
};

std::map<uint32_t, uint32_t> g_bar0, g_bar4;
std::vector<Event> g_log;
alignas(4096) uint8_t g_dma[kMacDmaBytes];
constexpr uint64_t kDmaPa = 0x8'0000'0000ull;

// MAC-relative offsets the model reacts to
constexpr uint32_t DMA_MODE = 0x3000, MDIO_ADDR = 0x200, MDIO_DATA = 0x204, MDIO_C22P = 0x220;
constexpr uint32_t XPCS = 0x3a00, XPCS_VIEWPORT = 0x3fc;
constexpr uint32_t kInitDone = 1u << 21, kMdioBusy = 1u << 22, kBmcrReset = 1u << 15;
bool g_swr_sticks, g_pma_stuck, g_mdio_stuck, g_bmsr_latched_low;
std::map<uint64_t, uint16_t> g_phy;   // (c45 ? 1 << 40 : 0) | dev << 32 | phy << 16 | reg
std::vector<std::string> g_mdio_ops;  // "c22 r 28 2", "c45 w 28 7 16 0x1234"
std::map<uint32_t, uint32_t> g_xpcs;  // (mmd << 16 | reg) -> value
uint32_t g_xpcs_page[2], g_xpcs_resets;

int mac_port(uint32_t off) {
    for (int p = 0; p < 2; ++p)
        if (off >= kMacBase[p] && off < kMacBase[p] + 0x8000) return p;
    return -1;
}

void model_bar4(uint32_t off, uint32_t v) {
    for (int p = 0; p < 2; ++p)
        if (off == kRstCtrl[p]) { // PMA (bit 30) out of reset: the PHY interface reports INIT_DONE
            if (v & (1u << 30)) g_bar4[kEmacCtl[p]] &= ~kInitDone;
            else if (!g_pma_stuck) g_bar4[kEmacCtl[p]] |= kInitDone;
        }
    const int p = mac_port(off);
    if (p < 0) return;
    const uint32_t r = off - kMacBase[p];
    if (r == DMA_MODE && (v & 1u) && !g_swr_sticks) g_bar4[off] = v & ~1u;
    if (r == XPCS + XPCS_VIEWPORT) g_xpcs_page[p] = v;
    if (r >= XPCS && r < XPCS + XPCS_VIEWPORT) {
        const uint32_t csr = g_xpcs_page[p] << 8 | (r - XPCS) >> 2;
        if (csr == 0x1f0000 && (v & kBmcrReset)) ++g_xpcs_resets;
        // Board, 2026-12-23: MMD 31 keeps nothing until the PCS type is 1, and its soft reset loses the type.
        if (csr >> 16 == 31 && (g_xpcs[0x030007] & 0xfu) != 1u) return;
        if (csr == 0x1f0000 && (v & kBmcrReset)) {
            g_xpcs[0x030007] = 0x8c01u & ~0xfu;
            std::erase_if(g_xpcs, [](const auto &e) { return e.first >> 16 == 31; });
        }
        g_xpcs[csr] = v & 0xffffu & ~((csr & 0xffffu) == 0 ? kBmcrReset : 0u); // BMCR reset self-clears
    }
    if (r == MDIO_DATA && (v & kMdioBusy) && !g_mdio_stuck) {
        const uint32_t a = g_bar4[kMacBase[p] + MDIO_ADDR], phy = a >> 16 & 0x1f, dev = a >> 21 & 0x1f;
        const bool c22 = g_bar4[kMacBase[p] + MDIO_C22P] & (1u << phy);
        const uint64_t key = (c22 ? 0 : 1ull << 40) | uint64_t(c22 ? 0 : dev) << 32 | phy << 16 | (a & 0xffff);
        const bool read = (v >> 16 & 3u) == 3u;
        char buf[64];
        if (read) {
            std::snprintf(buf, sizeof buf, "%s r %u %u%s%u", c22 ? "c22" : "c45", phy, c22 ? 0 : dev, " ", a & 0xffff);
            g_bar4[off] = g_phy[key];
            if (c22 && (a & 0xffff) == 1 && g_bmsr_latched_low) // BMSR link status latches low until read
                g_bar4[off] &= ~4u, g_bmsr_latched_low = false;
        } else {
            std::snprintf(buf, sizeof buf, "%s w %u %u %u 0x%x", c22 ? "c22" : "c45", phy, c22 ? 0 : dev, a & 0xffff,
                          v & 0xffff);
            g_phy[key] = static_cast<uint16_t>(v);
            g_bar4[off] = v & ~kMdioBusy;
        }
        g_mdio_ops.push_back(buf);
    }
}

uint32_t bar0_rd(uint32_t off) noexcept {
    return g_bar0[off];
}
void bar0_wr(uint32_t off, uint32_t v) noexcept {
    g_log.push_back({0, off, v});
    g_bar0[off] = v;
}
uint32_t bar4_rd(uint32_t off) noexcept {
    const int p = mac_port(off);
    // Board, 2026-12-23: one read of an XPCS in reset and the function reads all ones from then on.
    if (p >= 0 && off - kMacBase[p] >= XPCS && off - kMacBase[p] <= XPCS + XPCS_VIEWPORT &&
        (g_bar4[kRstCtrl[p]] & 1u << 31)) {
        std::printf("XPCS %d read while in reset\n", p);
        std::exit(1);
    }
    if (p >= 0 && off - kMacBase[p] >= XPCS && off - kMacBase[p] < XPCS + XPCS_VIEWPORT)
        return g_xpcs[g_xpcs_page[p] << 8 | (off - kMacBase[p] - XPCS) >> 2];
    return g_bar4[off];
}
void bar4_wr(uint32_t off, uint32_t v) noexcept {
    g_log.push_back({4, off, v});
    g_bar4[off] = v;
    model_bar4(off, v);
}
void sync(void *, uint32_t) noexcept {}
void delay_us(uint32_t us) noexcept {
    g_log.push_back({-1, 0, us});
}
void trace(const char *, uint32_t, const uint32_t[8]) noexcept {}

Env env() {
    return Env{{bar0_rd, bar0_wr}, {bar4_rd, bar4_wr}, {g_dma, kDmaPa, sizeof g_dma}, sync, delay_us, trace};
}

void reset_model() {
    g_bar0.clear();
    g_bar4.clear();
    g_log.clear();
    g_swr_sticks = g_pma_stuck = g_mdio_stuck = g_bmsr_latched_low = false;
    g_phy.clear();
    g_mdio_ops.clear();
    g_xpcs.clear();
    g_xpcs_page[0] = g_xpcs_page[1] = g_xpcs_resets = 0;
    std::memset(g_dma, 0, sizeof g_dma);
    g_bar4[kNcid] = 0x00000051u; // a plausible revision byte; the model has no other identity
}

// index of the first write to (bar, off) at or after `from`, or -1
int find_write(int bar, uint32_t off, size_t from = 0) {
    for (size_t i = from; i < g_log.size(); ++i)
        if (g_log[i].bar == bar && g_log[i].off == off) return static_cast<int>(i);
    return -1;
}

int last_write(int bar, uint32_t off) {
    for (size_t i = g_log.size(); i-- > 0;)
        if (g_log[i].bar == bar && g_log[i].off == off) return static_cast<int>(i);
    return -1;
}

uint64_t delay_between(int from, int to) {
    uint64_t us = 0;
    for (int i = from + 1; i < to; ++i)
        if (g_log[i].bar == -1) us += g_log[i].val;
    return us;
}

uint64_t delay_after(int from) {
    return delay_between(from, static_cast<int>(g_log.size()));
}

bool common_bits() {
    reset_model();
    // all ones before: every bit the driver must clear is set, and MAC bits it does not own (MAC0 TX clock 7,
    // MAC0 reset 7) must survive
    g_bar4[kClkCtrl[0]] = 0xffffffffu;
    g_bar4[kRstCtrl[0]] = 0xffffffffu;
    CHECK(common_init(env()));
    const uint32_t clk = g_bar4[kClkCtrl[0]], rst = g_bar4[kRstCtrl[0]];
    for (uint32_t b : {kBitMcu, kBitIntc, kBitSram, kBitUart0, kBitPll, kBitSgmii, kBitRefclko})
        CHECK((clk & (1u << b)) == 0);
    CHECK(clk & (1u << kBitMsigen));
    CHECK(clk & (1u << 7));
    for (uint32_t b : {kBitMcu, kBitMcu1, kBitIntc, kBitUart0}) CHECK(rst & (1u << b));
    CHECK(rst & (1u << 7));
    CHECK((rst & (1u << kBitMsigen)) == 0);
    CHECK(common_ready());
    CHECK(common_revision() == 0x51u);
    return true;
}

bool common_order() {
    reset_model();
    CHECK(common_init(env()));
    const int tamap = find_write(0, kTamap + kTamapSrcLo);
    CHECK(tamap >= 0);
    // MSIGEN held in reset with its clock off before the TAMAP, released after it, clock first
    int msigen_off = -1;
    for (int i = 0; i < tamap; ++i)
        if (g_log[i].bar == 4 && g_log[i].off == kRstCtrl[0] && (g_log[i].val & (1u << kBitMsigen))) msigen_off = i;
    CHECK(msigen_off >= 0);
    int clk_on = -1, rst_off = -1;
    for (size_t i = tamap; i < g_log.size(); ++i) {
        if (clk_on < 0 && g_log[i].bar == 4 && g_log[i].off == kClkCtrl[0] && (g_log[i].val & (1u << kBitMsigen)))
            clk_on = static_cast<int>(i);
        if (rst_off < 0 && g_log[i].bar == 4 && g_log[i].off == kRstCtrl[0] &&
            !(g_log[i].val & (1u << kBitMsigen)))
            rst_off = static_cast<int>(i);
    }
    CHECK(clk_on > tamap && rst_off > clk_on);
    // PHY resets (GPIO 0 and 1, active low): driven low before switched to output, held >= 11 ms, then
    // released and left >= 70 ms before the PHY may be touched
    const int low = find_write(4, kGpioOut0);
    const int out = find_write(4, kGpioEn0);
    CHECK(low >= 0 && out > low);
    CHECK((g_log[low].val & 3u) == 0 && (g_log[out].val & 3u) == 0);
    const int high = last_write(4, kGpioOut0);
    CHECK(high > out && (g_log[high].val & 3u) == 3u);
    CHECK(delay_between(out, high) >= 11000);
    CHECK(delay_after(high) >= 70000);
    return true;
}

bool tamap_contents() {
    reset_model();
    CHECK(common_init(env()));
    CHECK(g_bar0[kTamap + kTamapSrcLo] == 0x47u); // ATR_IMPL | ATR_SIZE 35 (2^36 bytes)
    CHECK(g_bar0[kTamap + kTamapSrcHi] == 0x10u); // AXI 0x10_0000_0000
    CHECK(g_bar0[kTamap + kTamapTrslLo] == 0u && g_bar0[kTamap + kTamapTrslHi] == 0u);
    CHECK(g_bar0[kTamap + kTamapTrslParam] == 0u);
    for (uint32_t e = 1; e < 4; ++e)
        for (uint32_t r : {kTamapSrcLo, kTamapSrcHi, kTamapTrslLo, kTamapTrslHi, kTamapTrslParam})
            CHECK(find_write(0, kTamap + e * kTamapStride + r) >= 0 && g_bar0[kTamap + e * kTamapStride + r] == 0u);
    // entry 0 is enabled last: SRC_LO carries ATR_IMPL
    CHECK(find_write(0, kTamap + kTamapSrcLo) > find_write(0, kTamap + kTamapTrslParam));
    return true;
}

bool firmware_tamap_reported() {
    reset_model();
    g_bar0[kTamap + kTamapSrcLo] = 0x1234'0047u;
    g_bar0[kTamap + kTamapSrcHi] = 0x20u;
    g_bar0[kTamap + kTamapTrslLo] = 0x8000'0000u;
    CHECK(common_init(env()));
    const Tamap prior = common_prior_tamap();
    CHECK(prior.src_lo == 0x1234'0047u && prior.src_hi == 0x20u && prior.trsl_lo == 0x8000'0000u);
    CHECK(g_bar0[kTamap + kTamapSrcLo] == 0x47u);
    return true;
}

bool msigen_masked() {
    reset_model();
    g_bar4[kMsigen[0] + kMsiOutEn] = 0xffffffffu;
    g_bar4[kMsigen[1] + kMsiOutEn] = 0xffffffffu;
    CHECK(common_init(env()));
    CHECK(g_bar4[kMsigen[0] + kMsiOutEn] == 0u && g_bar4[kMsigen[1] + kMsiOutEn] == 0u);
    // masked after MSIGEN has its clock and leaves reset, or the write is lost
    int rst_off = -1;
    for (size_t i = 0; i < g_log.size(); ++i)
        if (g_log[i].bar == 4 && g_log[i].off == kRstCtrl[0] && !(g_log[i].val & (1u << kBitMsigen)) &&
            find_write(0, kTamap + kTamapSrcLo) < static_cast<int>(i))
            rst_off = static_cast<int>(i), i = g_log.size();
    CHECK(rst_off >= 0 && find_write(4, kMsigen[0] + kMsiOutEn) > rst_off);
    return true;
}

bool dead_function_is_refused() {
    reset_model();
    g_bar4[kNcid] = 0xffffffffu; // the read of a function that has gone (or a powered-off port) returns all ones
    CHECK(!common_init(env()));
    CHECK(!common_ready());
    CHECK(find_write(0, kTamap + kTamapSrcLo) < 0);
    CHECK(find_write(4, kGpioEn0) < 0);
    return true;
}


// ---- one eMAC ----
const uint8_t kMacAddr[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
constexpr uint32_t TX_CONFIG = 0x0, RX_CONFIG = 0x4, PACKET_FILTER = 0x8, ADDR0_HI = 0x300, ADDR0_LO = 0x304;
constexpr uint32_t TXDESC_HADDR = 0x3110, TXDESC_LADDR = 0x3114, RXDESC_HADDR = 0x3118, RXDESC_LADDR = 0x311c,
                   TXDESC_TAIL = 0x3124, RXDESC_TAIL = 0x312c, TX_RING_LEN = 0x3130, RX_RING_LEN = 0x3134;
constexpr uint32_t PMA = 0x4000;
constexpr uint32_t kOwn = 1u << 31, kFd = 1u << 29, kLd = 1u << 28, kEs = 1u << 15;

uint32_t mreg(uint32_t port, uint32_t r) {
    return g_bar4[kMacBase[port] + r];
}
uint8_t *va_of(uint64_t bus) {
    const uint64_t off = bus - kAxiPcieOffset - kDmaPa;
    return off < sizeof g_dma ? g_dma + off : nullptr;
}
uint32_t le32(const uint8_t *p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
void put32(uint8_t *p, uint32_t v) {
    std::memcpy(p, &v, 4);
}
uint64_t ring_bus(uint32_t port, bool rx) {
    return uint64_t(mreg(port, rx ? RXDESC_HADDR : TXDESC_HADDR)) << 32 | mreg(port, rx ? RXDESC_LADDR : TXDESC_LADDR);
}
uint8_t *ring_desc(uint32_t port, bool rx, uint32_t i) {
    return va_of(ring_bus(port, rx) + 16ull * i);
}
uint64_t desc_buf(const uint8_t *d) {
    return uint64_t(le32(d + 4)) << 32 | le32(d);
}

// the DMA engine: finish every owned TX descriptor; receive into the next RX descriptor
uint32_t g_rx_idx;
uint32_t dma_complete_tx(uint32_t port) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < kRingDescs; ++i) {
        uint8_t *d = ring_desc(port, false, i);
        if (le32(d + 12) & kOwn) put32(d + 12, le32(d + 12) & ~kOwn), ++n;
    }
    return n;
}
bool dma_receive(uint32_t port, const uint8_t *f, uint32_t len, uint32_t flags = kFd | kLd) {
    uint8_t *d = ring_desc(port, true, g_rx_idx);
    if (!(le32(d + 12) & kOwn)) return false;
    uint8_t *buf = va_of(desc_buf(d));
    if (!buf) return false;
    std::memcpy(buf, f, len);
    put32(d + 12, flags | len);
    g_rx_idx = (g_rx_idx + 1) % kRingDescs;
    return true;
}

bool up(Mac &m, uint32_t port) {
    reset_model();
    g_rx_idx = 0;
    return common_init(env()) && m.init(env(), port, kMacAddr);
}

bool port_bring_up() {
    Mac m;
    reset_model();
    CHECK(common_init(env()));
    const uint32_t clk0 = g_bar4[kClkCtrl[0]], rst0 = g_bar4[kRstCtrl[0]];
    CHECK(m.init(env(), 1, kMacAddr));
    CHECK(g_bar4[kClkCtrl[0]] == clk0 && g_bar4[kRstCtrl[0]] == rst0); // port 1 leaves port 0's bank alone
    const uint32_t clk = g_bar4[kClkCtrl[1]], rst = g_bar4[kRstCtrl[1]];
    for (uint32_t b : {7u, 14u, 15u, 31u}) CHECK(clk & (1u << b)); // TX, RX, RMII (eMAC1 only), ALL
    for (uint32_t b : {7u, 30u, 31u}) CHECK(!(rst & (1u << b)));   // MAC, PMA, XPCS out of reset
    const uint32_t ctl = g_bar4[kEmacCtl[1]];
    CHECK((ctl & 0xfu) == 4u && (ctl >> 4 & 3u) == 1u && !(ctl & (1u << 6)) && (ctl & (1u << 8)));
    CHECK(mreg(1, ADDR0_HI) == (0x80000000u | 0x5544u) && mreg(1, ADDR0_LO) == 0x33221102u);
    CHECK((mreg(1, TX_CONFIG) & 1u) && (mreg(1, RX_CONFIG) & 1u));
    CHECK((mreg(1, TX_CONFIG) >> 29) == 2u); // 2500 over GMII
    CHECK(m.speed() == 2500);
    CHECK((g_xpcs[0x030007] & 0xfu) == 1u && (g_xpcs[0x1f8000] & 4u)); // the MII block is on and set to 2.5G
    // XPCS released only after the PMA reports INIT_DONE
    const int xpcs_out = last_write(4, kRstCtrl[1]);
    CHECK(xpcs_out > find_write(4, kMacBase[1] + PMA + 0x1888));
    Mac m0;
    reset_model();
    CHECK(common_init(env()) && m0.init(env(), 0, kMacAddr));
    CHECK(!(g_bar4[kClkCtrl[0]] & (1u << 15))); // no RMII clock on eMAC0
    return true;
}

bool port_needs_common() {
    Mac m;
    reset_model();
    CHECK(!m.init(env(), 1, kMacAddr)); // function 0 has not run
    for (const Event &ev : g_log) CHECK(!(ev.bar == 4 && mac_port(ev.off) >= 0));
    CHECK(common_init(env()));
    CHECK(!m.init(env(), 2, kMacAddr));
    return true;
}

bool descriptor_addresses_offset() {
    Mac m;
    CHECK(up(m, 0));
    CHECK(ring_bus(0, false) >= kAxiPcieOffset + kDmaPa && va_of(ring_bus(0, false)));
    CHECK(ring_bus(0, true) >= kAxiPcieOffset + kDmaPa && va_of(ring_bus(0, true)));
    for (uint32_t i = 0; i < kRingDescs; ++i) {
        const uint8_t *d = ring_desc(0, true, i);
        CHECK(le32(d + 12) & kOwn);
        CHECK(va_of(desc_buf(d)) != nullptr);
    }
    uint8_t f[60] = {1, 2, 3};
    CHECK(m.tx(f, sizeof f) == 0);
    const uint8_t *d = ring_desc(0, false, 0);
    CHECK(va_of(desc_buf(d)) && std::memcmp(va_of(desc_buf(d)), f, sizeof f) == 0);
    CHECK((le32(d + 8) & 0x3fffu) == sizeof f);
    CHECK(le32(d + 12) == (kOwn | kFd | kLd | sizeof f));
    CHECK(mreg(0, TXDESC_TAIL) == static_cast<uint32_t>(ring_bus(0, false) + 16));
    return true;
}

bool ring_len_and_erratum() {
    Mac m;
    CHECK(up(m, 0));
    CHECK(mreg(0, TX_RING_LEN) == kRingDescs - 1);
    CHECK(mreg(0, RX_RING_LEN) == ((kRingDescs - 1) | 3u << 24)); // XGMAC 3.01a: at most 3 outstanding writes
    CHECK(mreg(0, RXDESC_TAIL) == static_cast<uint32_t>(ring_bus(0, true) + 16 * kRingDescs));
    return true;
}

bool tx_full_returns_minus_one_then_recovers() {
    Mac m;
    CHECK(up(m, 0));
    uint8_t f[64] = {};
    CHECK(m.tx_room() == kRingDescs - 1);
    for (uint32_t i = 0; i < kRingDescs - 1; ++i) {
        f[0] = static_cast<uint8_t>(i);
        CHECK(m.tx(f, sizeof f) == 0);
    }
    CHECK(m.tx_room() == 0 && m.tx(f, sizeof f) == -1);
    CHECK(m.reclaim_tx() == 0); // nothing finished yet
    CHECK(dma_complete_tx(0) == kRingDescs - 1);
    CHECK(m.reclaim_tx() == kRingDescs - 1);
    CHECK(m.tx_room() == kRingDescs - 1);
    for (uint32_t i = 0; i < 3; ++i) CHECK(m.tx(f, sizeof f) == 0); // wraps past the end of the ring
    CHECK(m.tx_room() == kRingDescs - 4);
    CHECK(mreg(0, TXDESC_TAIL) == static_cast<uint32_t>(ring_bus(0, false) + 16 * 2));
    CHECK(m.tx(f, 0) == -1 && m.tx(f, kMaxFrame + 1) == -1);
    return true;
}

struct Got {
    uint32_t n, len[8];
    uint8_t first[8];
};
void deliver(void *arg, const uint8_t *f, uint32_t len) {
    Got *g = static_cast<Got *>(arg);
    if (g->n < 8) g->len[g->n] = len, g->first[g->n] = f[0];
    ++g->n;
}

bool rx_poll_budget() {
    Mac m;
    CHECK(up(m, 0));
    uint8_t f[100] = {};
    for (uint8_t i = 0; i < 5; ++i) {
        f[0] = i;
        CHECK(dma_receive(0, f, 60u + i));
    }
    f[0] = 9;
    CHECK(dma_receive(0, f, 64, kFd | kLd | kEs)); // error summary: dropped
    f[0] = 5;
    CHECK(dma_receive(0, f, 70));
    Got g{};
    CHECK(m.rx_poll(deliver, &g, 3) == 3);
    CHECK(g.n == 3 && g.len[0] == 60 && g.first[2] == 2);
    Got h{};
    CHECK(m.rx_poll(deliver, &h, 10) == 3);
    CHECK(h.n == 3 && h.first[0] == 3 && h.first[1] == 4 && h.first[2] == 5 && h.len[2] == 70);
    CHECK(m.rx_dropped() == 1);
    for (uint32_t i = 0; i < 7; ++i) CHECK(le32(ring_desc(0, true, i) + 12) & kOwn); // re-armed
    CHECK(mreg(0, RXDESC_TAIL) == static_cast<uint32_t>(ring_bus(0, true) + 16 * 7));
    Got none{};
    CHECK(m.rx_poll(deliver, &none, 10) == 0);
    return true;
}

// 1 ms between polls, 2 ms when one comes late: at 2.5 Gb/s that is 407 full frames, which the ring must hold
bool rx_ring_holds_a_late_poll() {
    Mac m;
    CHECK(up(m, 0));
    const std::vector<uint8_t> f(1514, 7);
    for (uint32_t i = 0; i < 407; ++i) CHECK(dma_receive(0, f.data(), 1514));
    Got g{};
    CHECK(m.rx_poll(deliver, &g, 1000) == 407 && g.n == 407 && m.rx_dropped() == 0);
    return true;
}

bool frame_across_descriptors_is_dropped() {
    Mac m;
    CHECK(up(m, 0));
    uint8_t f[64] = {7};
    CHECK(dma_receive(0, f, 64, kFd));      // first part, no LD
    CHECK(dma_receive(0, f, 64, kLd));      // last part
    CHECK(dma_receive(0, f, 64));           // a whole frame after it
    Got g{};
    CHECK(m.rx_poll(deliver, &g, 10) == 1 && m.rx_dropped() == 1);
    return true;
}

int count_writes(int bar, uint32_t off) {
    int n = 0;
    for (const Event &ev : g_log) n += ev.bar == bar && ev.off == off;
    return n;
}

bool speed_change_reinits_pma() {
    Mac m;
    CHECK(up(m, 0));
    const uint32_t mb = kMacBase[0];
    CHECK(count_writes(4, mb + PMA + 0x1888) == 1);
    CHECK(g_xpcs_resets == 1); // XPCS soft reset before its first configuration, and on each mode change
    CHECK(m.set_speed(1000));
    CHECK(g_xpcs_resets == 2);
    CHECK(count_writes(4, mb + PMA + 0x1888) == 2);
    for (uint32_t i = 0; i < 5; ++i) {
        CHECK(g_bar4[mb + PMA + 0x1888 + 8 * i] == 0x0001EF04u);
        CHECK(find_write(4, mb + PMA + 0x1080 + 0x14 * i) >= 0 && find_write(4, mb + PMA + 0x1090 + 0x14 * i) >= 0);
    }
    CHECK((g_bar4[kEmacCtl[0]] & 0xfu) == 5u && (mreg(0, TX_CONFIG) >> 29) == 3u && m.speed() == 1000);
    CHECK((g_xpcs[0x1f8001] >> 1 & 3u) == 2u && !(g_xpcs[0x1f8001] & 8u)); // C37 SGMII, MAC side
    CHECK(!(g_xpcs[0x1f8000] & 4u) && !(g_xpcs[0x1f8000] & (1u << 9)));   // no 2G5_EN, no MAC_AUTO_SW
    CHECK(g_xpcs[0x1f0000] == ((1u << 6) | (1u << 8) | (1u << 12)));      // BMCR: 1000 full, AN kept
    CHECK(m.set_speed(100));
    CHECK(g_xpcs[0x1f0000] == ((1u << 13) | (1u << 8) | (1u << 12)) && (g_bar4[kEmacCtl[0]] & 0xfu) == 6u);
    CHECK(g_xpcs_resets == 2); // SGMII to SGMII: no reset
    CHECK(m.set_speed(2500));
    CHECK(g_xpcs_resets == 3);
    CHECK(count_writes(4, mb + PMA + 0x1888) == 4);
    CHECK((g_bar4[kEmacCtl[0]] & 0xfu) == 4u && (mreg(0, TX_CONFIG) >> 29) == 2u);
    CHECK((g_xpcs[0x1f8000] & 4u) && !(g_xpcs[0x1f8000] & (1u << 9)));
    CHECK((g_xpcs[0x1f0000] & ((1u << 12) | (1u << 13) | (1u << 6))) == (1u << 6)); // 1000 bit, AN off
    CHECK(!m.set_speed(5000) && m.speed() == 2500);
    return true;
}

bool pma_timeout_fails_init() {
    Mac m;
    reset_model();
    g_pma_stuck = true;
    CHECK(common_init(env()));
    CHECK(!m.init(env(), 0, kMacAddr));
    CHECK(!(mreg(0, TX_CONFIG) & 1u));
    return true;
}

bool dma_reset_timeout_fails_init() {
    Mac m;
    reset_model();
    g_swr_sticks = true;
    CHECK(common_init(env()));
    CHECK(!m.init(env(), 0, kMacAddr));
    return true;
}

bool dma_area_checked() {
    Mac m;
    reset_model();
    CHECK(common_init(env()));
    Env e = env();
    e.dma.bytes = kMacDmaBytes - 1;
    CHECK(!m.init(e, 0, kMacAddr));
    e = env();
    e.dma.pa = (1ull << 36) - 4096; // the TAMAP window ends at 2^36 above the offset
    CHECK(!m.init(e, 0, kMacAddr));
    return true;
}

bool mdio_c22_c45() {
    Mac m;
    CHECK(up(m, 0));
    g_phy[uint64_t(0x1c) << 16 | 2] = 0x004d;
    g_phy[uint64_t(0x1c) << 16 | 3] = 0xd101;
    CHECK(m.mdio_read(0x1c, -1, 2) == 0x004d && m.mdio_read(0x1c, -1, 3) == 0xd101);
    CHECK(g_mdio_ops.back() == "c22 r 28 0 3");
    CHECK(m.mdio_write(0x1c, 7, 0x10, 0x1234));
    CHECK(g_mdio_ops.back() == "c45 w 28 7 16 0x1234");
    CHECK(!(mreg(0, MDIO_C22P) & (1u << 28)));
    CHECK(m.mdio_read(0x1c, 7, 0x10) == 0x1234);
    g_mdio_stuck = true;
    g_bar4[kMacBase[0] + MDIO_DATA] |= kMdioBusy;
    CHECK(m.mdio_read(0x1c, -1, 2) == -1 && !m.mdio_write(0x1c, -1, 0, 0));
    return true;
}

bool filter_modes() {
    Mac m;
    CHECK(up(m, 0));
    m.set_filter(true, false, 0);
    CHECK(mreg(0, PACKET_FILTER) & 1u);
    m.set_filter(false, false, 3);
    CHECK(!(mreg(0, PACKET_FILTER) & 1u) && (mreg(0, PACKET_FILTER) & (1u << 4)));
    m.set_filter(false, true, 0);
    CHECK(mreg(0, PACKET_FILTER) & (1u << 4));
    m.set_filter(false, false, 0);
    CHECK(!(mreg(0, PACKET_FILTER) & ((1u << 4) | 1u)));
    return true;
}

// ---- QEP8121 behind eMAC0's MDIO ----
uint16_t &c22(uint32_t reg) {
    return g_phy[uint64_t(kPhyAddr) << 16 | reg];
}
uint16_t &c45(uint32_t phy, uint32_t dev, uint32_t reg) {
    return g_phy[1ull << 40 | uint64_t(dev) << 32 | uint64_t(phy) << 16 | reg];
}

bool phy_id_accepted() {
    Mac m;
    CHECK(up(m, 0));
    c22(2) = 0x004d;
    c22(3) = 0xd101;
    uint32_t id = 0;
    CHECK(phy_probe(m, kPhyAddr, &id) && id == 0x004dd101u);
    return true;
}

bool phy_id_other_refused() {
    Mac m;
    CHECK(up(m, 0));
    c22(2) = 0x001c;
    c22(3) = 0xc890; // a Realtek PHY: reported, not driven
    uint32_t id = 0;
    CHECK(!phy_probe(m, kPhyAddr, &id) && id == 0x001cc890u);
    g_mdio_stuck = true;
    g_bar4[kMacBase[0] + MDIO_DATA] |= kMdioBusy;
    CHECK(!phy_probe(m, kPhyAddr, &id) && id == 0xffffffffu);
    return true;
}

bool aneg_2500_advertised() {
    Mac m;
    CHECK(up(m, 0));
    c22(4) = 0x0de1; // pause bits and all abilities set: abilities replaced, the rest kept
    c22(9) = 0x0100;
    c45(kPhyAddr, 7, 32) = 0x0001;
    CHECK(phy_start_aneg(m, kPhyAddr));
    CHECK(c22(4) == (0x0c00 | 0x0001 | 0x0040 | 0x0100)); // pause kept, selector, 10/100 full only
    CHECK(c22(9) == 0x0200);                              // 1000 full, not half
    CHECK(c45(kPhyAddr, 7, 32) == (0x0001 | 0x0080));     // 2.5G advertised
    CHECK(c22(0) & 0x1000 && c22(0) & 0x0200);            // autonegotiation on and restarted
    // the restart is the last write
    CHECK(g_mdio_ops.back() == "c22 w 28 0 0 0x1200");
    return true;
}

bool link_sequence() {
    Mac m;
    CHECK(up(m, 0));
    c22(4) = 0x0141;
    c22(9) = 0x0200;
    c45(kPhyAddr, 7, 32) = 0x0080;
    c22(1) = 0x0000;
    Link l = phy_link(m, kPhyAddr);
    CHECK(!l.up);
    c22(1) = 0x0004; // link, autonegotiation not complete yet
    CHECK(!phy_link(m, kPhyAddr).up);
    c22(1) = 0x0024;
    c45(kPhyAddr, 7, 33) = 0x0020;
    c22(10) = 0x0800;
    c22(5) = 0x0141;
    l = phy_link(m, kPhyAddr);
    CHECK(l.up && l.mbps == 2500 && l.full_duplex);
    g_bmsr_latched_low = true; // a link drop since the last read: the current state is still up
    CHECK(phy_link(m, kPhyAddr).up);
    c45(kPhyAddr, 7, 32) = 0; // 2.5G not advertised by us: the partner's 2.5G does not count
    CHECK(phy_link(m, kPhyAddr).mbps == 1000);
    c45(kPhyAddr, 7, 32) = 0x0080;
    c45(kPhyAddr, 7, 33) = 0; // partner without 2.5G
    l = phy_link(m, kPhyAddr);
    CHECK(l.up && l.mbps == 1000 && l.full_duplex);
    c22(10) = 0;
    c22(5) = 0x0081; // partner 100 half only; we advertise 100 full only: no common mode
    CHECK(!phy_link(m, kPhyAddr).up);
    c22(5) = 0x0101;
    l = phy_link(m, kPhyAddr);
    CHECK(l.up && l.mbps == 100 && l.full_duplex);
    c22(1) = 0x0020;
    CHECK(!phy_link(m, kPhyAddr).up);
    return true;
}

bool serdes_fifo_follows_link() {
    Mac m;
    CHECK(up(m, 0));
    c45(kPhyAddr + 1, 1, 0x9072) = 0x0003;
    CHECK(phy_link_changed(m, kPhyAddr, true));
    CHECK(c45(kPhyAddr + 1, 1, 0x9072) == (0x0003 | 0x0800));
    CHECK(phy_link_changed(m, kPhyAddr, false));
    CHECK(c45(kPhyAddr + 1, 1, 0x9072) == 0x0003);
    return true;
}

/* The AXI master as Linux sets it up for this chip: every burst length (bits 7:1), undefined-length bursts, low
 * power requests accepted (15), 31 outstanding requests each way, addresses above 4 GiB (11). */
bool axi_master_as_linux() {
    Mac m;
    CHECK(up(m, 1));
    const uint32_t v = mreg(1, 0x3004);
    CHECK((v & 0xffu) == 0xffu && (v & (1u << 11)) && (v & (1u << 15)));
    CHECK((v >> 16 & 0x3fu) == 31 && (v >> 24 & 0x3fu) == 31);
    return true;
}

// ---- the diagnostic snapshot (tc956x_diag) ----
constexpr uint32_t DMA_STATUS = 0x3160, CUR_TX_DESC = 0x3144, MTL_TXQ0_DEBUG = 0x1108, MMC_TX_GB = 0x81c,
                   MMC_RX_GB = 0x900, MMC_RX_CRC = 0x928;
void set_mreg(uint32_t port, uint32_t r, uint32_t v) {
    g_bar4[kMacBase[port] + r] = v;
}
Verdict verdict_of(Mac &m) {
    Diag d{};
    m.snapshot(kPhyAddr, d);
    return diag_verdict(d);
}

/* Nothing the snapshot writes may change the port: only MDIO commands (reads) and the XPCS viewport. */
bool diag_has_no_side_effects() {
    Mac m;
    CHECK(up(m, 1));
    uint8_t f[64] = {1};
    CHECK(m.tx(f, sizeof f) == 0);
    const std::vector<uint8_t> dma(g_dma, g_dma + sizeof g_dma);
    const size_t from = g_log.size(), ops = g_mdio_ops.size();
    Diag d{};
    m.snapshot(kPhyAddr, d);
    for (size_t i = from; i < g_log.size(); ++i) {
        if (g_log[i].bar < 0) continue;
        const uint32_t r = g_log[i].off - kMacBase[1];
        CHECK(g_log[i].bar == 4 && (r == MDIO_ADDR || r == MDIO_DATA || r == MDIO_C22P || r == XPCS + XPCS_VIEWPORT));
    }
    CHECK(g_mdio_ops.size() > ops);
    for (size_t i = ops; i < g_mdio_ops.size(); ++i) CHECK(g_mdio_ops[i].find(" r ") != std::string::npos);
    CHECK(std::memcmp(dma.data(), g_dma, sizeof g_dma) == 0);
    CHECK(d.tx_head == 1 && d.tx_tail == 0 && (d.tx_desc[3] & kOwn) && (d.rx_desc[3] & kOwn));
    return true;
}

/* A port that never came up may have no clock: not one access. */
bool diag_leaves_a_dead_port_alone() {
    reset_model();
    Mac never;
    Diag d{};
    never.snapshot(kPhyAddr, d);
    CHECK(g_log.empty() && diag_verdict(d) == Verdict::kPortDown);
    return true;
}

bool diag_tells_causes_apart() {
    Mac m;
    CHECK(up(m, 1));
    const uint32_t ring = static_cast<uint32_t>(ring_bus(1, false));
    uint8_t f[64] = {};
    set_mreg(1, CUR_TX_DESC, ring);
    for (uint32_t i = 0; i < kRingDescs - 1; ++i) CHECK(m.tx(f, sizeof f) == 0);
    // the board's picture: a full ring, nothing completed, nothing sent
    CHECK(verdict_of(m) == Verdict::kTxNotFetched);
    set_mreg(1, DMA_STATUS, 1u << 14 | 1u << 12);
    CHECK(verdict_of(m) == Verdict::kBusError);
    set_mreg(1, DMA_STATUS, 0);
    set_mreg(1, MTL_TXQ0_DEBUG, 1u << 4); // frames wait in the FIFO: fetched, but the MAC does not send
    CHECK(verdict_of(m) == Verdict::kTxStuckInMac);
    set_mreg(1, MTL_TXQ0_DEBUG, 0);
    set_mreg(1, CUR_TX_DESC, ring + 16 * (kRingDescs - 1)); // the engine is done, memory does not show it
    CHECK(verdict_of(m) == Verdict::kWriteBackUnseen);
    CHECK(dma_complete_tx(1) == kRingDescs - 1 && m.reclaim_tx() == kRingDescs - 1);
    set_mreg(1, MMC_TX_GB, 63);
    CHECK(verdict_of(m) == Verdict::kSerdesDown); // XPCS without receive link
    g_xpcs[0x1f0001] = 0x0004;
    CHECK(verdict_of(m) == Verdict::kNothingReceived);
    set_mreg(1, MMC_RX_GB, 40);
    set_mreg(1, MMC_RX_CRC, 40);
    CHECK(verdict_of(m) == Verdict::kOnlyBadFrames);
    set_mreg(1, MMC_RX_CRC, 0);
    CHECK(verdict_of(m) == Verdict::kRxNotDelivered);
    CHECK(dma_receive(1, f, 64));
    Got g{};
    CHECK(m.rx_poll(deliver, &g, 10) == 1);
    CHECK(verdict_of(m) == Verdict::kWorking);
    set_mreg(1, DMA_STATUS, 0xffffffffu);
    CHECK(verdict_of(m) == Verdict::kGone);
    return true;
}

/* About 5 s and 35 s after link up (the link is polled every 500 ms), again after a new link, four at most. */
bool diag_schedule() {
    DiagSchedule s;
    std::vector<uint32_t> due;
    for (uint32_t i = 1; i <= 200; ++i)
        if (s.due(true)) due.push_back(i);
    CHECK((due == std::vector<uint32_t>{10, 70}));
    CHECK(!s.due(false));
    uint32_t n = 0;
    for (int flap = 0; flap < 5; ++flap) {
        for (uint32_t i = 0; i < 20; ++i) n += s.due(true);
        CHECK(!s.due(false));
    }
    CHECK(n == 2);
    return true;
}

struct Scenario {
    const char *name;
    bool (*fn)();
};
/* Before power goes away (shutdown_q8b): TX DMA stops before the transmitter, the receiver before RX DMA (the
 * XGMAC order Linux's dwxgmac2 stop paths use), and every enable bit ends clear. */
bool stop_halts_dma_and_mac() {
    Mac m;
    CHECK(up(m, 1));
    constexpr uint32_t CH_TX_CONTROL = 0x3104, CH_RX_CONTROL = 0x3108;
    CHECK((mreg(1, CH_TX_CONTROL) & 1u) && (mreg(1, CH_RX_CONTROL) & 1u));
    const size_t from = g_log.size();
    m.stop();
    CHECK(!(mreg(1, TX_CONFIG) & 1u) && !(mreg(1, RX_CONFIG) & 1u));
    CHECK(!(mreg(1, CH_TX_CONTROL) & 1u) && !(mreg(1, CH_RX_CONTROL) & 1u));
    const int st = find_write(4, kMacBase[1] + CH_TX_CONTROL, from), te = find_write(4, kMacBase[1] + TX_CONFIG, from);
    const int re = find_write(4, kMacBase[1] + RX_CONFIG, from), sr = find_write(4, kMacBase[1] + CH_RX_CONTROL, from);
    CHECK(st >= 0 && te > st && re > te && sr > re);
    m.stop(); /* twice is harmless */
    Mac never;
    never.stop(); /* a port that never came up: no access */
    return true;
}

const Scenario kScenarios[] = {
    {"stop_halts_dma_and_mac", stop_halts_dma_and_mac},
    {"common_bits", common_bits},       {"common_order", common_order},
    {"tamap_contents", tamap_contents}, {"firmware_tamap_reported", firmware_tamap_reported},
    {"msigen_masked", msigen_masked},   {"dead_function_is_refused", dead_function_is_refused},
    {"port_bring_up", port_bring_up},   {"port_needs_common", port_needs_common},
    {"descriptor_addresses_offset", descriptor_addresses_offset},
    {"ring_len_and_erratum", ring_len_and_erratum},
    {"tx_full_returns_minus_one_then_recovers", tx_full_returns_minus_one_then_recovers},
    {"rx_poll_budget", rx_poll_budget},
    {"rx_ring_holds_a_late_poll", rx_ring_holds_a_late_poll},
    {"frame_across_descriptors_is_dropped", frame_across_descriptors_is_dropped},
    {"speed_change_reinits_pma", speed_change_reinits_pma},
    {"pma_timeout_fails_init", pma_timeout_fails_init},
    {"dma_reset_timeout_fails_init", dma_reset_timeout_fails_init},
    {"dma_area_checked", dma_area_checked},
    {"mdio_c22_c45", mdio_c22_c45},     {"filter_modes", filter_modes},
    {"phy_id_accepted", phy_id_accepted}, {"phy_id_other_refused", phy_id_other_refused},
    {"aneg_2500_advertised", aneg_2500_advertised}, {"link_sequence", link_sequence},
    {"serdes_fifo_follows_link", serdes_fifo_follows_link},
    {"axi_master_as_linux", axi_master_as_linux},
    {"diag_has_no_side_effects", diag_has_no_side_effects},
    {"diag_leaves_a_dead_port_alone", diag_leaves_a_dead_port_alone},
    {"diag_tells_causes_apart", diag_tells_causes_apart},
    {"diag_schedule", diag_schedule},
};

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    for (const Scenario &s : kScenarios)
        if (!std::strcmp(argv[1], s.name)) {
            const bool ok = s.fn();
            std::printf("%s %s\n", s.name, ok ? "PASS" : "FAIL");
            return ok ? 0 : 1;
        }
    std::fprintf(stderr, "unknown scenario %s\n", argv[1]);
    return 2;
}
