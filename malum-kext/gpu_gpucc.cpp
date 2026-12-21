/* SC8280XP GPU clocks and CX GDSC; provenance in gpu_gpucc.hpp (PDDRMmsm, MPL-2.0 OR BSD-2-Clause OR MIT). */

#include "gpu_gpucc.hpp"

namespace ravyn::gpucc {

namespace {

constexpr Clock kClocks[] = {
    {GCC_GPU_MEMNOC_GFX, Block::Gcc, false, 0x71010, 0},
    {GCC_GPU_SNOC_DVM_GFX, Block::Gcc, false, 0x71020, 0},
    {GCC_DDRSS_GPU_AXI, Block::Gcc, false, 0x7115c, 0},
    {GPUCC_AHB, Block::Gpucc, false, 0x1078, 0},
    {GPUCC_CX_GMU, Block::Gpucc, false, 0x1098, GPUCC_GMU_CLK_SRC},
    {GPUCC_HUB_AON, Block::Gpucc, false, 0x1178, 0},
    {GPUCC_HUB_CX_INT, Block::Gpucc, false, 0x1204, GPUCC_HUB_CLK_SRC},
    {GPUCC_HLOS1_VOTE_SMMU, Block::Gpucc, false, 0x5000, 0},
    {GPUCC_GMU_CLK_SRC, Block::Gpucc, true, 0x1120, 0},
    {GPUCC_HUB_CLK_SRC, Block::Gpucc, true, 0x117c, 0},
};

constexpr uint32_t kGpll0Vote = 0x52000;
constexpr uint32_t kVoteMain = 1u << 15; /* gcc_gpu_gpll0_clk_src 600 MHz: the hub root's source 5 */
constexpr uint32_t kVoteDiv = 1u << 16;  /* gcc_gpu_gpll0_div_clk_src 300 MHz: the GMU root's source 6 */
constexpr uint32_t kCbcrEn = 1u << 0, kCbcrOff = 1u << 31, kRcgUpdate = 1u << 0;
constexpr uint32_t kGdscCollapse = 1u << 0, kGdscPwrOn = 1u << 31;

bool poll(const Mmio &m, Block b, uint32_t off, uint32_t mask, uint32_t want, uint32_t us) noexcept {
    for (uint32_t i = 0; i < us; i += 10) {
        if ((m.rd(m.ctx, b, off) & mask) == want) return true;
        m.delay_us(m.ctx, 10);
    }
    return false;
}

} // namespace

const Clock *find(Block b, uint32_t id) noexcept {
    for (const Clock &c : kClocks)
        if (c.block == b && c.id == id) return &c;
    return nullptr;
}

int enable(const Mmio &m, const Clock &c) noexcept {
    if (c.rcg) return kOk;
    const uint32_t v = m.rd(m.ctx, c.block, c.reg);
    if ((v & kCbcrOff) == 0) return kOk; /* already running */
    m.wr(m.ctx, c.block, c.reg, v | kCbcrEn);
    return poll(m, c.block, c.reg, kCbcrOff, 0, 2000) ? kOk : kTimeout;
}

int disable(const Mmio &m, const Clock &c) noexcept {
    if (c.rcg) return kOk;
    const uint32_t v = m.rd(m.ctx, c.block, c.reg);
    if (v & kCbcrOff) return kOk; /* already stopped */
    m.wr(m.ctx, c.block, c.reg, v & ~kCbcrEn);
    return poll(m, c.block, c.reg, kCbcrOff, kCbcrOff, 2000) ? kOk : kTimeout;
}

int set_rate(const Mmio &m, const Clock &c, uint32_t rate) noexcept {
    if (c.root == 0 || rate != kRate200M) return kInval;
    const Clock *r = find(Block::Gpucc, c.root);
    if (!r) return kInval;
    const bool hub = r->id == GPUCC_HUB_CLK_SRC;
    m.wr(m.ctx, Block::Gcc, kGpll0Vote, m.rd(m.ctx, Block::Gcc, kGpll0Vote) | (hub ? kVoteMain : kVoteDiv));
    m.wr(m.ctx, Block::Gpucc, r->reg, 2);
    m.wr(m.ctx, Block::Gpucc, r->reg + 4, hub ? kHubCfg200M : kGmuCfg200M);
    m.wr(m.ctx, Block::Gpucc, r->reg, 0x13);
    if (!poll(m, Block::Gpucc, r->reg, kRcgUpdate, 0, 2000)) return kTimeout;
    m.wr(m.ctx, Block::Gpucc, r->reg, 0);
    return kOk;
}

uint32_t get_rate(const Mmio &m, const Clock &c) noexcept {
    if (c.root == 0) return 0;
    const Clock *r = find(Block::Gpucc, c.root);
    if (!r) return 0;
    const uint32_t cfg = m.rd(m.ctx, Block::Gpucc, r->reg + 4);
    if (cfg == (r->id == GPUCC_HUB_CLK_SRC ? kHubCfg200M : kGmuCfg200M)) return kRate200M;
    return cfg == 0 ? kRateXo : 0;
}

int cx_gdsc_on(const Mmio &m) noexcept {
    const uint32_t v = m.rd(m.ctx, Block::Gpucc, kCxGdscr);
    if ((v & kGdscPwrOn) != 0 && (v & kGdscCollapse) == 0) return kOk;
    m.wr(m.ctx, Block::Gpucc, kCxGdscr, v & ~kGdscCollapse);
    return poll(m, Block::Gpucc, kCxGdscStatus, kGdscPwrOn, kGdscPwrOn, 10000) ? kOk : kTimeout;
}

int cx_gdsc_off(const Mmio &m, uint32_t total_us) noexcept {
    const uint32_t v = m.rd(m.ctx, Block::Gpucc, kCxGdscr);
    if ((v & kGdscCollapse) != 0 && (m.rd(m.ctx, Block::Gpucc, kCxGdscStatus) & kGdscPwrOn) == 0) return kOk;
    m.wr(m.ctx, Block::Gpucc, kCxGdscr, v | kGdscCollapse);
    return poll(m, Block::Gpucc, kCxGdscStatus, kGdscPwrOn, 0, total_us) ? kOk : kTimeout;
}

} // namespace ravyn::gpucc
