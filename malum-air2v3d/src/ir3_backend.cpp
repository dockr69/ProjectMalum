/* Adreno A690 backend (see ir3_backend.hpp). The NIR -> ir3 sequence follows Mesa's Gallium freedreno
 * driver (ir3_gallium.c: ir3_screen_finalize_nir, ir3_shader_state_create_from_nir), MIT. */
#include "ir3_backend.hpp"

#include <cstdlib>
#include <cstring>

/* Mesa's headers carry their own extern "C" guards and C++ templates (Turnip is C++). */
#include "compiler/nir/nir.h"
#include "freedreno/common/freedreno_dev_info.h"
#include "ir3/ir3_compiler.h"
#include "ir3/ir3_nir.h"
#include "ir3/ir3_shader.h"
#include "util/ralloc.h"

namespace air2v3d {

namespace {

mesa_shader_stage stage_of(Air2V3DStage s) {
    switch (s) {
    case AIR2V3D_STAGE_VERTEX:
        return MESA_SHADER_VERTEX;
    case AIR2V3D_STAGE_FRAGMENT:
        return MESA_SHADER_FRAGMENT;
    default:
        return MESA_SHADER_COMPUTE;
    }
}

void collect(ir3_shader_variant *v, Ir3Program &out) {
    const ir3_info &info = v->info;
    out.bin.assign(v->bin, v->bin + info.sizedwords);
    out.constant_data_offset = v->constant_data_size ? info.constant_data_offset : info.sizedwords * 4u;
    out.instrlen = v->instrlen;
    out.constlen = v->constlen;
    out.branchstack = v->branchstack;
    out.max_reg = info.max_reg;
    out.max_half_reg = info.max_half_reg;
    out.double_threadsize = info.double_threadsize;
    out.mergedregs = v->mergedregs;
    out.pvtmem_size = v->pvtmem_size;
    out.shared_size = v->shared_size;
    for (int i = 0; i < 3; ++i) out.local_size[i] = v->local_size[i];

    const struct ir3_const_state *cs = ir3_const_state(v);
    out.num_ubos = cs->num_ubos;
    for (uint32_t t = 0; t < IR3_CONST_ALLOC_MAX; ++t) {
        const ir3_const_allocation &a = cs->allocs.consts[t];
        if (a.size_vec4) out.const_allocs.push_back({t, a.offset_vec4, a.size_vec4});
    }
    for (uint32_t i = 0; i < cs->ubo_state.num_enabled; ++i) {
        const ir3_ubo_range &r = cs->ubo_state.range[i];
        out.ubo_ranges.push_back({r.ubo.block, r.offset, r.start, r.end});
    }
    out.immediates_offset_vec4 = cs->allocs.max_const_offset_vec4;
    out.immediates.assign(v->imm_state.values, v->imm_state.values + v->imm_state.count);
    if (v->constant_data_size) {
        const auto *p = static_cast<const uint8_t *>(v->constant_data);
        out.constant_data.assign(p, p + v->constant_data_size);
    }

    for (unsigned i = 0; i < v->inputs_count; ++i) {
        const auto &in = v->inputs[i];
        Ir3Io io;
        io.slot = in.slot;
        io.regid = in.regid;
        io.compmask = in.compmask;
        io.inloc = in.inloc;
        io.sysval = in.sysval;
        io.bary = in.bary;
        io.flat = in.flat;
        io.half = in.half;
        out.inputs.push_back(io);
    }
    for (unsigned i = 0; i < v->outputs_count; ++i) {
        Ir3Io io;
        io.slot = v->outputs[i].slot;
        io.regid = v->outputs[i].regid;
        io.half = v->outputs[i].half;
        out.outputs.push_back(io);
    }

    out.stats.instrs = info.instrs_count;
    out.stats.preamble_instrs = info.preamble_instrs_count;
    out.stats.nops = info.nops_count;
    out.stats.movs = info.mov_count;
    out.stats.covs = info.cov_count;
    out.stats.loops = info.loops;
    out.stats.ss = info.ss;
    out.stats.sy = info.sy;
    out.stats.sstall = info.sstall;
    out.stats.systall = info.systall;
    out.stats.max_waves = info.max_waves;
}

} // namespace

Ir3Backend::Ir3Backend() {
    static const fd_dev_id kFd690 = {690, 0xffff06090000ull};
    const struct fd_dev_info *info = fd_dev_info_raw(&kFd690);
    if (!info) return;
    ir3_compiler_options opts{};
    opts.disable_cache = true; /* offline tool: the output files are the cache */
    opts.bindless_fb_read_descriptor = -1;
    opts.bindless_fb_read_slot = -1;
    compiler_ = ir3_compiler_create(nullptr, &kFd690, info, &opts); /* fd_device is stored, never used */
}

Ir3Backend::~Ir3Backend() {
    if (compiler_) ir3_compiler_destroy(compiler_);
}

const nir_shader_compiler_options *Ir3Backend::nir_options() const {
    return compiler_ ? ir3_get_compiler_options(compiler_) : nullptr;
}

Air2V3DStatus Ir3Backend::compile(const AirEntryPoint &entry, TranslatedNir &translated,
                                  const Air2V3DCompileOptions &opts, Ir3Program &out, std::string &error_out) {
    if (!compiler_ || !translated.shader) {
        error_out = "ir3 backend or translated NIR shader is null";
        return AIR2V3D_ERR_INVALID_ARG;
    }
    nir_shader *nir = translated.shader;
    translated.shader = nullptr;
    if (nir->info.stage != stage_of(entry.stage)) {
        ralloc_free(nir);
        error_out = "translated NIR stage does not match the entry point";
        return AIR2V3D_ERR_INVALID_ARG;
    }

    /* The frontend emits pre-SSA NIR with explicit load_ubo/load_ssbo/tex indices (Metal slot = ir3 slot,
     * the Gallium non-bindless model) and in/out variables with VERT_ATTRIB / VARYING_SLOT / FRAG_RESULT
     * locations; only the variables still need lowering. */
    NIR_PASS(_, nir, nir_lower_vars_to_ssa);
    NIR_PASS(_, nir, nir_lower_system_values);
    /* global_invocation_id and friends: ir3 reads only workgroup_id, local_invocation_id and the workgroup size
     * (as Gallium's frontends do before handing NIR to the driver) */
    if (nir->info.stage == MESA_SHADER_COMPUTE) NIR_PASS(_, nir, nir_lower_compute_system_values, nullptr);
    ir3_nir_lower_io_vars_to_temporaries(nir);
    nir_assign_io_var_locations(nir, nir_var_shader_in);
    nir_assign_io_var_locations(nir, nir_var_shader_out);
    ir3_nir_lower_io(nir);
    nir_shader_gather_info(nir, nir_shader_get_entrypoint(nir));
    const ir3_shader_nir_options nir_opts{};
    ir3_finalize_nir(compiler_, &nir_opts, nir);

    if (opts.emit_nir_text) {
        char *txt = nir_shader_as_str(nir, nullptr);
        if (txt) {
            out.nir_text = txt;
            ralloc_free(txt);
        }
    }

    ir3_shader_options sopts{};
    sopts.api_wavesize = IR3_SINGLE_OR_DOUBLE;
    sopts.real_wavesize = IR3_SINGLE_OR_DOUBLE;
    ir3_shader *shader = ir3_shader_from_nir(compiler_, nir, &sopts); /* takes the NIR */
    const ir3_shader_key key{};
    /* write_disasm: ir3 prints while the variant's IR is alive (ir3_shader_disasm needs it, and assembly
     * frees it) */
    ir3_shader_variant *v = ir3_shader_get_variant(shader, &key, false, opts.emit_disassembly, nullptr, nullptr);
    if (!v || !v->bin || v->info.sizedwords == 0) {
        ir3_shader_destroy(shader);
        error_out = "Mesa ir3 failed to compile entry '" + entry.name + "' for FD690";
        return AIR2V3D_ERR_V3D_COMPILE; /* the public ABI's backend-failure status */
    }

    out.stage = entry.stage;
    out.entry_name = entry.name;
    collect(v, out);
    out.bindings = translated.bindings;
    if (opts.emit_disassembly && v->disasm_info.disasm) out.disassembly = v->disasm_info.disasm;
    ir3_shader_destroy(shader);
    return AIR2V3D_OK;
}

} // namespace air2v3d
