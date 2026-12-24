// Host scenarios for malum-kext/gpu_spike.cpp: the gated A690 spike against a fake register file.
#include "gpu_gmu.hpp"
#include "gpu_gmu_boot.hpp"
#include "gpu_smmu.hpp"
#include "gpu_spike.hpp"
#include "gpu_a690_service.hpp"
#include "gpu_green_fs.inc"
#include "gpu_iota_cs.inc"
#include "gpu_rect_vs.inc"
#include "gpu_saxpy_cs.inc"
#include "gpu_spike_state.hpp"

#include <cmath>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace malum::gpu_spike;
namespace gpu_smmu = malum::gpu_smmu;
namespace gmu = malum::gmu;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return false;                                                                                    \
        }                                                                                                    \
    } while (0)

namespace {

constexpr uint32_t gmu_off(uint32_t word) { return (word - 0x1a800) * 4; }
constexpr uint32_t kCbBase = 0x10000, kSmmuPage = 0x1000;

struct Fake {
    std::map<std::pair<int, uint32_t>, uint32_t> regs;
    std::vector<std::string> logs;
    uint32_t reads = 0, writes = 0, gpu_accesses = 0, delay = 0, hfi_msgs = 0, smmu_writes = 0;
    bool cx_powers = true;  /* the CX GDSC reports PWR_ON once COLLAPSE is clear */
    bool cm3_boots = true;  /* FW_INIT_RESULT = 0x100 after the reset is released (with the ITCM loaded) */
    bool gx_powers = true;  /* the GMU firmware powers GX on the OOB request */
    bool gx_sticks = false; /* GX ignores its SW_COLLAPSE (something else still holds it) */
    bool cp_runs = true;    /* the CP consumes the ring once CP_SQE_CNTL = 1 */
    bool cp_writes = true;  /* CP_MEM_WRITE lands (false: only the fence does) */
    bool cs_runs = true;    /* CP_EXEC_CS runs the expected shader (false: the dispatch is dropped) */
    uint32_t cs_dispatches = 0;
    bool ubo_loads = true;  /* indirect constant loads land (false: the constant file keeps zeros) */
    uint64_t const_src[64] = {}; /* indirect CP_LOAD_STATE6 constant sources by destination vec4 */
    bool draw_runs = true;   /* CP_DRAW_INDX_OFFSET rasterizes vs_rect / fs_green (false: the draw is dropped) */
    bool ccu_flushes = true; /* PC_CCU_FLUSH_COLOR_TS cleans the color CCU (false: pixels stay in the cache) */
    uint32_t draws = 0, ib_write_faults = 0;
    struct Pending {
        uint64_t base;
        uint32_t pitch, w, h, color;
    } pending[4] = {};
    uint32_t npending = 0;      /* drawn pixels waiting in the color CCU */
    uint32_t cp_rptr = 0, wptr_kicks = 0, trust_after_kick = 0;
    uint32_t gpu_intid = 332;  /* where the RBBM interrupt reaches the GIC (sc8280xp.dtsi: SPI 300) */
    uint32_t gicd_writes = 0, irq_mask_sets = 0;
    std::vector<std::string> events; /* the recovery's milestones in the order the hardware saw them */
    uint32_t itcm0 = 0xddccbbaau; /* the first ITCM word the CM3 expects (test image; real image: its own) */
    std::map<uint64_t, std::pair<uint8_t *, uint32_t>> dma; /* phys -> (cpu, size) */
    uint64_t next_phys = 0x880f00000ull;
} g;

void free_dma() {
    for (auto &[phys, m] : g.dma) std::free(m.first);
    g.dma.clear();
}

uint32_t &reg(Win w, uint32_t off) { return g.regs[{int(w), off}]; }

bool dma_alloc(void *, uint32_t size, uint64_t *phys, uint8_t **cpu) {
    auto *p = static_cast<uint8_t *>(std::aligned_alloc(4096, size));
    if (!p) return false;
    std::memset(p, 0, size);
    *phys = g.next_phys;
    *cpu = p;
    g.dma[g.next_phys] = {p, size};
    g.next_phys += size;
    return true;
}
void barrier(void *) {}

uint64_t *table_va(void *, uint64_t phys) {
    auto it = g.dma.upper_bound(phys);
    if (it == g.dma.begin()) return nullptr;
    --it;
    if (phys - it->first >= it->second.second) return nullptr;
    return reinterpret_cast<uint64_t *>(it->second.first + (phys - it->first));
}

/* What a bank's TTBR0/TTBR1 makes of an address: the CPU bytes behind it, as the walker would find them. */
uint8_t *translate(int bank, int ttbr, uint64_t iova) {
    const uint32_t off = kCbBase + uint32_t(bank) * kSmmuPage + (ttbr ? 0x28 : 0x20);
    const uint64_t t = (uint64_t(reg(Win::Smmu, off + 4)) << 32 | reg(Win::Smmu, off)) & gpu_smmu::kDescAddr;
    const gpu_smmu::Env e{nullptr, nullptr, nullptr, table_va, nullptr, nullptr};
    const uint64_t d = gpu_smmu::lookup(e, gpu_smmu::Root{t}, iova);
    if (!d) return nullptr;
    return reinterpret_cast<uint8_t *>(table_va(nullptr, (d & gpu_smmu::kDescAddr) + (iova & 0xfff)));
}

uint64_t reg64(Win w, uint32_t word) { return uint64_t(reg(w, (word + 1) * 4)) << 32 | reg(w, word * 4); }

/* The GPU bank as the SMMU walks it: bit 48 selects TTBR1 (the kernel's half), else TTBR0 (a client's). */
uint8_t *gpu_ptr(uint64_t iova) { return translate(0, int((iova >> 48) & 1), iova); }

uint64_t gpu_desc(uint64_t iova) {
    const uint32_t off = kCbBase + ((iova >> 48) & 1 ? 0x28 : 0x20);
    const uint64_t t = (uint64_t(reg(Win::Smmu, off + 4)) << 32 | reg(Win::Smmu, off)) & gpu_smmu::kDescAddr;
    const gpu_smmu::Env le{nullptr, nullptr, nullptr, table_va, nullptr, nullptr};
    return gpu_smmu::lookup(le, gpu_smmu::Root{t}, iova);
}

/* unprivileged writes need AP[1] (bit 6) and no AP[2] (bit 7) */
bool unpriv_writable(uint64_t iova) { return (gpu_desc(iova) & 0xc0u) == 0x40u; }

bool unpriv_readable(uint64_t iova) {
    if (!((iova >> 48) & 1)) return (gpu_desc(iova) & 0x40u) != 0;
    const uint32_t off = kCbBase + 0x28;
    const uint64_t t = (uint64_t(reg(Win::Smmu, off + 4)) << 32 | reg(Win::Smmu, off)) & gpu_smmu::kDescAddr;
    const gpu_smmu::Env le{nullptr, nullptr, nullptr, table_va, nullptr, nullptr};
    return (gpu_smmu::lookup(le, gpu_smmu::Root{t}, iova) & 0x40u) != 0;
}

uint32_t gpu_word(uint64_t iova) {
    const uint8_t *p = gpu_ptr(iova);
    return p ? *reinterpret_cast<const uint32_t *>(p) : 0u;
}

/* CP_EXEC_CS as cs_iota would run it: only when the shader, its descriptor and the IB came through the GPU's
 * tables with the page rights the hardware needs. A model of the plumbing, not of the shader cores. */
bool code_is(uint64_t code, const malum::a690cs::Program &p) {
    for (uint32_t i = 0; i < p.code_dwords; ++i)
        if (gpu_word(code + 4 * i) != p.code[i]) return false;
    return true;
}

/* UAV `slot`'s element i, through its descriptor (base, start offset, width) */
uint32_t *uav_elem(uint64_t desc, uint32_t slot, uint32_t i) {
    const uint64_t d = desc + 64 * slot;
    if (!unpriv_readable(d) || i >= (gpu_word(d + 4) & 0x7fff)) return nullptr;
    const uint64_t base = (uint64_t(gpu_word(d + 20)) << 32 | gpu_word(d + 16)) + ((gpu_word(d + 8) >> 16) & 0x3f) * 4;
    return reinterpret_cast<uint32_t *>(translate(0, 1, base + 4 * i));
}

void exec_cs() {
    ++g.cs_dispatches;
    const uint64_t code = reg64(Win::Gpu, 0xa9b4), desc = reg64(Win::Gpu, 0xa9f2);
    const uint32_t global = reg(Win::Gpu, 0xb991 * 4);
    if (!g.cs_runs || !unpriv_readable(code)) return;
    if (code_is(code, malum::gpu_iota::kProgram)) {
        for (uint32_t i = 0; i < global; ++i)
            if (uint32_t *o = uav_elem(desc, 0, i)) *o = i * 3 + 7;
    } else if (code_is(code, malum::gpu_saxpy::kProgram)) {
        const uint64_t src = g.const_src[4]; /* alpha: c4.x, pushed from the constant buffer */
        float a = 0;
        if (src && unpriv_readable(src)) {
            const uint32_t bits = gpu_word(src);
            std::memcpy(&a, &bits, 4);
        }
        for (uint32_t i = 0; i < global; ++i) {
            uint32_t *x = uav_elem(desc, 0, i), *y = uav_elem(desc, 1, i);
            if (!x || !y) continue;
            float fx, fy;
            std::memcpy(&fx, x, 4);
            std::memcpy(&fy, y, 4);
            const float r = std::fma(a, fx, fy);
            std::memcpy(y, &r, 4);
        }
    }
}

bool code_is(uint64_t code, const malum::a690draw::Shader &sh) {
    for (uint32_t i = 0; i < sh.code_dwords; ++i)
        if (gpu_word(code + 4 * i) != sh.code[i]) return false;
    return true;
}

/* CP_DRAW_INDX_OFFSET as vs_rect + fs_green would draw it: a RECTLIST from (0, 0) to (32, 32) in window
 * coordinates, cut at the window scissor, into the color CCU. Only with the shaders readable unprivileged, the
 * vertex id and color routed to their registers, the viewport transform off and an RGBA8 sysmem target. */
void exec_draw(uint64_t iova, uint32_t at) {
    ++g.draws;
    const uint64_t vs = reg64(Win::Gpu, 0xa81c), fs = reg64(Win::Gpu, 0xa983);
    const uint32_t w0 = gpu_word(iova + 4 * (at + 1)), verts = gpu_word(iova + 4 * (at + 3));
    if (!g.draw_runs || w0 != (8u | 2u << 6) || verts != 2 || !unpriv_readable(vs) || !unpriv_readable(fs)) return;
    if (!code_is(vs, malum::gpu_rect_vs::kShader) || !code_is(fs, malum::gpu_green_fs::kShader)) return;
    if ((reg(Win::Gpu, 0xa001 * 4) & 0xff) != malum::gpu_rect_vs::kShader.in_regid ||
        (reg(Win::Gpu, 0xa803 * 4) & 0xff) != malum::gpu_rect_vs::kShader.out_regid ||
        reg(Win::Gpu, 0xa98e * 4) != malum::gpu_green_fs::kShader.out_regid || !(reg(Win::Gpu, 0x8000 * 4) & 0x100) ||
        (reg(Win::Gpu, 0x8822 * 4) & 0xff) != 48 || ((reg(Win::Gpu, 0x8800 * 4) >> 22) & 3) != 3 || g.npending == 4)
        return;
    const uint32_t br = reg(Win::Gpu, 0x80f1 * 4), sw = (br & 0xffff) + 1, sh = (br >> 16) + 1;
    g.pending[g.npending++] = {reg64(Win::Gpu, 0x8825), (reg(Win::Gpu, 0x8823 * 4) & 0xffff) << 6, sw < 32 ? sw : 32,
                               sh < 32 ? sh : 32, 0xff00ff00u};
}

/* PC_CCU_FLUSH_COLOR_TS: the drawn pixels reach memory, then the timestamp */
void ccu_flush(uint64_t addr, uint32_t value) {
    if (!g.ccu_flushes) return;
    for (uint32_t k = 0; k < g.npending; ++k) {
        const auto &p = g.pending[k];
        for (uint32_t y = 0; y < p.h; ++y)
            for (uint32_t x = 0; x < p.w; ++x)
                if (uint8_t *px = translate(0, 1, p.base + uint64_t(y) * p.pitch + 4 * x))
                    *reinterpret_cast<uint32_t *>(px) = p.color;
    }
    g.npending = 0;
    if (uint8_t *t = translate(0, 1, addr)) *reinterpret_cast<uint32_t *>(t) = value;
}

/* An IB: register writes land in the GPU window, CP_EXEC_CS dispatches, CP_DRAW_INDX_OFFSET draws, CP_EVENT_WRITE
 * cleans the color CCU; the IB must be readable unprivileged. */
void run_ib(uint64_t iova, uint32_t dwords) {
    if (!unpriv_readable(iova)) return;
    for (uint32_t i = 0; i < dwords;) {
        const uint32_t h = gpu_word(iova + 4 * i), type = h >> 28;
        const uint32_t count = type == 7 ? h & 0x3fffu : h & 0x7fu;
        if (type == 4)
            for (uint32_t k = 0; k < count; ++k) reg(Win::Gpu, (((h >> 8) & 0x3ffffu) + k) * 4) = gpu_word(iova + 4 * (i + 1 + k));
        else if (type == 7 && ((h >> 16) & 0x7fu) == 0x33)
            exec_cs();
        else if (type == 7 && ((h >> 16) & 0x7fu) == 0x3d && count == 3) { /* CP_MEM_WRITE from an IB */
            const uint64_t a = uint64_t(gpu_word(iova + 4 * (i + 2))) << 32 | gpu_word(iova + 4 * (i + 1));
            if (unpriv_writable(a)) *reinterpret_cast<uint32_t *>(gpu_ptr(a)) = gpu_word(iova + 4 * (i + 3));
            else ++g.ib_write_faults;
        }
        else if (type == 7 && ((h >> 16) & 0x7fu) == 56 && count == 3)
            exec_draw(iova, i);
        else if (type == 7 && ((h >> 16) & 0x7fu) == 70 && count == 4 && gpu_word(iova + 4 * (i + 1)) == 29)
            ccu_flush(uint64_t(gpu_word(iova + 4 * (i + 3))) << 32 | gpu_word(iova + 4 * (i + 2)),
                      gpu_word(iova + 4 * (i + 4)));
        else if (type == 7 && ((h >> 16) & 0x7fu) == 0x34 && g.ubo_loads) {
            const uint32_t w0 = gpu_word(iova + 4 * (i + 1));
            if (((w0 >> 14) & 3) == 1 && ((w0 >> 16) & 3) == 2 && (w0 & 0x3fff) < 64) /* constants, indirect */
                g.const_src[w0 & 0x3fff] = uint64_t(gpu_word(iova + 4 * (i + 3))) << 32 | gpu_word(iova + 4 * (i + 2));
        }
        i += 1 + count;
    }
}

/* The CP: reads the ring through the GPU bank's kernel half, runs CP_MEM_WRITE and CACHE_FLUSH_TS, writes its
 * read pointer back. Every other packet is skipped by its count. */
void cp_runs_ring(uint32_t wptr) {
    ++g.wptr_kicks;
    if (!g.cp_runs || reg(Win::Gpu, 0x0808 * 4) != 1 || reg64(Win::Gpu, 0x0830) != kSqeIova) return;
    /* CP_APRIV_CNTL 0x6e (hw_init) makes ring fetch, PM4 memory accesses and the RPTR shadow privileged, not
     * the SQE's instruction fetch: its page must allow unprivileged reads (AP[1], descriptor bit 6), or the CP
     * faults instead of running. */
    {
        const uint32_t off = kCbBase + 0x28;
        const uint64_t t = (uint64_t(reg(Win::Smmu, off + 4)) << 32 | reg(Win::Smmu, off)) & gpu_smmu::kDescAddr;
        const gpu_smmu::Env le{nullptr, nullptr, nullptr, table_va, nullptr, nullptr};
        if (!(gpu_smmu::lookup(le, gpu_smmu::Root{t}, kSqeIova) & 0x40u)) return;
    }
    const uint64_t base = reg64(Win::Gpu, 0x0800);
    auto word = [&](uint32_t i) {
        const uint8_t *p = translate(0, 1, base + 4 * (i % 8192));
        return p ? *reinterpret_cast<const uint32_t *>(p) : 0u;
    };
    auto store = [&](uint64_t iova, uint32_t v) {
        if (uint8_t *p = translate(0, 1, iova)) *reinterpret_cast<uint32_t *>(p) = v;
    };
    for (uint32_t i = g.cp_rptr; i != wptr;) {
        const uint32_t h = word(i), type = h >> 28;
        const uint32_t count = type == 7 ? h & 0x3fffu : h & 0x7fu, op = (h >> 16) & 0x7fu;
        if (type == 7 && op == 0x3d && count == 3 && g.cp_writes)
            store(uint64_t(word(i + 2)) << 32 | word(i + 1), word(i + 3));
        if (type == 7 && op == 0x46 && count == 4) {
            store(uint64_t(word(i + 3)) << 32 | word(i + 2), word(i + 4));
            if (word(i + 1) & 0x80000000u) reg(Win::Gpu, 0x0201 * 4) |= 1u << 20; /* RBBM_INT_0_STATUS */
        }
        if (type == 7 && op == 0x3f && count == 3) run_ib(uint64_t(word(i + 2)) << 32 | word(i + 1), word(i + 3));
        i = (i + 1 + count) % 8192;
    }
    g.cp_rptr = wptr;
    store(reg64(Win::Gpu, 0x0804), wptr);
}

/* The GMU's side of an HFI message: read queue 0 through the GMU bank, acknowledge on queue 1. */
void gmu_answers_hfi() {
    auto *region = reinterpret_cast<uint32_t *>(translate(1, 0, gmu::kHfiTable));
    if (!region) return;
    uint32_t *qh = gmu::hfi_qhdr(region, 0), *ah = gmu::hfi_qhdr(region, 1);
    uint32_t *q0 = region + (gmu::kHfiQ0 - gmu::kHfiTable) / 4, *q1 = region + (gmu::kHfiQ1 - gmu::kHfiTable) / 4;
    const uint32_t hdr = q0[qh[gmu::kQhRead]], w = ah[gmu::kQhWrite];
    q1[w] = (hdr & 0xffu) | 3u << 8 | 2u << 16;
    q1[(w + 1) % gmu::kQWords] = hdr;
    q1[(w + 2) % gmu::kQWords] = 0;
    ah[gmu::kQhWrite] = (w + 4) % gmu::kQWords;
    qh[gmu::kQhRead] = qh[gmu::kQhWrite];
    reg(Win::Gmu, gmu_off(0x1f992)) |= 1u;
    ++g.hfi_msgs;
}

uint32_t rd(void *, Win w, uint32_t off) {
    ++g.reads;
    if (w != Win::Gcc && w != Win::Gpucc) ++g.gpu_accesses;
    /* GICD_ISPENDR: a level-sensitive line is pending while the RBBM drives it, enabled or not */
    if (w == Win::Gicd && off == 0x200 + g.gpu_intid / 32 * 4 &&
        (reg(Win::Gpu, 0x0201 * 4) & reg(Win::Gpu, 0x0038 * 4) & (1u << 20)))
        return reg(w, off) | 1u << (g.gpu_intid % 32);
    return reg(w, off);
}

void wr(void *, Win w, uint32_t off, uint32_t v) {
    ++g.writes;
    if (w != Win::Gcc && w != Win::Gpucc) ++g.gpu_accesses;
    if (w == Win::Smmu) ++g.smmu_writes;
    uint32_t &r = reg(w, off);
    r = v;
    if (w == Win::Gpucc && (off == 0x1120 || off == 0x117c)) r &= ~1u;     /* RCG update done at once */
    if ((w == Win::Gcc || w == Win::Gpucc) && (v & 1u) && off != 0x106c && off != 0x1120 && off != 0x117c &&
        off != 0x100c)
        r &= ~0x80000000u; /* branch running */
    if (w == Win::Gpucc && off == 0x106c && !(v & 1u) && g.cx_powers) {
        reg(Win::Gpucc, 0x1540) |= 0x80000000u;
        if (!g.events.empty()) g.events.emplace_back("cx_on");
    }
    if (w == Win::Gpucc && off == 0x106c && (v & 1u)) { /* CX collapses, GX with it */
        reg(Win::Gpucc, 0x1540) &= ~0x80000000u;
        reg(Win::Gpucc, 0x100c) &= ~0x80000000u;
        g.events.emplace_back("cx_collapse");
    }
    for (uint32_t b : {0x1078u, 0x1098u, 0x1178u, 0x1204u, 0x5000u})
        if (w == Win::Gpucc && off == b && !(v & 1u)) r |= 0x80000000u; /* branch stopped */
    for (uint32_t b : {0x71010u, 0x71020u, 0x7115cu})
        if (w == Win::Gcc && off == b && !(v & 1u)) r |= 0x80000000u;
    if (w == Win::Gpucc && off == 0x100c && (v & 1u) && (reg(Win::Gpucc, 0x1540) & 0x80000000u) &&
        !g.gx_sticks) { /* GX SW_COLLAPSE with CX up: GX powers off (gdsc.c gdsc_toggle_logic(GDSC_OFF)) */
        r &= ~0x80000000u;
        g.events.emplace_back("gx_collapse");
    }
    if (w == Win::Gpucc && off == 0x1508) g.events.emplace_back((v & 1u) ? "gx_clamp" : "gx_unclamp");
    if (w == Win::Gpu && off == 0x0808 * 4 && v == 3) g.events.emplace_back("sqe_halt");
    if (w == Win::Gicd) ++g.gicd_writes;
    if (w == Win::Gpu && off == 0x0037 * 4) reg(Win::Gpu, 0x0201 * 4) &= ~v; /* RBBM_INT_CLEAR_CMD */
    if (w == Win::Gpu && off == 0x0038 * 4 && v) ++g.irq_mask_sets;
    if (w == Win::Gpu && off == 0x0016 * 4) reg(Win::Gpu, 0x0017 * 4) = v & 1u; /* RBBM_GBIF_HALT_ACK */
    if (w == Win::Gpu && off == 0x3c45 * 4) {
        reg(Win::Gpu, 0x3c46 * 4) = v; /* GBIF_HALT_ACK */
        if (v == 2) g.events.emplace_back("gbif_halt");
    }
    if (w == Win::Gpu && off == 0x0043 * 4 && v == 1) { /* RBBM_SW_RESET_CMD: the CP starts over */
        g.cp_rptr = 0;
        g.events.emplace_back("sw_reset");
    }
    if (w == Win::Gpu && off == 0x0043 * 4 && v == 0 && !g.events.empty() && g.events.back() == "sw_reset")
        g.events.emplace_back("sw_reset_clear");
    if (w == Win::Gpu && off == 0x0807 * 4) cp_runs_ring(v);
    if (w == Win::Gpu && off == 0xf400 * 4 && v == 0) g.trust_after_kick = g.wptr_kicks;
    if (w != Win::Gmu) return;
    /* RSCC ack: only once its sequencer and the PDC are programmed (board, 2026-12-23) */
    if (off == gmu_off(0x23b07) && (v & 2u) && reg(Win::Rscc, 0x610) && reg(Win::Pdc, 0x4500) == 0x80000001u)
        reg(Win::Gmu, gmu_off(0x23b08)) |= 2u;
    if (off == gmu_off(0x23b07) && v == 1) { /* RSCC power-off request: the RSC reports the GPU off */
        reg(Win::Rscc, 0x0004 * 4) |= 1u << 16;
        g.events.emplace_back("rsc_off");
    }
    if (off == gmu_off(0x1f800) && v == 1 && reg(Win::Gmu, gmu_off(0x1f81c)) == 0x100) {
        reg(Win::Gmu, gmu_off(0x1f81c)) = 0; /* the CM3 halts */
        g.events.emplace_back("cm3_reset");
    }
    if (off == gmu_off(0x1f800) && v == 0 && g.cm3_boots && reg(Win::Gmu, 0x3000) == g.itcm0)
        reg(Win::Gmu, gmu_off(0x1f81c)) = 0x100; /* CM3 up, and only with the ITCM loaded */
    if (off == gmu_off(0x1f986) && v == 1) reg(Win::Gmu, gmu_off(0x1f980)) |= 1u;
    if (off == gmu_off(0x1f991)) reg(Win::Gmu, gmu_off(0x1f992)) &= ~v;
    if (off == gmu_off(0x1f994) && v == 1) gmu_answers_hfi();
    if (off == gmu_off(0x1f994) && v == gmu::kOobGpuRequest) {
        reg(Win::Gmu, gmu_off(0x1f992)) |= gmu::kOobGpuGranted;
        if (g.gx_powers) reg(Win::Gpucc, 0x100c) |= 0x80000000u;
    }
}

void delay(void *, uint32_t us) { g.delay += us; }

void log(const char *fmt, uint32_t a, uint32_t b) {
    char buf[200];
    std::snprintf(buf, sizeof buf, fmt, a, b);
    g.logs.emplace_back(buf);
}

Env env() {
    free_dma();
    g = Fake{};
    reg(Win::Smmu, 0x20) = 0x10;            /* IDR0: 16 stream-match registers */
    reg(Win::Smmu, 0x24) = 3u << 28 | 8u;   /* IDR1: 4 KiB pages, 16 global pages, 8 context banks */
    reg(Win::Smmu, 0x0) = 0x1;              /* sCR0: client ports bypass (as reset) */
    reg(Win::Gicd, 0x0004) = 0x1f;          /* GICD_TYPER: ITLinesNumber 31, INTIDs up to 1023 */
    reg(Win::Gicd, 0x0000) = 0x50;          /* GICD_CTLR: ARE_NS, Group 1 NS enabled */
    for (uint32_t tcs : {0x346u, 0x3eeu, 0x496u, 0x53eu}) reg(Win::Rscc, tcs * 4) = 1; /* no RPMh vote pending */
    /* after UEFI: CX collapsed, every branch off, roots at the crystal */
    reg(Win::Gpucc, 0x106c) = 0x1;
    reg(Win::Gpucc, 0x100c) = 0x1;
    for (uint32_t off : {0x1078u, 0x1098u, 0x1178u, 0x1204u, 0x5000u}) reg(Win::Gpucc, off) = 0x80000000u;
    for (uint32_t off : {0x71010u, 0x71020u, 0x7115cu}) reg(Win::Gcc, off) = 0x80000000u;
    return Env{nullptr, rd, wr, delay, log, dma_alloc, barrier};
}

std::vector<uint8_t> g_sqe(8, 0x11), g_gmu;

Firmware fw() {
    g_gmu.assign(16, 0);
    g_gmu[4] = 4; /* block {va 0 (ITCM), size 4} */
    g_gmu.insert(g_gmu.end(), {0xaa, 0xbb, 0xcc, 0xdd});
    const uint8_t mem_block[16] = {0x00, 0x40, 0, 0, 8, 0, 0, 0}; /* {va 0x4000 (GMU memory), size 8} */
    g_gmu.insert(g_gmu.end(), mem_block, mem_block + 16);
    g_gmu.insert(g_gmu.end(), {1, 2, 3, 4, 5, 6, 7, 8});
    return Firmware{g_sqe.data(), g_sqe.size(), g_gmu.data(), g_gmu.size()};
}

bool logged(const char *needle) {
    for (const auto &l : g.logs)
        if (l.find(needle) != std::string::npos) return true;
    return false;
}

bool no_request_touches_nothing() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{0, true});
    CHECK(o.reached == 0 && o.err == kOk);
    CHECK(g.reads == 0 && g.writes == 0 && g.logs.empty()); /* QEMU: no [Q8B-GPU] line without the boot-arg */
    return true;
}

bool step_out_of_range() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{kLastStep + 1, true});
    CHECK(o.err == kInval && g.reads == 0 && g.writes == 0);
    CHECK(logged("[Q8B-GPU]"));
    return true;
}

bool bad_firmware_stops_before_hardware() {
    const Env e = env();
    Firmware f = fw();
    f.sqe_len = 6; /* not whole dwords */
    Outcome o = run(e, f, Request{2, true});
    CHECK(o.reached == 0 && o.err == kInval && g.reads == 0 && g.writes == 0);
    CHECK(logged("step 0") && logged("SQE"));
    f = fw();
    g_gmu[4] = 0x40; /* block runs past the image */
    o = run(e, f, Request{2, true});
    CHECK(o.err == kInval && g.reads == 0 && logged("GMU"));
    f = fw();
    f.gmu = nullptr;
    f.gmu_len = 0;
    o = run(e, f, Request{1, true});
    CHECK(o.err == kInval && g.reads == 0); /* no /chosen/malum-gpu-fw: nothing runs */
    return true;
}

bool g11_reports_three_words() {
    const Env e = env();
    reg(Win::Gpucc, 0x1540) = 0x80000000u;
    const Outcome o = run(e, fw(), Request{1, true});
    CHECK(o.reached == 1 && o.err == kOk);
    CHECK(g.writes == 0 && g.reads == 3 && g.gpu_accesses == 0); /* read-only, gpucc only */
    CHECK(logged("CX GDSCR=0x00000001 status=0x80000000 (on)"));
    CHECK(logged("GX GDSCR=0x00000001 (off)"));
    return true;
}

bool uncooled_stops_after_step1() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{9, false});
    CHECK(o.reached == 1 && o.err == kSkipped);
    CHECK(g.writes == 0);
    CHECK(logged("malum_gpu_cooled=1"));
    return true;
}

bool step2_powers_cx_and_clocks() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{2, true});
    CHECK(o.reached == 2 && o.err == kOk);
    CHECK(g.gpu_accesses == 0); /* nothing beyond the clock controllers yet */
    CHECK((reg(Win::Gpucc, 0x106c) & 1u) == 0 && (reg(Win::Gpucc, 0x1540) & 0x80000000u));
    CHECK(reg(Win::Gpucc, 0x1124) == 0x602 && reg(Win::Gpucc, 0x1180) == 0x505); /* GMU and hub roots 200 MHz */
    for (uint32_t off : {0x1078u, 0x1098u, 0x1178u, 0x1204u, 0x5000u})
        CHECK((reg(Win::Gpucc, off) & 0x80000001u) == 1u);
    for (uint32_t off : {0x71010u, 0x71020u, 0x7115cu}) CHECK((reg(Win::Gcc, off) & 0x80000001u) == 1u);
    CHECK(logged("step 2 ok"));
    return true;
}

bool step2_timeout_is_named() {
    const Env e = env();
    g.cx_powers = false;
    const Outcome o = run(e, fw(), Request{2, true});
    CHECK(o.reached == 1 && o.err == kTimeout);
    CHECK(logged("CX GDSC") && g.delay > 0 && g.delay <= 10000);
    CHECK(reg(Win::Gpucc, 0x1098) == 0x80000000u); /* no clock touched after the failure */
    CHECK(!logged("SMMU bank")); /* step 3 never ran: no fault dump */
    return true;
}

bool full_spike_reads_back_the_sentinel() {
    const Env e = env();
    reg(Win::Gpu, 0xf400 * 4) = 1;
    const Outcome o = run(e, fw(), Request{9, true});
    CHECK(o.reached == 9 && o.err == kOk);
    CHECK(logged("GPU wrote 0x600d0690 over the CPU's 0xdeadbeef"));
    CHECK(reg(Win::Gpu, 0xf400 * 4) == 0 && g.trust_after_kick == 1); /* trust after ME_INIT, before the submit */
    CHECK(reg(Win::Gpu, 0x0802 * 4) == 0x20c && reg64(Win::Gpu, 0x0804) == kMemptrsIova + 0x100);
    CHECK(g.writes > 148);
    return true;
}

bool compute_shader_runs() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{10, true});
    CHECK(o.reached == 10 && o.err == kOk && g.cs_dispatches == 1);
    CHECK(logged("step 10 A690 ran an ir3 compute shader") && logged("64 results match"));
    const uint8_t *out = translate(0, 1, cs_iova(10, kCsUav0));
    CHECK(out && reinterpret_cast<const uint32_t *>(out)[63] == 63 * 3 + 7);
    CHECK(!unpriv_readable(kRingIova) && unpriv_readable(cs_iova(10, kCsIb))); /* ring privileged, IB not */
    return true;
}

bool dropped_dispatch_is_caught() {
    const Env e = env();
    g.cs_runs = false;
    const Outcome o = run(e, fw(), Request{10, true});
    CHECK(o.reached == 9 && o.err == kIo && g.cs_dispatches == 1);
    CHECK(logged("UAV 0") && logged(" [0] = 0xdeadbeef after the fence"));
    return true;
}

bool saxpy_runs() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{11, true});
    CHECK(o.reached == 11 && o.err == kOk && g.cs_dispatches == 2);
    CHECK(logged("float FMA, two UAVs, a constant buffer"));
    const uint32_t *y = reinterpret_cast<const uint32_t *>(translate(0, 1, cs_iova(11, kCsUav0 + 1)));
    CHECK(y && y[0] == 0x3f800000u && y[63] == 0x431e8000u); /* 1.0, 2.5 * 63 + 1 = 158.5 */
    return true;
}

bool lost_constant_buffer_is_caught() {
    const Env e = env();
    g.ubo_loads = false; /* alpha reads as 0: y stays 1 */
    const Outcome o = run(e, fw(), Request{11, true});
    CHECK(o.reached == 10 && o.err == kIo && logged("UAV 1") && logged(" [1] = 0x3f800000"));
    return true;
}

bool draw_fills_the_target() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{12, true});
    CHECK(o.reached == 12 && o.err == kOk && g.draws == 1);
    CHECK(logged("step 12 A690 drew a RECTLIST through VS and FS") && logged("1024 pixels green"));
    const uint32_t *px = reinterpret_cast<const uint32_t *>(translate(0, 1, draw_iova(kDrawRt)));
    CHECK(px && px[0] == kDrawPixel && px[1023] == kDrawPixel);
    CHECK(unpriv_readable(draw_iova(kDrawVs)) && unpriv_readable(draw_iova(kDrawIb)));
    CHECK(!logged("CCU flush timestamp"));
    return true;
}

bool dropped_draw_is_caught() {
    const Env e = env();
    g.draw_runs = false;
    const Outcome o = run(e, fw(), Request{12, true});
    CHECK(o.reached == 11 && o.err == kIo && g.draws == 1);
    CHECK(logged("0 pixels green") && logged("1024 untouched") && logged("first other pixel 0 = 0xdeadbeef"));
    return true;
}

bool missing_ccu_flush_is_caught() {
    const Env e = env();
    g.ccu_flushes = false; /* the pixels stay in the color cache, the timestamp never lands */
    const Outcome o = run(e, fw(), Request{12, true});
    CHECK(o.reached == 11 && o.err == kIo);
    CHECK(logged("CCU flush timestamp 0x00000000 (not written)") && logged("0 pixels green"));
    return true;
}

bool cp_hang_is_reported() {
    const Env e = env();
    g.cp_runs = false;
    reg(Win::Smmu, kCbBase + 0x58) = 0x402;                  /* bank 0: translation fault */
    reg(Win::Smmu, kCbBase + 0x60) = 0x10100040;
    reg(Win::Smmu, kCbBase + 0x64) = 0x1;
    const Outcome o = run(e, fw(), Request{9, true});
    CHECK(o.reached == 5 && o.err == kTimeout && logged("ME_INIT") && logged("CP_HW_FAULT"));
    CHECK(logged("SMMU bank 0") && logged("FSR=0x00000402") && logged("FAR=0x00000001") && logged("_10100040"));
    CHECK(logged("SMMU bank 1") && logged("(no fault)"));
    CHECK(g.delay <= 1000000 + 200000);
    return true;
}

bool fence_without_value_fails() {
    const Env e = env();
    g.cp_writes = false;
    const Outcome o = run(e, fw(), Request{9, true});
    CHECK(o.reached == 8 && o.err == kIo && logged("holds 0xdeadbeef"));
    return true;
}

bool step3_smmu_banks_and_streams() {
    const Env e = env();
    reg(Win::Smmu, 0x800) = 0x80000123u; /* firmware left SMR 0 in use: keep it */
    const Outcome o = run(e, fw(), Request{3, true});
    CHECK(o.reached == 3 && o.err == kOk);
    CHECK(reg(Win::Smmu, 0x800) == 0x80000123u);
    CHECK(reg(Win::Smmu, 0x804) == (0x80000000u | 0xc00u << 16 | 0x0) && reg(Win::Smmu, 0xc04) == 0);
    CHECK(reg(Win::Smmu, 0x808) == (0x80000000u | 0xc00u << 16 | 0x1) && reg(Win::Smmu, 0xc08) == 0);
    CHECK(reg(Win::Smmu, 0x80c) == (0x80000000u | 0xc00u << 16 | 0x5) && reg(Win::Smmu, 0xc0c) == 1);
    CHECK((reg(Win::Smmu, 0x0) & 1u) == 0);                                   /* client ports translate */
    CHECK(reg(Win::Smmu, kCbBase) == 0x1167 && reg(Win::Smmu, kCbBase + kSmmuPage) == 0x1167); /* SCTLR on */
    CHECK(reg(Win::Smmu, kSmmuPage + 0x0) == 0x1f300 && reg(Win::Smmu, kSmmuPage + 0x4) == 0x1f300); /* CBAR */
    const uint32_t gmu_ttbr0 = kCbBase + kSmmuPage + 0x20;
    const uint64_t root = (uint64_t(reg(Win::Smmu, gmu_ttbr0 + 4)) << 32 | reg(Win::Smmu, gmu_ttbr0)) & gpu_smmu::kDescAddr;
    CHECK(root >= 0x880f00000ull && table_va(nullptr, root) != nullptr); /* the GMU bank walks our table */
    CHECK((reg(Win::Smmu, gmu_ttbr0 + 4) >> 16) == 1);                   /* ASID 1 */
    CHECK(logged("SID 0x5 -> SMR 3"));
    return true;
}

bool step3_no_free_stream_match() {
    const Env e = env();
    for (uint32_t i = 0; i < 16; ++i) reg(Win::Smmu, 0x800 + 4 * i) = 0x80000000u | i;
    const Outcome o = run(e, fw(), Request{3, true});
    CHECK(o.reached == 2 && o.err == kInval && logged("no free stream-match"));
    return true;
}

bool step4_gmu_boots_and_powers_gx() {
    const Env e = env();
    const Outcome o = run(e, fw(), Request{4, true});
    CHECK(o.reached == 4 && o.err == kOk);
    CHECK(reg(Win::Gmu, 0x3000) == 0xddccbbaau); /* ITCM block */
    const uint8_t *mem = translate(1, 0, 0x4000);
    CHECK(mem && mem[0] == 1 && mem[7] == 8);   /* memory block, reached through the GMU bank */
    CHECK(g.hfi_msgs == 5);                     /* perf, bandwidth, core start, feature, GX vote */
    CHECK(reg(Win::Gmu, gmu_off(0x1f985)) == 0x60008000u && reg(Win::Pdc, 0x4500) == 0x80000001u);
    CHECK(reg(Win::Gmu, gmu_off(0x23b07)) == 0); /* RSCC request released */
    CHECK(logged("GX on"));
    return true;
}

bool step4_cm3_timeout_is_bounded() {
    const Env e = env();
    g.cm3_boots = false;
    const Outcome o = run(e, fw(), Request{4, true});
    CHECK(o.reached == 3 && o.err == kTimeout && logged("CM3_FW_INIT_RESULT"));
    CHECK(g.hfi_msgs == 0 && g.delay <= 100000 + 20000 + 1000);
    return true;
}

bool step4_gx_off_stops() {
    const Env e = env();
    g.gx_powers = false;
    const Outcome o = run(e, fw(), Request{5, true});
    CHECK(o.reached == 3 && o.err == kIo && logged("still off"));
    return true;
}

bool step5_sqe_in_kernel_half() {
    const Env e = env();
    for (size_t i = 0; i < g_sqe.size(); ++i) g_sqe[i] = uint8_t(0x10 + i);
    const Outcome o = run(e, fw(), Request{5, true});
    CHECK(o.reached == 5 && o.err == kOk);
    const uint8_t *sqe = translate(0, 1, kSqeIova);
    CHECK(sqe && sqe[0] == 0x14 && sqe[3] == 0x17); /* the version word skipped */
    return true;
}

bool fw_place_parses() {
    uint8_t raw[32] = {};
    auto put = [&](int i, uint64_t v) {
        for (int k = 0; k < 8; ++k) raw[i * 8 + k] = uint8_t(v >> (8 * k));
    };
    put(0, 0x880f04000ull);
    put(1, 0x2000);
    put(2, 0x880f08000ull);
    put(3, 0x8000);
    FwPlace p{};
    CHECK(parse_fw_place(raw, p) && p.sqe_pa == 0x880f04000ull && p.sqe_size == 0x2000 &&
          p.gmu_pa == 0x880f08000ull && p.gmu_size == 0x8000);
    put(1, 0);
    CHECK(!parse_fw_place(raw, p)); /* empty SQE */
    put(1, 0x2000);
    put(2, ~0ull - 0x10);
    CHECK(!parse_fw_place(raw, p)); /* wraps */
    put(2, 0x880f08000ull);
    put(3, kMaxFirmware + 1);
    CHECK(!parse_fw_place(raw, p)); /* implausibly large */
    return true;
}

struct Scenario {
    const char *name;
    bool (*fn)();
};
/* ---- P3 on top of the bring-up: the service gets the spike's ring and runs a client's IB in its own table ---- */
Handoff g_h;
int svc_flush(void *, int bank) { return g_h.flush(g_h.ctx, bank); }
uint64_t *svc_alloc_table(void *, uint64_t *phys) {
    uint8_t *cpu = nullptr;
    return dma_alloc(nullptr, 4096, phys, &cpu) ? reinterpret_cast<uint64_t *>(cpu) : nullptr;
}
void svc_free_table(void *, uint64_t) {}
uint64_t svc_mem_alloc(void *, uint64_t bytes, bool) {
    uint64_t phys = 0;
    uint8_t *cpu = nullptr;
    return bytes <= 0xffffffffu && dma_alloc(nullptr, uint32_t(bytes), &phys, &cpu) ? phys : 0;
}
void svc_mem_free(void *, uint64_t) {}
uint64_t svc_mem_phys(void *, uint64_t cookie, uint64_t off) { return cookie + off; }
void *svc_obj_alloc(void *, size_t n) { return std::calloc(1, n); }
void svc_obj_free(void *, void *p, size_t) { std::free(p); }
uint64_t g_now_us;
uint64_t svc_now(void *) { return g_now_us; }
void svc_delay(void *, uint32_t us) { g_now_us += us; }
void svc_kick(void *, uint32_t wptr) { g_h.kick(g_h.ctx, wptr); }
int svc_set_ttbr0(void *, uint64_t table) { return g_h.set_ttbr0(g_h.ctx, table); }
uint64_t bank0_ttbr0() { return uint64_t(reg(Win::Smmu, kCbBase + 0x24)) << 32 | reg(Win::Smmu, kCbBase + 0x20); }

bool service_on_bringup() {
    const Env e = env();
    g_h = Handoff{};
    CHECK(run(e, fw(), Request{8, true}, &g_h).reached == 8 && g_h.ring == nullptr); /* not before step 9 */
    const Env e1 = env();
    CHECK(run(e1, fw(), Request{12, true}, &g_h).reached == 12 && g_h.ring == nullptr); /* nor after 10-12 */
    const Env e2 = env();
    const Outcome o = run(e2, fw(), Request{9, true}, &g_h);
    CHECK(o.reached == 9 && g_h.ring && g_h.fence && g_h.user_table == bank0_ttbr0());
    namespace aq = malum::a690queue;
    namespace svc = malum::a690svc;
    const gpu_smmu::Env smmu{nullptr, svc_alloc_table, svc_free_table, table_va, svc_flush, barrier};
    aq::Queue q(*g_h.ring, g_h.fence, g_h.fence_iova, g_h.info_iova, g_h.user_table,
                aq::Env{nullptr, svc_kick, svc_now, svc_delay, svc_set_ttbr0});
    svc::Service s(q, smmu, malum::a690vm::MemEnv{nullptr, svc_mem_alloc, svc_mem_free, svc_mem_phys},
                   svc::ObjEnv{nullptr, svc_obj_alloc, svc_obj_free});
    uint32_t c = 0, ib = 0, dst = 0;
    uint64_t ib_iova = 0, dst_iova = 0;
    CHECK(s.open(c) == svc::kOk);
    CHECK(s.gem_new(c, 0x1000, svc::kMsmBoGpuReadOnly, ib, ib_iova) == svc::kOk);
    CHECK(s.gem_new(c, 0x1000, 0, dst, dst_iova) == svc::kOk);
    malum::a690vm::BoInfo bi{};
    CHECK(s.gem_info(c, ib, bi) == svc::kOk);
    auto *words = reinterpret_cast<uint32_t *>(table_va(nullptr, bi.cookie)); /* the CPU view of the buffer */
    namespace ring = malum::gpu_ring;
    const uint32_t prog[] = {ring::pkt7(ring::CP_MEM_WRITE, 3), uint32_t(dst_iova), uint32_t(dst_iova >> 32),
                             0x600dcafe,
                             ring::pkt7(ring::CP_MEM_WRITE, 3), uint32_t(ib_iova), uint32_t(ib_iova >> 32),
                             0xbad0bad0}; /* the IB's own page is read-only: this one must fault */
    std::memcpy(words, prog, sizeof prog);
    const aq::IbRef r{ib, 8, 0};
    uint32_t fence = 0;
    CHECK(s.submit(c, aq::SubmitReq{&r, 1, &dst, 1}, fence) == svc::kOk);
    CHECK(s.poll(c, fence) == svc::kOk);
    CHECK(bank0_ttbr0() != g_h.user_table); /* the CPU switched to the client's table */
    CHECK(gpu_word(dst_iova) == 0x600dcafe);           /* through the client's TTBR0 */
    CHECK(words[0] == prog[0] && g.ib_write_faults == 1); /* the read-only IB stayed as it was */
    CHECK(gpu_ptr(dst_iova | gpu_smmu::kVaHalf) == nullptr); /* not in the kernel half */
    CHECK(s.close(c) == svc::kOk && s.zombies() == 0 && bank0_ttbr0() == g_h.user_table);
    s.shutdown();
    return true;
}

uint32_t valid_smrs() {
    uint32_t n = 0;
    for (uint32_t i = 0; i < 16; ++i) n += (reg(Win::Smmu, 0x800 + 4 * i) >> 31) & 1u;
    return n;
}

size_t event_at(const char *name) {
    for (size_t i = 0; i < g.events.size(); ++i)
        if (g.events[i] == name) return i;
    return SIZE_MAX;
}

/* A job that never finishes, the service's reset, the spike's recovery on the same memory: the lost fence
 * reports kIo, the next job runs. */
bool recovery_after_hang() {
    const Env e = env();
    reg(Win::Smmu, 0x800 + 4) = 0x80000000u | 0x7u; /* a firmware stream match at SMR 1: ours are 0, 2 and 3 */
    g_h = Handoff{};
    CHECK(run(e, fw(), Request{9, true}, &g_h).reached == 9 && g_h.recover);
    namespace aq = malum::a690queue;
    namespace svc = malum::a690svc;
    namespace ring = malum::gpu_ring;
    const gpu_smmu::Env smmu{nullptr, svc_alloc_table, svc_free_table, table_va, svc_flush, barrier};
    aq::Queue q(*g_h.ring, g_h.fence, g_h.fence_iova, g_h.info_iova, g_h.user_table,
                aq::Env{nullptr, svc_kick, svc_now, svc_delay, svc_set_ttbr0});
    svc::Service s(q, smmu, malum::a690vm::MemEnv{nullptr, svc_mem_alloc, svc_mem_free, svc_mem_phys},
                   svc::ObjEnv{nullptr, svc_obj_alloc, svc_obj_free});
    uint32_t c = 0, ib = 0, dst = 0, fence = 0;
    uint64_t ib_iova = 0, dst_iova = 0;
    CHECK(s.open(c) == svc::kOk && s.gem_new(c, 0x1000, svc::kMsmBoGpuReadOnly, ib, ib_iova) == svc::kOk);
    CHECK(s.gem_new(c, 0x1000, 0, dst, dst_iova) == svc::kOk);
    malum::a690vm::BoInfo bi{};
    CHECK(s.gem_info(c, ib, bi) == svc::kOk);
    auto *words = reinterpret_cast<uint32_t *>(table_va(nullptr, bi.cookie));
    const uint32_t prog[] = {ring::pkt7(ring::CP_MEM_WRITE, 3), uint32_t(dst_iova), uint32_t(dst_iova >> 32),
                             0x600dcafe};
    std::memcpy(words, prog, sizeof prog);
    const aq::IbRef r{ib, 4, 0};
    g.cp_runs = false; /* the CP stops: the job never finishes */
    CHECK(s.submit(c, aq::SubmitReq{&r, 1, &dst, 1}, fence) == svc::kOk && s.poll(c, fence) == svc::kAgain);
    s.hang();
    /* the report only reads, and no GPU register without GX (that access can stop the SoC) */
    const uint32_t writes = g.writes;
    g_h.report(g_h.ctx);
    CHECK(logged("[Q8B-GPU] hang: fence") && logged("CP_IB1_BASE") && logged("hang: SMMU bank 0"));
    CHECK(g.writes == writes);
    CHECK(s.may_reset());
    const size_t dmas = g.dma.size();
    const uint32_t smrs = valid_smrs();
    g.cp_runs = true;
    g.events.clear();
    const uint32_t keep = s.reset_begin();
    CHECK(keep == fence && g_h.recover(g_h.ctx, keep) == kOk);
    CHECK(g.dma.size() == dmas && smrs == 4 && valid_smrs() == 4); /* the same memory, the same stream matches */
    CHECK(reg(Win::Smmu, 0x800 + 4) == (0x80000000u | 0x7u));    /* the firmware's left alone */
    CHECK(*g_h.fence == keep && bank0_ttbr0() == g_h.user_table);
    /* the clock votes: one message each, also with the restarted GMU */
    const uint32_t msgs = g.hfi_msgs;
    CHECK(g_h.clock(g_h.ctx, true) == kOk && g_h.clock(g_h.ctx, false) == kOk && g.hfi_msgs == msgs + 2);
    /* R1: the reset line released after its 100 us, GX down and clamped before CX (gdsc.c: "GX be powered down
     * before the CX"), and undone once CX is back (a6xx_gmu_resume's gxpd get) */
    const char *order[] = {"sqe_halt",    "cm3_reset", "gbif_halt",   "sw_reset", "sw_reset_clear", "rsc_off",
                           "gx_collapse", "gx_clamp",  "cx_collapse", "cx_on",    "gx_unclamp"};
    for (size_t i = 0; i < sizeof order / sizeof order[0]; ++i)
        CHECK(event_at(order[i]) != SIZE_MAX && (i == 0 || event_at(order[i - 1]) < event_at(order[i])));
    CHECK(logged("[Q8B-GPU] recovery: GPU running again"));
    CHECK((reg(Win::Gpucc, 0x1508) & 1u) == 0 && (reg(Win::Gpucc, 0x100c) & 1u) == 0); /* GX free to power */
    s.reset_done();
    CHECK(s.poll(c, fence) == svc::kIo);
    CHECK(gpu_word(dst_iova) == 0); /* the lost job never wrote */
    uint32_t next = 0, d = 0, ib2 = 0, dst2 = 0;
    CHECK(s.submit(c, aq::SubmitReq{&r, 1, &dst, 1}, next) == svc::kIo); /* the culprit stays out */
    CHECK(s.open(d) == svc::kOk && s.gem_new(d, 0x1000, svc::kMsmBoGpuReadOnly, ib2, ib_iova) == svc::kOk);
    CHECK(s.gem_new(d, 0x1000, 0, dst2, dst_iova) == svc::kOk && s.gem_info(d, ib2, bi) == svc::kOk);
    const uint32_t prog2[] = {prog[0], uint32_t(dst_iova), uint32_t(dst_iova >> 32), 0x0bad600d};
    std::memcpy(table_va(nullptr, bi.cookie), prog2, sizeof prog2);
    const aq::IbRef r2{ib2, 4, 0};
    CHECK(s.submit(d, aq::SubmitReq{&r2, 1, &dst2, 1}, next) == svc::kOk && next == fence + 1);
    CHECK(s.poll(d, next) == svc::kOk && gpu_word(dst_iova) == 0x0bad600d); /* the GPU works again */
    CHECK(s.close(c) == svc::kOk && s.close(d) == svc::kOk);
    s.shutdown();
    return true;
}

/* With GX off the report leaves the GPU window alone. */
bool report_without_gx() {
    const Env e = env();
    g_h = Handoff{};
    CHECK(run(e, fw(), Request{9, true}, &g_h).reached == 9 && g_h.report);
    reg(Win::Gpucc, 0x100c) &= ~0x80000000u;
    g_h.report(g_h.ctx);
    CHECK(logged("[Q8B-GPU] hang: GX is off") && !logged("CP_IB1_BASE"));
    return true;
}

/* GX stays on despite its collapse request: logged, bounded, and the recovery goes on to the CX collapse. */
bool recovery_gx_stuck_on() {
    const Env e = env();
    g_h = Handoff{};
    CHECK(run(e, fw(), Request{9, true}, &g_h).reached == 9 && g_h.recover);
    g.gx_sticks = true;
    g.events.clear();
    const uint32_t before = g.delay;
    CHECK(g_h.recover(g_h.ctx, 7) == kOk);
    CHECK(logged("[Q8B-GPU] recovery: GX GDSC did not collapse"));
    CHECK(event_at("gx_clamp") == SIZE_MAX); /* no clamp on a powered GX */
    CHECK(event_at("cx_collapse") != SIZE_MAX && g.delay - before < 3000000);
    return true;
}

/* The GMU does not come back (the Q8B "GPU stays dead after a hang" report): the recovery says so, bounded. */
bool recovery_failure_is_reported() {
    const Env e = env();
    g_h = Handoff{};
    CHECK(run(e, fw(), Request{9, true}, &g_h).reached == 9 && g_h.recover);
    g.cm3_boots = false;
    const uint32_t before = g.delay;
    CHECK(g_h.recover(g_h.ctx, 7) == kTimeout);
    CHECK(logged("step 4 failed: CM3_FW_INIT_RESULT") && logged("[Q8B-GPU] recovery failed"));
    CHECK(g.delay - before < 3000000); /* every wait bounded */
    /* the GPU is stopped and CX may be off: no SMMU access any more (a TLB flush when a client frees memory,
     * a CPU table switch) */
    const uint32_t smmu_writes = g.smmu_writes;
    CHECK(g_h.flush(g_h.ctx, 0) == 0 && g_h.set_ttbr0(g_h.ctx, g_h.user_table) != 0);
    CHECK(g.smmu_writes == smmu_writes);
    return true;
}

/* Research R3, read-only on the GIC: the fence's IRQ makes INTID 332 pending while RBBM_INT_0_MASK lets
 * CACHE_FLUSH_TS through; nothing at the GIC is written, the mask is 0 again afterwards. */
bool irq_probe_finds_the_line() {
    const Env e = env();
    Request r{9, true};
    r.irq_probe = true;
    CHECK(run(e, fw(), r).reached == 9);
    CHECK(logged("irq probe: INTID 332 pending after the fence"));
    CHECK(logged("irq probe: newly pending INTID 332"));
    CHECK(logged("irq probe: after the clear INTID 332 pending 0"));
    CHECK(reg(Win::Gpu, 0x0038 * 4) == 0 && g.irq_mask_sets == 1 && g.gicd_writes == 0);
    return true;
}

/* Wired elsewhere than the Linux DT says: the ISPENDR scan names the line that went pending. */
bool irq_probe_names_another_line() {
    const Env e = env();
    g.gpu_intid = 333;
    Request r{11, true};
    r.irq_probe = true;
    CHECK(run(e, fw(), r).reached == 11);
    CHECK(logged("irq probe: INTID 332 not pending after the fence"));
    CHECK(logged("irq probe: newly pending INTID 333"));
    CHECK(reg(Win::Gpu, 0x0038 * 4) == 0 && g.gicd_writes == 0);
    return true;
}

/* Firmware left INTID 332 enabled: raising it would hand XNU an interrupt nobody handles. Nothing is raised. */
bool irq_probe_skips_an_enabled_line() {
    const Env e = env();
    reg(Win::Gicd, 0x100 + 332 / 32 * 4) = 1u << (332 % 32);
    Request r{9, true};
    r.irq_probe = true;
    CHECK(run(e, fw(), r).reached == 9);
    CHECK(logged("is enabled at the GIC"));
    CHECK(g.irq_mask_sets == 0 && g.gicd_writes == 0);
    return true;
}

/* Off without the boot-arg, and never on a GPU handed to the accelerator (its fence sequence is the service's). */
bool irq_probe_gated() {
    Env e = env();
    CHECK(run(e, fw(), Request{9, true}).reached == 9);
    CHECK(!logged("irq probe") && g.irq_mask_sets == 0);
    e = env();
    Handoff h{};
    Request r{9, true};
    r.irq_probe = true;
    CHECK(run(e, fw(), r, &h).reached == 9 && h.ring);
    CHECK(logged("irq probe skipped") && g.irq_mask_sets == 0);
    return true;
}

const Scenario kScenarios[] = {
    {"irq_probe_finds_the_line", irq_probe_finds_the_line},
    {"irq_probe_names_another_line", irq_probe_names_another_line},
    {"irq_probe_skips_an_enabled_line", irq_probe_skips_an_enabled_line},
    {"irq_probe_gated", irq_probe_gated},
    {"recovery_after_hang", recovery_after_hang},
    {"recovery_failure_is_reported", recovery_failure_is_reported},
    {"recovery_gx_stuck_on", recovery_gx_stuck_on},
    {"report_without_gx", report_without_gx},
    {"no_request_touches_nothing", no_request_touches_nothing},
    {"service_on_bringup", service_on_bringup},
    {"step_out_of_range", step_out_of_range},
    {"bad_firmware_stops_before_hardware", bad_firmware_stops_before_hardware},
    {"g11_reports_three_words", g11_reports_three_words},
    {"uncooled_stops_after_step1", uncooled_stops_after_step1},
    {"step2_powers_cx_and_clocks", step2_powers_cx_and_clocks},
    {"step2_timeout_is_named", step2_timeout_is_named},
    {"full_spike_reads_back_the_sentinel", full_spike_reads_back_the_sentinel},
    {"cp_hang_is_reported", cp_hang_is_reported},
    {"compute_shader_runs", compute_shader_runs},
    {"dropped_dispatch_is_caught", dropped_dispatch_is_caught},
    {"saxpy_runs", saxpy_runs},
    {"lost_constant_buffer_is_caught", lost_constant_buffer_is_caught},
    {"draw_fills_the_target", draw_fills_the_target},
    {"dropped_draw_is_caught", dropped_draw_is_caught},
    {"missing_ccu_flush_is_caught", missing_ccu_flush_is_caught},
    {"fence_without_value_fails", fence_without_value_fails},
    {"step3_smmu_banks_and_streams", step3_smmu_banks_and_streams},
    {"step3_no_free_stream_match", step3_no_free_stream_match},
    {"step4_gmu_boots_and_powers_gx", step4_gmu_boots_and_powers_gx},
    {"step4_cm3_timeout_is_bounded", step4_cm3_timeout_is_bounded},
    {"step4_gx_off_stops", step4_gx_off_stops},
    {"step5_sqe_in_kernel_half", step5_sqe_in_kernel_half},
    {"fw_place_parses", fw_place_parses},
};

} // namespace

std::vector<uint8_t> read_file(const char *path) {
    std::vector<uint8_t> v;
    if (FILE *f = std::fopen(path, "rb")) {
        for (int c; (c = std::fgetc(f)) != EOF;) v.push_back(uint8_t(c));
        std::fclose(f);
    }
    return v;
}

/* The real a660_sqe.fw / a660_gmu.bin (user inputs, never in the repository) through all ten steps. */
bool real_firmware(const char *sqe_path, const char *gmu_path) {
    const std::vector<uint8_t> sqe = read_file(sqe_path), gmu_img = read_file(gmu_path);
    CHECK(sqe.size() >= 8 && gmu_img.size() >= 16);
    const Env e = env();
    const Firmware f{sqe.data(), sqe.size(), gmu_img.data(), gmu_img.size()};
    malum::gmu::Block b[64];
    size_t n = 0;
    CHECK(malum::gmu::parse_image(gmu_img.data(), gmu_img.size(), b, 64, &n) == malum::gmu::kOk);
    for (size_t i = 0; i < n; ++i)
        if (b[i].dest == malum::gmu::Dest::Itcm && b[i].va == 0)
            g.itcm0 = uint32_t(gmu_img[b[i].payload]) | uint32_t(gmu_img[b[i].payload + 1]) << 8 |
                      uint32_t(gmu_img[b[i].payload + 2]) << 16 | uint32_t(gmu_img[b[i].payload + 3]) << 24;
    const Outcome o = run(e, f, Request{12, true});
    CHECK(o.reached == 12 && o.err == kOk);
    for (size_t i = 0; i < n; ++i) { /* every loadable block where the GMU will look for it */
        const malum::gmu::Block &blk = b[i];
        if (blk.dest == malum::gmu::Dest::Memory) {
            const uint8_t *m = translate(1, 0, blk.va);
            CHECK(m && std::memcmp(m, gmu_img.data() + blk.payload, blk.size) == 0);
        } else if (blk.dest == malum::gmu::Dest::Dtcm) {
            CHECK(reg(Win::Gmu, 0x7000 + (blk.va - malum::gmu::kDtcmBase)) ==
                  (uint32_t(gmu_img[blk.payload]) | uint32_t(gmu_img[blk.payload + 1]) << 8 |
                   uint32_t(gmu_img[blk.payload + 2]) << 16 | uint32_t(gmu_img[blk.payload + 3]) << 24));
        }
    }
    const uint8_t *s = translate(0, 1, kSqeIova);
    CHECK(s && std::memcmp(s, sqe.data() + 4, sqe.size() - 4) == 0);
    return true;
}

int main(int argc, char **argv) {
    if (argc == 3) {
        const bool ok = real_firmware(argv[1], argv[2]);
        std::printf("%s real_firmware\n", ok ? "PASS" : "FAIL");
        if (!ok)
            for (const auto &l : g.logs) std::printf("  log: %s", l.c_str());
        free_dma();
        return ok ? 0 : 1;
    }
    int fails = 0;
    for (const Scenario &s : kScenarios) {
        const bool ok = s.fn();
        std::printf("%s %s\n", ok ? "PASS" : "FAIL", s.name);
        if (!ok) {
            ++fails;
            for (const auto &l : g.logs) std::printf("  log: %s", l.c_str());
        }
    }
    free_dma();
    return fails ? 1 : 0;
}
