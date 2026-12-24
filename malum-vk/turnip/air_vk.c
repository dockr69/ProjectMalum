#include "air_vk.h"
#include <string.h>
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "compiler/nir/nir_format_convert.h"

#define UNIFORM_RANGE 65536 /* Turnip's maxUniformBufferRange */

struct ctx {
    uint32_t set, samples, storage;
    uint32_t levels; /* image slots written at a mip level that is not constantly 0 */
    struct air_vk_layout *out;
};
static bool take(struct ctx *c, unsigned base, unsigned slot, unsigned count, VkDescriptorType t) {
    if (slot >= count) {
        c->out->unsupported = "resource slot out of range";
        return false;
    }
    c->out->used[base + slot] = base == AIR_VK_IMAGE && c->levels >> slot & 1 ? AIR_VK_LEVELS : 1;
    c->out->type[base + slot] = t;
    return true;
}
static bool buffer(struct ctx *c, nir_builder *b, nir_src *src, unsigned base, VkDescriptorType t) {
    if (!nir_src_is_const(*src)) {
        c->out->unsupported = "buffer slot not constant";
        return false;
    }
    const unsigned slot = nir_src_as_uint(*src);
    if (!take(c, base, slot, 32, t)) return false;
    nir_def *i = nir_vulkan_resource_index(b, 3, 32, nir_imm_int(b, 0), .desc_set = c->set,
                                           .binding = base + slot, .desc_type = t);
    nir_src_rewrite(src, nir_trim_vector(b, nir_load_vulkan_descriptor(b, 3, 32, i, .desc_type = t), 2));
    return true;
}
static nir_def *resource(struct ctx *c, nir_builder *b, unsigned binding, const struct glsl_type *ty,
                         nir_variable_mode mode, uint32_t index) {
    /* One slot can be read as different types (a depth texture sampled plainly): a variable for each. */
    nir_foreach_variable_with_modes(v, b->shader, mode) {
        if (v->data.binding == binding && v->type == ty) return &nir_build_deref_var(b, v)->def;
    }
    nir_variable *v = nir_variable_create(b->shader, mode, ty, "res");
    v->data.descriptor_set = c->set;
    v->data.binding = binding;
    v->data.index = index;
    return &nir_build_deref_var(b, v)->def;
}
static bool image(struct ctx *c, nir_builder *b, nir_intrinsic_instr *i, nir_intrinsic_op op, nir_alu_type t,
                  unsigned level) {
    if (nir_intrinsic_image_dim(i) == GLSL_SAMPLER_DIM_SUBPASS) {
        c->out->unsupported = "imageblock slice: air_vk_lower_compute comes first";
        return false;
    }
    if (!nir_src_is_const(i->src[0])) {
        c->out->unsupported = "image slot not constant";
        return false;
    }
    const unsigned slot = nir_src_as_uint(i->src[0]);
    if (!take(c, AIR_VK_IMAGE, slot, 32, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)) return false;
    const struct glsl_type *ty = glsl_image_type(nir_intrinsic_image_dim(i), nir_intrinsic_image_array(i),
                                                 nir_get_glsl_base_type_for_nir_type(t));
    /* A Vulkan image descriptor is one mip level. */
    const bool levels = c->levels >> slot & 1;
    nir_def *d = resource(c, b, AIR_VK_IMAGE + slot, levels ? glsl_array_type(ty, AIR_VK_LEVELS, 0) : ty,
                          nir_var_image, 0);
    if (levels) {
        nir_def *n = nir_umin_imm(b, i->src[level].ssa, AIR_VK_LEVELS - 1);
        d = &nir_build_deref_array(b, nir_instr_as_deref(nir_def_instr(d)), n)->def;
        nir_src_rewrite(&i->src[level], nir_imm_int(b, 0));
    }
    /* The two intrinsics keep the type at different places; without one ir3 writes floats as integers. */
    i->intrinsic = op;
    if (op == nir_intrinsic_image_deref_store)
        nir_intrinsic_set_src_type(i, t);
    else
        nir_intrinsic_set_dest_type(i, t);
    nir_src_rewrite(&i->src[0], d);
    return true;
}
/* Vulkan ends a uniform buffer at 64 KiB, Metal does not: what may be read beyond that is a storage buffer.
 * Also finds the images that need a descriptor per mip level, and SIMD-group functions. */
static bool survey(nir_builder *b, nir_intrinsic_instr *i, void *data) {
    struct ctx *c = data;
    if (b->shader->info.stage == MESA_SHADER_COMPUTE) {
        const char *n = nir_intrinsic_infos[i->intrinsic].name;
        if (strstr(n, "subgroup") || strstr(n, "shuffle") || strstr(n, "ballot") || strstr(n, "vote") ||
            strstr(n, "elect") || strstr(n, "read_invocation") || strstr(n, "read_first_invocation"))
            c->out->simd = 16; /* air2nir.c lowers them to 16 lanes, the V3D's */
    }
    if (i->intrinsic == nir_intrinsic_image_store && nir_src_is_const(i->src[0]) &&
        nir_src_as_uint(i->src[0]) < 32 && !(nir_src_is_const(i->src[4]) && !nir_src_as_uint(i->src[4])))
        c->levels |= 1u << nir_src_as_uint(i->src[0]);
    if (i->intrinsic != nir_intrinsic_load_ubo || !nir_src_is_const(i->src[0])) return false;
    const uint64_t slot = nir_src_as_uint(i->src[0]), size = i->def.num_components * i->def.bit_size / 8;
    if (slot < 32 && (!nir_src_is_const(i->src[1]) || nir_src_as_uint(i->src[1]) + size > UNIFORM_RANGE))
        c->storage |= 1u << slot;
    return false;
}
static bool intrinsic(struct ctx *c, nir_builder *b, nir_intrinsic_instr *i) {
    switch (i->intrinsic) {
    case nir_intrinsic_load_deref: {
        /* [[position]] of a fragment function: an input on V3D, a system value here */
        const nir_variable *v = nir_intrinsic_get_var(i, 0);
        if (b->shader->info.stage != MESA_SHADER_FRAGMENT || !v || v->data.mode != nir_var_shader_in)
            return false;
        if (v->data.location == VARYING_SLOT_PNTC && i->def.num_components == 2) {
            /* air2nir.c turns y round, which grows the other way on V3D: so it gets what it expects */
            b->cursor = nir_after_instr(&i->instr);
            nir_def *p =
                nir_vec2(b, nir_channel(b, &i->def, 0), nir_fsub_imm(b, 1.0, nir_channel(b, &i->def, 1)));
            nir_def_rewrite_uses_after(&i->def, p);
            return true;
        }
        if (v->data.location != VARYING_SLOT_POS) return false;
        nir_def_replace(&i->def, nir_trim_vector(b, nir_load_frag_coord(b), i->def.num_components));
        return true;
    }
    case nir_intrinsic_load_ubo:
        if (b->shader->info.stage == MESA_SHADER_COMPUTE && nir_src_is_const(i->src[0]) &&
            nir_src_as_uint(i->src[0]) == 31) {
            c->out->unsupported = "compute parameter: air_vk_lower_compute comes first";
            return false;
        }
        if (nir_src_is_const(i->src[0]) && nir_src_as_uint(i->src[0]) < 32 &&
            c->storage >> nir_src_as_uint(i->src[0]) & 1) {
            if (!buffer(c, b, &i->src[0], AIR_VK_UBO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)) return false;
            nir_def *v = nir_load_ssbo(b, i->def.num_components, i->def.bit_size, i->src[0].ssa,
                                       i->src[1].ssa, .access = ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER,
                                       .align_mul = nir_intrinsic_align_mul(i),
                                       .align_offset = nir_intrinsic_align_offset(i));
            nir_def_replace(&i->def, v);
            return true;
        }
        return buffer(c, b, &i->src[0], AIR_VK_UBO, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    case nir_intrinsic_store_ssbo:
        return buffer(c, b, &i->src[1], AIR_VK_SSBO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    case nir_intrinsic_load_ssbo:
    case nir_intrinsic_get_ssbo_size:
    case nir_intrinsic_ssbo_atomic:
    case nir_intrinsic_ssbo_atomic_swap:
        return buffer(c, b, &i->src[0], AIR_VK_SSBO, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    case nir_intrinsic_image_store:
        return image(c, b, i, nir_intrinsic_image_deref_store, nir_intrinsic_src_type(i), 4);
    case nir_intrinsic_image_load:
        return image(c, b, i, nir_intrinsic_image_deref_load, nir_intrinsic_dest_type(i), 3);
    case nir_intrinsic_load_instance_id: {
        /* NIR's counts from 0, and air2nir.c adds the base; the Adreno's register has it already */
        if (!b->shader->options->instance_id_includes_base_index) return false;
        b->cursor = nir_after_instr(&i->instr);
        nir_def *v = nir_isub(b, &i->def, nir_load_base_instance(b));
        nir_def_rewrite_uses_after(&i->def, v);
        return true;
    }
    case nir_intrinsic_load_rasterization_samples_amd:
        nir_def_replace(&i->def, nir_imm_intN_t(b, c->samples, i->def.bit_size));
        return true;
    case nir_intrinsic_load_tlb_color_brcm: {
        /* A [[color(n)]] input. Turnip reads it from tile memory when the pass uses local read. */
        const unsigned rt = nir_src_as_uint(i->src[0]);
        if (!take(c, AIR_VK_COLOR, rt, 8, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT)) return false;
        c->out->color_reads |= 1u << rt;
        const enum glsl_sampler_dim dim =
            c->samples > 1 ? GLSL_SAMPLER_DIM_SUBPASS_MS : GLSL_SAMPLER_DIM_SUBPASS;
        nir_def *d = resource(c, b, AIR_VK_COLOR + rt, glsl_image_type(dim, false, GLSL_TYPE_FLOAT),
                              nir_var_image, rt);
        nir_def *sample = c->samples > 1 ? nir_load_sample_id(b) : nir_imm_int(b, 0);
        nir_def *v = nir_image_deref_input_attachment_load(
            b, 4, 32, d, nir_imm_ivec2(b, 0, 0), sample, nir_imm_int(b, 0), .image_dim = dim,
            .dest_type = nir_type_float32, .base = rt, .range = 1);
        nir_def_replace(&i->def, nir_channel(b, v, nir_intrinsic_component(i)));
        return true;
    }
    default:
        return false;
    }
}
static bool lower(nir_builder *b, nir_instr *in, void *data) {
    struct ctx *c = data;
    b->cursor = nir_before_instr(in);
    if (in->type == nir_instr_type_intrinsic) return intrinsic(c, b, nir_instr_as_intrinsic(in));
    if (in->type != nir_instr_type_tex) return false;
    nir_tex_instr *t = nir_instr_as_tex(in);
    if (nir_tex_instr_src_index(t, nir_tex_src_texture_deref) >= 0) return false;
    if (!take(c, AIR_VK_TEXTURE, t->texture_index, 32, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)) return false;
    const enum glsl_base_type base =
        nir_get_glsl_base_type_for_nir_type(nir_alu_type_get_base_type(t->dest_type) | 32);
    nir_tex_instr_add_src(t, nir_tex_src_texture_deref,
                          resource(c, b, AIR_VK_TEXTURE + t->texture_index,
                                   glsl_texture_type(t->sampler_dim, t->is_array, base), nir_var_uniform, 0));
    if (nir_tex_instr_need_sampler(t)) {
        const unsigned kind = t->is_shadow ? AIR_VK_SHADOW : AIR_VK_SAMPLER;
        if (!take(c, kind, t->sampler_index, 32, VK_DESCRIPTOR_TYPE_SAMPLER)) return false;
        nir_tex_instr_add_src(
            t, nir_tex_src_sampler_deref,
            resource(c, b, kind + t->sampler_index, glsl_bare_sampler_type(), nir_var_uniform, 0));
    }
    t->texture_index = t->sampler_index = 0;
    return true;
}
static bool encode_srgb(nir_builder *b, nir_intrinsic_instr *i, void *slots) {
    if (i->intrinsic != nir_intrinsic_image_store || !nir_src_is_const(i->src[0])) return false;
    const uint64_t slot = nir_src_as_uint(i->src[0]);
    if (slot > 31 || !(*(const uint32_t *)slots >> slot & 1)) return false;
    b->cursor = nir_before_instr(&i->instr);
    nir_def *v = i->src[3].ssa;
    nir_def *c = nir_format_linear_to_srgb(b, nir_f2f32(b, nir_trim_vector(b, v, 3)));
    nir_src_rewrite(&i->src[3],
                    nir_vec4(b, nir_f2fN(b, nir_channel(b, c, 0), v->bit_size),
                             nir_f2fN(b, nir_channel(b, c, 1), v->bit_size),
                             nir_f2fN(b, nir_channel(b, c, 2), v->bit_size), nir_channel(b, v, 3)));
    return true;
}
void air_vk_encode_srgb(nir_shader *s, uint32_t slots) {
    if (slots) NIR_PASS(_, s, nir_shader_intrinsics_pass, encode_srgb, nir_metadata_control_flow, &slots);
}
#define XR_SCALE (510.0f / 1023)
#define XR_ZERO (384.0f / 1023)
static nir_def *xr_decode(nir_builder *b, nir_def *v) {
    nir_def *c[4];
    for (unsigned i = 0; i < v->num_components && i < 4; i++)
        c[i] = i == 3 ? nir_imm_floatN_t(b, 1, v->bit_size)
                      : nir_fmul_imm(b, nir_fadd_imm(b, nir_channel(b, v, i), -XR_ZERO), 1 / XR_SCALE);
    return nir_vec(b, c, v->num_components);
}
/* One channel's blend factor; the format has no alpha, so the destination's is 1. */
static nir_def *xr_factor(nir_builder *b, unsigned f, nir_def *v, unsigned channel) {
    nir_def *a = v->num_components > 3 ? nir_channel(b, v, 3) : nir_imm_floatN_t(b, 1, v->bit_size);
    switch (f) {
    case 1:
    case 8:
        return nir_imm_floatN_t(b, 1, v->bit_size);
    case 2:
        return nir_channel(b, v, channel);
    case 3:
        return nir_fsub_imm(b, 1, nir_channel(b, v, channel));
    case 4:
        return a;
    case 5:
        return nir_fsub_imm(b, 1, a);
    default: /* 0, 9; 10: the smaller of alpha and 1 - 1 */
        return nir_imm_floatN_t(b, 0, v->bit_size);
    }
}
static nir_def *xr_encode(nir_builder *b, nir_def *v, unsigned src, unsigned dst) {
    nir_def *c[4];
    for (unsigned i = 0; i < v->num_components && i < 4; i++) {
        c[i] = nir_channel(b, v, i);
        if (i == 3) continue;
        nir_def *zero = nir_fmul_imm(b, nir_fsub_imm(b, 1, xr_factor(b, dst, v, i)), XR_ZERO);
        c[i] = nir_fadd(b, nir_fmul_imm(b, nir_fmul(b, c[i], xr_factor(b, src, v, i)), XR_SCALE), zero);
    }
    return nir_vec(b, c, v->num_components);
}
static bool xr(nir_builder *b, nir_instr *in, void *data) {
    const struct air_vk_xr *x = data;
    b->cursor = nir_after_instr(in);
    if (in->type == nir_instr_type_tex) {
        nir_tex_instr *t = nir_instr_as_tex(in);
        if (t->texture_index > 31 || !(x->read >> t->texture_index & 1) || t->is_shadow || t->op == nir_texop_tg4 ||
            nir_tex_instr_is_query(t))
            return false;
        nir_def *v = xr_decode(b, &t->def);
        nir_def_rewrite_uses_after(&t->def, v);
        return true;
    }
    if (in->type != nir_instr_type_intrinsic) return false;
    nir_intrinsic_instr *i = nir_instr_as_intrinsic(in);
    switch (i->intrinsic) {
    case nir_intrinsic_image_load:
        if (!nir_src_is_const(i->src[0]) || !((uint64_t)x->read >> (nir_src_as_uint(i->src[0]) & 63) & 1)) return false;
        nir_def_rewrite_uses_after(&i->def, xr_decode(b, &i->def));
        return true;
    case nir_intrinsic_image_store:
        if (!nir_src_is_const(i->src[0]) || !((uint64_t)x->write >> (nir_src_as_uint(i->src[0]) & 63) & 1)) return false;
        b->cursor = nir_before_instr(in);
        nir_src_rewrite(&i->src[3], xr_encode(b, i->src[3].ssa, 1, 0));
        return true;
    case nir_intrinsic_load_tlb_color_brcm: { /* one component */
        if (!(x->color >> (nir_src_as_uint(i->src[0]) & 7) & 1)) return false;
        nir_def *v = nir_intrinsic_component(i) == 3 ? nir_imm_floatN_t(b, 1, i->def.bit_size) : xr_decode(b, &i->def);
        nir_def_rewrite_uses_after(&i->def, v);
        return true;
    }
    case nir_intrinsic_store_deref: {
        const nir_variable *v = nir_intrinsic_get_var(i, 0);
        if (!v || v->data.mode != nir_var_shader_out || v->data.location < FRAG_RESULT_DATA0 ||
            v->data.location >= FRAG_RESULT_DATA0 + 8)
            return false;
        const unsigned n = v->data.location - FRAG_RESULT_DATA0;
        if (!(x->color >> n & 1)) return false;
        b->cursor = nir_before_instr(in);
        const bool on = x->blend[n].on;
        nir_src_rewrite(&i->src[1],
                        xr_encode(b, i->src[1].ssa, on ? x->blend[n].src : 1, on ? x->blend[n].dst : 0));
        return true;
    }
    default:
        return false;
    }
}
void air_vk_encode_xr(nir_shader *s, const struct air_vk_xr *x) {
    struct air_vk_xr c = *x;
    if (s->info.stage != MESA_SHADER_FRAGMENT) c.color = 0;
    if (c.read | c.write | c.color) NIR_PASS(_, s, nir_shader_instructions_pass, xr, nir_metadata_control_flow, &c);
}
/* [[color(n), index(1)]]: air2nir.c gives both outputs the location n. The second one is index 1. */
static void number_outputs(nir_shader *s) {
    uint32_t seen = 0;
    nir_foreach_shader_out_variable(v, s) {
        if (v->data.location < FRAG_RESULT_DATA0 || v->data.location >= FRAG_RESULT_DATA0 + 8) continue;
        const uint32_t bit = 1u << (v->data.location - FRAG_RESULT_DATA0);
        v->data.index = (seen & bit) != 0;
        seen |= bit;
    }
}
/* The A690 has no access to single bytes of a buffer (VK_KHR_8bit_storage begins with the A7xx), and Turnip does not
 * say so: it would read at twice the offset. Bytes are taken out of whole words, and put into them with atomics. */
static nir_mem_access_size_align access_size(nir_intrinsic_op op, uint8_t bytes, uint8_t bits, uint32_t align_mul,
                                             uint32_t align_offset, bool offset_is_const,
                                             enum gl_access_qualifier access, const void *data) {
    const uint32_t align = nir_combined_align(align_mul, align_offset);
    if (bytes & 1 || align == 1)
        return (nir_mem_access_size_align){1, 32, 4, nir_mem_access_shift_method_scalar};
    bits = bytes & 2 || align == 2 ? 16 : bits < 32 ? bits == 8 ? 16 : bits : 32;
    return (nir_mem_access_size_align){MIN2(bytes / (bits / 8), 4), bits, bits / 8,
                                       nir_mem_access_shift_method_scalar};
}
bool air_vk_lower(nir_shader *s, uint32_t set, uint32_t samples, uint32_t storage,
                  struct air_vk_layout *out) {
    struct ctx c = {set, samples ? samples : 1, storage, 0, out};
    memset(out, 0, sizeof *out);
    if (!s->info.shared_memory_explicit_layout)
        NIR_PASS(_, s, nir_lower_vars_to_explicit_types, nir_var_mem_shared,
                 glsl_get_natural_size_align_bytes);
    NIR_PASS(_, s, nir_lower_explicit_io, nir_var_mem_shared, nir_address_format_32bit_offset);
    NIR_PASS(_, s, nir_opt_constant_folding);
    nir_shader_intrinsics_pass(s, survey, nir_metadata_all, &c);
    nir_shader_instructions_pass(s, lower, nir_metadata_control_flow, &c);
    if (s->info.stage == MESA_SHADER_FRAGMENT) number_outputs(s);
    NIR_PASS(_, s, nir_lower_mem_access_bit_sizes,
             &(nir_lower_mem_access_bit_sizes_options){.callback = access_size,
                                                       .modes = nir_var_mem_ssbo,
                                                       .may_lower_unaligned_stores_to_atomics = true});
    NIR_PASS(_, s, nir_opt_dce); /* the derefs of a replaced position input */
    NIR_PASS(_, s, nir_remove_dead_variables, nir_var_shader_in, NULL);
    nir_shader_gather_info(s, nir_shader_get_entrypoint(s));
    nir_validate_shader(s, "air_vk_lower");
    return !out->unsupported;
}
uint32_t air_vk_bindings(const struct air_vk_layout *l, VkShaderStageFlags stage,
                         VkDescriptorSetLayoutBinding *b) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < AIR_VK_BINDINGS; i++)
        if (l->used[i]) b[n++] = (VkDescriptorSetLayoutBinding){i, l->type[i], l->used[i], stage, NULL};
    return n;
}
