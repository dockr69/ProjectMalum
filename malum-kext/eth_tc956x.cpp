/* EthHw over the TC956x: function 0 does the chip's common bring-up, each function drives its own eMAC through
 * its own BAR4, the PHY sits at MDIO address 0x1c behind it. The loader hands both functions' BARs over in
 * /chosen/malum-eth (gate G10, ABI 10). The SC8280XP PCIe is dma-coherent and the stub leaves its SMMU stream
 * in bypass, so a buffer's physical address is its bus address; DMA areas are cleaned/invalidated anyway, which
 * is correct either way. None of this is board-verified. */

#include "eth_tc956x.hpp"
#include "q8b_devtree.hpp"
#include "q8b_pcie.hpp"
#include "qep8121_phy.hpp"
#include "tc956x_mac.hpp"
#include "vma2_kpi.hpp"

namespace malum::eth_tc956x {

namespace {

using namespace malum::tc956x;

constexpr uint64_t kBar0MinBytes = 0x1000u;  /* TAMAP at 0x800 */
constexpr uint64_t kBar4MinBytes = 0x50000u; /* through eMAC1's PMA (0x48000 + 0x4000 + 0x18a8); real size open */
constexpr uint32_t kIOMemoryPhysicallyContiguous = 0x10u, kIODirectionBoth = 3u;

struct Fn {
    uint64_t bar0, bar0_size, bar4, bar4_size;
};

Fn g_fn[2]{};
MmioRegion g_bar0, g_bar4[2];
Mac g_mac[2];
eth::Link g_link[2]{};
DiagSchedule g_diag[2];
MmioRegion g_root; /* the root port's config space, for the diagnostic */

template <int F> uint32_t bar4_rd(uint32_t off) noexcept {
    return g_bar4[F].rd32(off);
}
template <int F> void bar4_wr(uint32_t off, uint32_t v) noexcept {
    g_bar4[F].wr32(off, v);
}
uint32_t bar0_rd(uint32_t off) noexcept {
    return g_bar0.rd32(off);
}
void bar0_wr(uint32_t off, uint32_t v) noexcept {
    g_bar0.wr32(off, v);
}
void sync(void *va, uint32_t len) noexcept {
    cpu_cache_clean_inv(va, len);
}
void delay_us(uint32_t us) noexcept {
    if (us >= 1000u)
        kpi_IOSleep(us / 1000u);
    else
        kpi_IODelay(us);
}

void trace(const char *step, uint32_t port, const uint32_t v[8]) noexcept {
    klog("[Q8B-ETH] eMAC%u serdes %s: emac_ctl %08x rst %08x id %08x/%08x ctrl:dig %08x viewport %08x pma %08x %08x\n",
         port, step, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
}

bool dma_area(DmaArea &out) noexcept {
    IOBufferMemoryDescriptor *md = kpi_IOBufferMemoryDescriptor_withOptions(
        kIOMemoryPhysicallyContiguous | kIODirectionBoth, kMacDmaBytes, 4096u);
    if (!md) return false;
    IOByteCount seg = 0u;
    out.va = static_cast<uint8_t *>(kpi_IOBufferMemoryDescriptor_getBytesNoCopy(md));
    out.pa = kpi_IOGeneralMemoryDescriptor_getPhysicalSegment(reinterpret_cast<IOMemoryDescriptor *>(md), 0u,
                                                              &seg, 0u);
    out.bytes = kMacDmaBytes;
    return out.va && out.pa && seg >= kMacDmaBytes; /* kept for the kernel's lifetime */
}

Env env(uint32_t port) noexcept {
    Env e{};
    e.bar0 = {bar0_rd, bar0_wr};
    e.bar4 = port == 0 ? Mmio{bar4_rd<0>, bar4_wr<0>} : Mmio{bar4_rd<1>, bar4_wr<1>};
    e.sync = sync;
    e.delay_us = delay_us;
    e.trace = trace;
    return e;
}

bool present(void *, uint32_t port) noexcept {
    return port < 2 && g_fn[port].bar4 != 0u;
}

bool read_mac(void *, uint32_t, uint8_t *) noexcept {
    return false; /* no stored address known on the Q8B (open): the port logic derives one */
}

bool init(void *, uint32_t port, const uint8_t mac[6]) noexcept {
    const Fn &f = g_fn[port];
    if (f.bar4_size < kBar4MinBytes || (port == 0 && f.bar0_size < kBar0MinBytes)) {
        klog("[Q8B-ETH] eMAC%u BARs too small (BAR0 0x%llx BAR4 0x%llx)\n", port, f.bar0_size, f.bar4_size);
        return false;
    }
    if (!g_bar4[port].map(f.bar4, kBar4MinBytes) || (port == 0 && !g_bar0.map(f.bar0, kBar0MinBytes))) {
        klog("[Q8B-ETH] eMAC%u BARs could not be mapped\n", port);
        return false;
    }
    Env e = env(port);
    if (port == 0) {
        if (!common_init(e)) {
            klog("[Q8B-ETH] TC956x function 0 reads all ones: not powered or not enumerated\n");
            return false;
        }
        const Tamap t = common_prior_tamap();
        klog("[Q8B-ETH] TC956x revision 0x%x, firmware TAMAP0 src 0x%x:%x trsl 0x%x:%x\n", common_revision(),
             t.src_hi, t.src_lo, t.trsl_hi, t.trsl_lo);
    }
    if (!dma_area(e.dma)) {
        klog("[Q8B-ETH] eMAC%u DMA memory could not be allocated\n", port);
        return false;
    }
    if (!g_mac[port].init(e, port, mac)) {
        klog("[Q8B-ETH] eMAC%u XGMAC/PMA/DMA reset did not complete\n", port);
        return false;
    }
    uint32_t id = 0;
    if (!phy_probe(g_mac[port], kPhyAddr, &id)) {
        klog("[Q8B-ETH] eMAC%u PHY at 0x%x has ID 0x%08x, not the QEP8121: port stays down\n", port, kPhyAddr, id);
        return false;
    }
    if (!phy_start_aneg(g_mac[port], kPhyAddr)) {
        klog("[Q8B-ETH] eMAC%u autonegotiation could not be started\n", port);
        return false;
    }
    klog("[Q8B-ETH] eMAC%u up: XGMAC, XPCS 2500BASE-X, QEP8121 autonegotiating\n", port);
    return true;
}

/* One snapshot, eight lines; the first says what the numbers add up to (tc956x_diag.hpp). */
void log_diag(uint32_t port) noexcept {
    Diag d{};
    g_mac[port].snapshot(kPhyAddr, d);
    klog("[Q8B-ETH] eMAC%u diag: %s\n", port, diag_text(diag_verdict(d)));
    klog("[Q8B-ETH] eMAC%u diag ring: tx head %u tail %u desc %08x %08x %08x %08x, rx next %u taken %u desc %08x %08x "
         "%08x %08x\n", port, d.tx_head, d.tx_tail, d.tx_desc[0], d.tx_desc[1], d.tx_desc[2], d.tx_desc[3], d.rx_head,
         d.rx_taken, d.rx_desc[0], d.rx_desc[1], d.rx_desc[2], d.rx_desc[3]);
    klog("[Q8B-ETH] eMAC%u diag dma: status %08x debug %08x mode %08x sysbus %08x txctl %08x rxctl %08x\n", port,
         d.ch_status, d.dma_debug, d.dma_mode, d.sysbus, d.tx_control, d.rx_control);
    klog("[Q8B-ETH] eMAC%u diag dma tx: base %x:%08x tail %08x cur %08x buf %x:%08x; rx: base %x:%08x tail %08x cur "
         "%08x buf %x:%08x\n", port, d.tx_base_hi, d.tx_base, d.tx_tail_ptr, d.tx_cur, d.tx_buf_hi, d.tx_buf,
         d.rx_base_hi, d.rx_base, d.rx_tail_ptr, d.rx_cur, d.rx_buf_hi, d.rx_buf);
    klog("[Q8B-ETH] eMAC%u diag mtl: mode %08x txq %08x/%08x rxq %08x/%08x map %08x int %08x; mac tx %08x rx %08x "
         "filter %08x rxq %08x %08x feat %08x %08x\n", port, d.mtl_mode, d.txq_mode, d.txq_debug, d.rxq_mode,
         d.rxq_debug, d.rxq_map, d.q_int, d.tx_config, d.rx_config, d.filter, d.rxq_ctrl0, d.rxq_ctrl1, d.feature0,
         d.feature1);
    klog("[Q8B-ETH] eMAC%u diag mmc: tx all %u good %u underflow %u, rx all %u broadcast %u crc %u fifo-overflow %u\n",
         port, d.mmc_tx_gb, d.mmc_tx_g, d.mmc_tx_under, d.mmc_rx_gb, d.mmc_rx_bcast, d.mmc_rx_crc, d.mmc_rx_fifo_over);
    klog("[Q8B-ETH] eMAC%u diag serdes: xpcs ctrl %04x status %04x dig %04x an %04x, phy status %04x specific %04x "
         "partner %04x fifo %04x, emac_ctl %08x clk %08x rst %08x\n", port, d.xpcs_ctrl, d.xpcs_status, d.xpcs_dig,
         d.xpcs_an, d.phy_status, d.phy_specific, d.phy_partner, d.serdes_fifo, d.emac_ctl, d.clk, d.rst);
    if (!g_root.valid()) return;
    /* the root port: command, secondary status (aborts), device control/status (errors it has seen) */
    klog("[Q8B-ETH] eMAC%u diag pcie: root command %08x secondary %08x devctl %08x link %08x, tamap %x:%08x -> "
         "%x:%08x param %08x\n", port, g_root.rd32(0x04), g_root.rd32(0x1c), g_root.rd32(0x78), g_root.rd32(0x80),
         bar0_rd(kTamap + kTamapSrcHi), bar0_rd(kTamap + kTamapSrcLo), bar0_rd(kTamap + kTamapTrslHi),
         bar0_rd(kTamap + kTamapTrslLo), bar0_rd(kTamap + kTamapTrslParam));
}

eth::Link link(void *, uint32_t port) noexcept {
    const Link l = phy_link(g_mac[port], kPhyAddr);
    eth::Link &last = g_link[port];
    const bool changed =
        l.up != last.up || (l.up && (l.mbps != last.mbps || l.full_duplex != last.full_duplex));
    if (changed) {
        if (l.up && !g_mac[port].set_speed(l.mbps))
            klog("[Q8B-ETH] eMAC%u could not switch the MAC to %u Mb/s\n", port, l.mbps);
        (void)phy_link_changed(g_mac[port], kPhyAddr, l.up);
        last = eth::Link{l.up, l.mbps, l.full_duplex};
    }
    if (g_diag[port].due(l.up)) log_diag(port);
    return last;
}

uint32_t tx_room(void *, uint32_t port) noexcept {
    return g_mac[port].tx_room();
}
int tx(void *, uint32_t port, const uint8_t *f, uint32_t len) noexcept {
    return g_mac[port].tx(f, len);
}
uint32_t reclaim(void *, uint32_t port) noexcept {
    return g_mac[port].reclaim_tx();
}
uint32_t rx(void *, uint32_t port, void (*deliver)(void *, const uint8_t *, uint32_t), void *arg,
            uint32_t budget) noexcept {
    return g_mac[port].rx_poll(deliver, arg, budget);
}
void filter(void *, uint32_t port, bool promisc, bool allmulti, uint32_t mc) noexcept {
    g_mac[port].set_filter(promisc, allmulti, mc);
}
void stop(void *, uint32_t port) noexcept { g_mac[port].stop(); }

} // namespace

bool backend(eth::EthHw &out) noexcept {
    uint64_t reg[8] = {};
    if (!q8b_devtree::read_property("/chosen/malum-eth", "reg", reg, sizeof(reg)) || (reg[2] == 0u && reg[6] == 0u)) {
        klog("[Q8B-ETH] no TC956x in the DeviceTree\n");
        return false;
    }
    for (uint32_t f = 0; f < 2; ++f) {
        g_fn[f] = Fn{reg[4 * f], reg[4 * f + 1], reg[4 * f + 2], reg[4 * f + 3]};
        if (g_fn[f].bar4)
            klog("[Q8B-ETH] function %u BAR0 0x%llx size 0x%llx BAR4 0x%llx size 0x%llx\n", f, g_fn[f].bar0,
                 g_fn[f].bar0_size, g_fn[f].bar4, g_fn[f].bar4_size);
    }
    /* both functions sit behind the same controller */
    if (!q8b_pcie::reachable("[Q8B-ETH]", g_fn[0].bar4 ? g_fn[0].bar4 : g_fn[1].bar4)) return false;
    q8b_pcie::open_ethernet_path("[Q8B-ETH]");
    if (q8b_pcie::on_board())
        if (const q8b_pcie::Controller *c = q8b_pcie::controller_of(g_fn[0].bar4 ? g_fn[0].bar4 : g_fn[1].bar4))
            (void)g_root.map(c->ecam, 0x100);
    out = eth::EthHw{nullptr, 2, present, read_mac, init, link, tx_room, tx, reclaim, rx, filter, stop};
    return true;
}

} // namespace malum::eth_tc956x
