#pragma once
/* Adreno A690 backend: translated NIR -> Mesa ir3 (Freedreno) -> A6xx ISA, offline.
 * Design: docs/superpowers/specs/2026-12-20-q8b-air-ir3-offline-compiler-design.md. Host-only: nothing here
 * is proven on an A690 until the GPU command path runs on the board. */

#include "air2v3d/air2v3d.h"
#include "air_to_nir.hpp"

#include <cstdint>
#include <string>
#include <vector>

struct ir3_compiler;
struct nir_shader_compiler_options;

namespace air2v3d {

struct Ir3Io {
    uint8_t slot = 0;     /* VERT_ATTRIB_* (VS in), VARYING_SLOT_* (FS in, VS out), FRAG_RESULT_* (FS out) */
    uint8_t regid = 0;    /* ir3 register id: (reg << 2) | component; 0xfc = unused */
    uint8_t compmask = 0; /* inputs only */
    uint8_t inloc = 0;    /* FS inputs: varying location (bary.f offset) */
    bool sysval = false, bary = false, flat = false, half = false;
};

struct Ir3ConstAlloc {
    uint32_t type = 0, offset_vec4 = 0, size_vec4 = 0;
};

struct Ir3UboRange {
    uint32_t block = 0;      /* UBO index (Metal constant buffer slot) */
    uint32_t offset = 0;     /* where the range lands in the const file, in bytes */
    uint32_t start = 0, end = 0; /* byte range of the UBO that is pushed */
};

struct Ir3Stats {
    uint32_t instrs = 0, preamble_instrs = 0, nops = 0, movs = 0, covs = 0, loops = 0;
    uint32_t ss = 0, sy = 0, sstall = 0, systall = 0;
    int32_t max_waves = 0;
};

/* Everything a command-stream emitter needs to run one compiled shader (design §Output). */
struct Ir3Program {
    Air2V3DStage stage = AIR2V3D_STAGE_AUTO;
    std::string entry_name;
    std::vector<uint32_t> bin; /* upload unit: A6xx ISA (two dwords per instruction), then constant data */
    uint32_t constant_data_offset = 0; /* bytes: instructions end here when there is constant data */
    uint32_t instrlen = 0;     /* in instruction groups (16 instructions on a6xx) */
    uint32_t constlen = 0;     /* vec4 */
    uint32_t branchstack = 0;
    int32_t max_reg = -1, max_half_reg = -1;
    bool double_threadsize = false, mergedregs = false;
    uint32_t pvtmem_size = 0, shared_size = 0;
    uint32_t local_size[3] = {0, 0, 0};
    uint32_t num_ubos = 0;
    std::vector<Ir3ConstAlloc> const_allocs; /* non-empty allocations by ir3_const_alloc_type */
    std::vector<Ir3UboRange> ubo_ranges;     /* UBO ranges ir3 pushed into the const file */
    uint32_t immediates_offset_vec4 = 0;     /* immediates start here (ir3_emit_immediates) */
    std::vector<uint32_t> immediates;
    std::vector<uint8_t> constant_data;      /* NIR constant data (also at bin + constant_data_offset) */
    std::vector<Ir3Io> inputs, outputs;
    std::vector<Air2V3DBinding> bindings;    /* Metal binding -> ir3 slot (UBO/SSBO/texture/sampler index) */
    Ir3Stats stats;
    std::string disassembly;
    std::string nir_text;
};

class Ir3Backend {
  public:
    Ir3Backend(); /* FD690: gpu_id 690, chip_id 0xffff06090000 (Mesa freedreno_devices.py) */
    ~Ir3Backend();

    Ir3Backend(const Ir3Backend &) = delete;
    Ir3Backend &operator=(const Ir3Backend &) = delete;

    bool valid() const { return compiler_ != nullptr; }
    const nir_shader_compiler_options *nir_options() const;

    /* Takes the translated NIR (translated.shader is consumed). */
    Air2V3DStatus compile(const AirEntryPoint &entry, TranslatedNir &translated, const Air2V3DCompileOptions &opts,
                          Ir3Program &out, std::string &error_out);

  private:
    ir3_compiler *compiler_ = nullptr;
};

} // namespace air2v3d
