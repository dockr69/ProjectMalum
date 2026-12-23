/* Kernels: what air2nir.c leaves open until the dispatch is known. It reads those values from its parameter block
 * (MF_AIR_IB_PARAM_UBO), which has no buffer here: they become constants of the pipeline, or come from the dispatch. */
#include "air_vk.h"
#include "air2nir.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "util/format/u_format.h"

struct ctx {
    const struct air_vk_dispatch *d;
    uint32_t imageblock[2], threadgroup_offset[MF_AIR_MAX_TG_BUFFERS];
    const char *why;
};
/* [[threads_per_grid]] */
static nir_def *grid(const struct ctx *c, nir_builder *b) {
    const uint32_t *l = c->d->local;
    if (c->d->uneven) return nir_load_push_constant(b, 3, 32, nir_imm_int(b, 0), .base = 0, .range = 12);
    return nir_imul(b, nir_load_num_workgroups(b), nir_imm_ivec3(b, l[0], l[1], l[2]));
}
/* [[threads_per_threadgroup]]: smaller for the last group of a row of an uneven grid */
static nir_def *group_size(const struct ctx *c, nir_builder *b) {
    nir_def *size = nir_imm_ivec3(b, c->d->local[0], c->d->local[1], c->d->local[2]);
    if (!c->d->uneven) return size;
    return nir_umin(b, nir_isub(b, grid(c, b), nir_imul(b, nir_load_workgroup_id(b), size)), size);
}
static bool parameter(nir_builder *b, nir_intrinsic_instr *i, void *data) {
    struct ctx *c = data;
    b->cursor = nir_before_instr(&i->instr);
    if (i->intrinsic == nir_intrinsic_load_local_invocation_index) {
        /* Apple's GPUs number the threads of a smaller group by its own size. */
        if (!c->d->uneven || (c->d->local[1] == 1 && c->d->local[2] == 1)) return false;
        nir_def *id = nir_load_local_invocation_id(b), *size = group_size(c, b);
        nir_def *row =
            nir_iadd(b, nir_imul(b, nir_channel(b, id, 2), nir_channel(b, size, 1)), nir_channel(b, id, 1));
        nir_def_replace(&i->def,
                        nir_iadd(b, nir_imul(b, row, nir_channel(b, size, 0)), nir_channel(b, id, 0)));
        return true;
    }
    if (i->intrinsic != nir_intrinsic_load_ubo || !nir_src_is_const(i->src[0]) ||
        nir_src_as_uint(i->src[0]) != MF_AIR_IB_PARAM_UBO)
        return false;
    const uint32_t off = nir_src_is_const(i->src[1]) ? nir_src_as_uint(i->src[1]) : ~0u;
    const uint32_t tg = (off - MF_AIR_TG_PARAM_OFF) / 4;
    nir_def *v = NULL;
    if (off == MF_AIR_GRID_PARAM_OFF)
        v = grid(c, b);
    else if (off == MF_AIR_GROUP_PARAM_OFF)
        v = group_size(c, b);
    else if (off == MF_AIR_IB_PARAM_OFF)
        v = nir_imm_ivec2(b, c->imageblock[0], c->imageblock[1]);
    else if (off >= MF_AIR_TG_PARAM_OFF && off % 4 == 0 && tg < MF_AIR_MAX_TG_BUFFERS)
        v = nir_imm_int(b, c->threadgroup_offset[tg]);
    if (!v || i->def.bit_size != 32 || i->def.num_components > v->num_components) {
        c->why = "unknown compute parameter";
        return false;
    }
    nir_def_replace(&i->def, nir_trim_vector(b, v, i->def.num_components));
    return true;
}
static bool is_slice(const nir_intrinsic_instr *i) {
    return i->intrinsic == nir_intrinsic_image_store &&
           nir_intrinsic_image_dim(i) == GLSL_SAMPLER_DIM_SUBPASS;
}
/* A write of an imageblock slice to a texture, which air2nir.c leaves as one image_store with these sources:
 * slot; destination and size; the member's offset in a pixel; origin in the imageblock; mip level. One thread
 * executes it and copies pixel by pixel. */
static void copy_slice(const struct ctx *c, const struct mf_air_info *info, nir_intrinsic_instr *i) {
    nir_builder at = nir_builder_at(nir_before_instr(&i->instr)), *b = &at;
    const struct util_format_description *f = util_format_description(nir_intrinsic_format(i));
    const bool is_float = util_format_is_float(nir_intrinsic_format(i));
    const unsigned bits = f->channel[0].size, n = f->nr_channels;
    nir_def *ds = i->src[1].ssa, *origin = i->src[3].ssa;
    nir_def *ox = nir_channel(b, origin, 0), *oy = nir_channel(b, origin, 1);
    /* never beyond the imageblock */
    nir_def *w = nir_umin(b, nir_channel(b, ds, 2), nir_usub_sat(b, nir_imm_int(b, c->imageblock[0]), ox));
    nir_def *h = nir_umin(b, nir_channel(b, ds, 3), nir_usub_sat(b, nir_imm_int(b, c->imageblock[1]), oy));
    nir_def *total = nir_imul(b, w, h);
    nir_variable *v = nir_local_variable_create(b->impl, glsl_uint_type(), "pixel");
    nir_store_var(b, v, nir_imm_int(b, 0), 1);
    nir_push_loop(b);
    nir_def *p = nir_load_var(b, v);
    nir_break_if(b, nir_uge(b, p, total));
    nir_def *x = nir_umod(b, p, w), *y = nir_udiv(b, p, w);
    nir_def *pixel = nir_iadd(b, nir_imul_imm(b, nir_iadd(b, oy, y), c->imageblock[0]), nir_iadd(b, ox, x));
    nir_def *off = nir_iadd(b, nir_imul_imm(b, pixel, info->imageblock_pixel_bytes),
                            nir_iadd_imm(b, i->src[2].ssa, info->imageblock_shared_base));
    nir_def *t = nir_load_shared(b, n, bits, off, .align_mul = MIN2(4, n * bits / 8));
    t = is_float ? nir_f2f32(b, t) : nir_u2u32(b, t);
    nir_def *to = nir_vec4(b, nir_iadd(b, nir_channel(b, ds, 0), x), nir_iadd(b, nir_channel(b, ds, 1), y),
                           nir_imm_int(b, 0), nir_imm_int(b, 0));
    nir_image_store(b, i->src[0].ssa, to, nir_imm_int(b, 0), nir_pad_vec4(b, t), i->src[4].ssa,
                    .image_dim = GLSL_SAMPLER_DIM_2D,
                    .format = is_float ? PIPE_FORMAT_R32G32B32A32_FLOAT : PIPE_FORMAT_R32G32B32A32_UINT,
                    .src_type = is_float ? nir_type_float32 : nir_type_uint32);
    nir_store_var(b, v, nir_iadd_imm(b, p, 1), 1);
    nir_pop_loop(b, NULL);
    nir_instr_remove(&i->instr);
}
static bool copy_slices(nir_shader *s, struct ctx *c, const struct mf_air_info *info) {
    nir_intrinsic_instr *slice[32];
    unsigned n = 0;
    nir_foreach_block(block, nir_shader_get_entrypoint(s)) nir_foreach_instr(in, block) {
        if (in->type != nir_instr_type_intrinsic || !is_slice(nir_instr_as_intrinsic(in))) continue;
        if (n == ARRAY_SIZE(slice)) {
            c->why = "too many imageblock slice writes";
            return false;
        }
        slice[n++] = nir_instr_as_intrinsic(in);
    }
    for (unsigned k = 0; k < n; k++)
        copy_slice(c, info, slice[k]);
    return nir_progress(n > 0, nir_shader_get_entrypoint(s), nir_metadata_none);
}
enum { WRITES = 1, SWAPS = 2, WAITS = 4 };
static unsigned effect(const nir_intrinsic_instr *i) {
    switch (i->intrinsic) {
    case nir_intrinsic_store_ssbo:
    case nir_intrinsic_store_shared:
    case nir_intrinsic_image_store:
    case nir_intrinsic_ssbo_atomic:
    case nir_intrinsic_shared_atomic:
        return WRITES;
    case nir_intrinsic_ssbo_atomic_swap:
    case nir_intrinsic_shared_atomic_swap:
        return SWAPS;
    case nir_intrinsic_barrier:
        return nir_intrinsic_execution_scope(i) != SCOPE_NONE ? WAITS : 0;
    default:
        return 0;
    }
}
static bool write_inside(nir_builder *b, nir_intrinsic_instr *i, nir_def *inside) {
    b->cursor = nir_before_instr(&i->instr);
    nir_def *other = nir_intrinsic_infos[i->intrinsic].has_dest ? nir_imm_zero(b, 1, i->def.bit_size) : NULL;
    nir_push_if(b, inside);
    nir_instr_move(b->cursor, &i->instr);
    b->cursor = nir_after_instr(&i->instr);
    nir_pop_if(b, NULL);
    if (other) {
        nir_def *phi = nir_if_phi(b, &i->def, other);
        nir_def_rewrite_uses_after(&i->def, phi);
    }
    return true;
}
/* Vulkan starts whole threadgroups only: threads past an uneven grid must not do anything. If the kernel has
 * barriers they still run, because everybody has to arrive there, but write nothing. */
static bool stay_in_grid(nir_shader *s, struct ctx *c) {
    nir_function_impl *impl = nir_shader_get_entrypoint(s);
    unsigned all = 0, n = 0;
    nir_foreach_block(block, impl) nir_foreach_instr(in, block) if (in->type == nir_instr_type_intrinsic) {
        const unsigned e = effect(nir_instr_as_intrinsic(in));
        all |= e;
        n += e == WRITES;
    }
    if ((all & (WAITS | SWAPS)) == (WAITS | SWAPS)) {
        c->why = "uneven grid for a kernel with barriers and compare-and-swap";
        return false;
    }
    nir_builder b;
    if (!(all & WAITS)) {
        nir_cf_list body;
        nir_cf_extract(&body, nir_before_impl(impl), nir_after_impl(impl));
        b = nir_builder_at(nir_before_impl(impl));
        nir_push_if(&b, nir_ball(&b, nir_ult(&b, nir_load_global_invocation_id(&b, 32), grid(c, &b))));
        nir_cf_reinsert(&body, b.cursor);
        nir_pop_if(&b, NULL);
    } else {
        nir_intrinsic_instr **w = ralloc_array(NULL, nir_intrinsic_instr *, n);
        unsigned k = 0;
        nir_foreach_block(block, impl)
            nir_foreach_instr(in, block) if (in->type == nir_instr_type_intrinsic &&
                                             effect(nir_instr_as_intrinsic(in)) == WRITES) w[k++] =
                nir_instr_as_intrinsic(in);
        b = nir_builder_at(nir_before_impl(impl));
        nir_def *inside = nir_ball(&b, nir_ult(&b, nir_load_global_invocation_id(&b, 32), grid(c, &b)));
        for (k = 0; k < n; k++)
            write_inside(&b, w[k], inside);
        ralloc_free(w);
    }
    return nir_progress(true, impl, nir_metadata_none);
}
/* More than any GPU has: keeps the sums below in 32 bits. The caller compares with what its GPU has. */
enum { SHARED_MAX = 1 << 20 };
bool air_vk_lower_compute(nir_shader *s, const struct mf_air_info *info, const struct air_vk_dispatch *d,
                          const char **why) {
    struct ctx c = {.d = d};
    NIR_PASS(_, s, nir_lower_returns);
    /* An imageblock is as large as asked for, but holds every slice of constant size. */
    c.imageblock[0] = MAX2(d->imageblock[0] ? d->imageblock[0] : d->local[0], info->imageblock_min_w);
    c.imageblock[1] = MAX2(d->imageblock[1] ? d->imageblock[1] : d->local[1], info->imageblock_min_h);
    uint64_t shared = s->info.shared_size;
    if (info->imageblock_pixel_bytes) {
        if (c.imageblock[0] > 1024 || c.imageblock[1] > 1024) {
            *why = "an imageblock wider or higher than 1024 pixels";
            return false;
        }
        shared = info->imageblock_shared_base +
                 (uint64_t)c.imageblock[0] * c.imageblock[1] * info->imageblock_pixel_bytes;
    }
    /* Threadgroup buffers follow the kernel's own threadgroup memory. */
    for (unsigned n = 0; n < MF_AIR_MAX_TG_BUFFERS; n++) {
        if (!(info->tg_buffer_mask >> n & 1)) continue;
        const uint32_t size = MAX2(d->threadgroup_length[n], info->tg_buffer_size[n]);
        if (!size) {
            *why = "threadgroup buffer without a length";
            return false;
        }
        shared = align64(shared, 16);
        c.threadgroup_offset[n] = (uint32_t)shared; /* not used if it does not fit */
        shared += size;
        s->info.shared_memory_explicit_layout = true;
    }
    if (shared > SHARED_MAX) {
        *why = "too much threadgroup memory";
        return false;
    }
    s->info.shared_size = (uint32_t)shared;
    for (int k = 0; k < 3; k++)
        s->info.workgroup_size[k] = d->local[k];
    s->info.workgroup_size_variable = false;
    NIR_PASS(_, s, nir_opt_constant_folding);
    NIR_PASS(_, s, nir_shader_intrinsics_pass, parameter, nir_metadata_control_flow, &c);
    if (!c.why) NIR_PASS(_, s, copy_slices, &c, info);
    if (!c.why && d->uneven) NIR_PASS(_, s, stay_in_grid, &c);
    /* Pixels without a thread are 0 in Metal's imageblock, and a slice may contain them. */
    const bool more = c.imageblock[0] > d->local[0] || c.imageblock[1] > d->local[1];
    if (!c.why && (d->uneven || more) && info->imageblock_pixel_bytes) {
        s->info.shared_size = align(s->info.shared_size, 16);
        NIR_PASS(_, s, nir_zero_initialize_shared_memory, s->info.shared_size, 16);
    }
    if (!c.why) NIR_PASS(_, s, nir_lower_vars_to_ssa);
    nir_validate_shader(s, "air_vk_lower_compute");
    *why = c.why;
    return !c.why;
}
