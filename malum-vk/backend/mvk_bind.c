/* A stage's resources as a descriptor set. Metal slot n of a kind is binding base + n (air_vk.h). What the
 * application left out reads as 0 (null descriptors), as the V3D back end does it. */
#include "mvk.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"

uint32_t mvk_storage_mask(const struct mvk_stage *s, const struct mfcs_buffer *b, bool pending) {
    uint32_t mask = 0;
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++)
        if (s->info.buffer_mask >> i & 1 && !(s->indexed >> i & 1) && (pending || !s->extent[i]) && b[i].handle && !b[i].bytes &&
            (b[i].va + b[i].offset) % gpu.uniform_align)
            mask |= 1u << i;
    return mask;
}
/* Writes memory other than a texture named by its slot: such a kernel is waited for (mvk_compute.c) */
static bool writes_memory(const nir_intrinsic_instr *i) {
    switch (i->intrinsic) {
    case nir_intrinsic_store_ssbo:
    case nir_intrinsic_ssbo_atomic:
    case nir_intrinsic_ssbo_atomic_swap:
    case nir_intrinsic_store_global:
    case nir_intrinsic_store_global_2x32:
    case nir_intrinsic_global_atomic:
    case nir_intrinsic_global_atomic_swap:
    case nir_intrinsic_global_atomic_2x32:
    case nir_intrinsic_global_atomic_swap_2x32:
    case nir_intrinsic_image_atomic:
    case nir_intrinsic_image_atomic_swap:
    case nir_intrinsic_image_deref_store:
    case nir_intrinsic_image_deref_atomic:
    case nir_intrinsic_image_deref_atomic_swap:
    case nir_intrinsic_bindless_image_store:
    case nir_intrinsic_bindless_image_atomic:
    case nir_intrinsic_bindless_image_atomic_swap:
        return true;
    case nir_intrinsic_image_store:
        return !nir_src_is_const(i->src[0]); /* which one is not known */
    case nir_intrinsic_store_deref:
    case nir_intrinsic_copy_deref:
    case nir_intrinsic_deref_atomic:
    case nir_intrinsic_deref_atomic_swap:
        return nir_deref_mode_may_be(nir_src_as_deref(i->src[0]), nir_var_mem_ssbo | nir_var_mem_global);
    default:
        return false;
    }
}
static bool scan(struct nir_builder *b, nir_intrinsic_instr *i, void *stage) {
    (void)b;
    struct mvk_stage *s = stage;
    const bool load = i->intrinsic == nir_intrinsic_load_ubo;
    s->stores |= writes_memory(i);
    if ((i->intrinsic != nir_intrinsic_image_store && !load) || !nir_src_is_const(i->src[0])) return false;
    const uint64_t slot = nir_src_as_uint(i->src[0]);
    if (!load) {
        s->written |= 1u << (slot & 31);
    } else if (slot < MFCS_MAX_BUFFERS) {
        const uint64_t end =
            nir_src_is_const(i->src[1])
                ? nir_src_as_uint(i->src[1]) + (uint64_t)i->def.num_components * i->def.bit_size / 8
                : UINT64_MAX;
        if (end == UINT64_MAX) s->indexed |= 1u << slot;
        if (end > MVK_COPIED) s->extent[slot] = UINT16_MAX; /* for now */
        if (end > s->extent[slot]) s->extent[slot] = (uint16_t)end;
    }
    return false;
}
void mvk_stage_scan(struct mvk_stage *s) {
    if (s->nir) {
        NIR_PASS(_, s->nir, nir_opt_constant_folding); /* as air_vk_lower does it */
        nir_shader_intrinsics_pass(s->nir, scan, nir_metadata_all, s);
    }
    for (unsigned i = 0; i < MFCS_MAX_BUFFERS; i++)
        if (s->extent[i] > MVK_COPIED) s->extent[i] = 0;
}
uint32_t mvk_srgb_mask(const struct mvk_stage *s, const struct mfcs_texture *t) {
    uint32_t mask = 0;
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++) {
        if (!(s->written >> i & 1) || !t[i].handle) continue;
        const struct mvk_format *f = mvk_format(t[i].pixel_format);
        if (f && mvk_linear(f->vk) != f->vk) mask |= 1u << i;
    }
    return mask;
}
uint32_t mvk_xr_mask(const struct mvk_stage *s, const struct mfcs_texture *t) {
    uint32_t mask = 0;
    for (unsigned i = 0; i < MFCS_MAX_TEXTURES; i++)
        if (s->info.texture_mask >> i & 1 && t[i].handle && t[i].pixel_format == MVK_XR) mask |= 1u << i;
    return mask;
}
static bool buffer(struct mvk_use *u, const struct mfcs_buffer *b, bool uniform, unsigned extent, unsigned slot,
                   VkDescriptorBufferInfo *out, char *err, size_t err_size) {
    *out = (VkDescriptorBufferInfo){VK_NULL_HANDLE, 0, VK_WHOLE_SIZE};
    if (b->bytes && b->bytes_len) {
        /* vectors at the end of a structure are read whole */
        const uint64_t size = (b->bytes_len + 15u) & ~15u;
        uint8_t *p = mvk_use_upload(u, size, &out->buffer, &out->offset);
        if (!p) return mvk_fail(err, err_size, "no memory for the bytes of buffer %u", slot);
        memcpy(p, b->bytes, b->bytes_len);
        memset(p + b->bytes_len, 0, size - b->bytes_len);
        out->range = size;
    } else if (b->handle) {
        struct mvk_bo bo;
        if (!mvk_use_bo(u, b->handle, &bo)) return mvk_fail(err, err_size, "buffer %u: unknown memory", slot);
        mvk_batch_buffer_read(&bo);
        uint64_t at;
        if (!mvk_bo_at(&bo, b->va, &at))
            return mvk_fail(err, err_size, "buffer %u: not at its address", slot);
        at += b->offset;
        if (at >= bo.size)
            return mvk_fail(err, err_size, "buffer %u: offset %u in %llu bytes", slot, b->offset,
                            (unsigned long long)bo.size);
        if (uniform && at % gpu.uniform_align && extent) {
            const uint64_t size = (extent + 63u) & ~63u, there = bo.size - at;
            uint8_t *p = mvk_use_upload(u, size, &out->buffer, &out->offset);
            if (!p) return mvk_fail(err, err_size, "no memory for a copy of buffer %u", slot);
            const uint64_t n = there < size ? there : size;
            if (!mvk_use_copy(u, p, (const uint8_t *)bo.map + at, n))
                return mvk_fail(err, err_size, "no memory for a copy of buffer %u", slot);
            memset(p + n, 0, size - n);
            out->range = size;
            return true;
        }
        /* Turnip takes a storage buffer from every fourth byte on, as Metal does. Lavapipe says 16, but reads
         * each element on its own. */
        if (at % (uniform ? gpu.uniform_align : 4))
            return mvk_fail(err, err_size, "buffer %u: offset %u is not supported", slot, b->offset);
        /* Metal lets a function read past the length it was told, up to the end of the buffer. */
        *out = (VkDescriptorBufferInfo){bo.buffer, at, bo.size - at};
    } else
        return true;
    if (uniform && out->range > gpu.uniform_range) out->range = gpu.uniform_range;
    return true;
}
/* A descriptor set of this layout; a new pool when the last one is full */
static VkDescriptorSet allocate(struct mvk_use *u, VkDescriptorSetLayout l) {
    VkDescriptorSet s;
    for (int tries = 0; tries < 2; tries++) {
        const VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, u->sets,
                                                1, &l};
        if (u->sets && vk.AllocateDescriptorSets(gpu.dev, &ai, &s) == VK_SUCCESS) return s;
        struct mvk_object *o = mvk_use_object(u);
        if (!o || !(o->pool = mvk_sets_get())) return VK_NULL_HANDLE;
        u->sets = o->pool;
    }
    return VK_NULL_HANDLE;
}
bool mvk_bind(struct mvk_use *u, struct mvk_images *images, VkCommandBuffer copy, const struct mvk_set *set,
              const struct mvk_stage *stage, const struct mvk_bindings *b, VkDescriptorSet *out, char *err,
              size_t err_size) {
    const struct air_vk_layout *l = &set->layout;
    *out = allocate(u, set->dsl);
    if (!*out) return mvk_fail(err, err_size, "no memory for descriptors");
    for (uint32_t i = 0; i < AIR_VK_BINDINGS; i++) {
        if (!l->used[i]) continue;
        const uint32_t slot = i & 31;
        VkDescriptorBufferInfo bi = {0};
        VkDescriptorImageInfo ii[AIR_VK_LEVELS];
        for (unsigned k = 0; k < AIR_VK_LEVELS; k++)
            ii[k] = (VkDescriptorImageInfo){VK_NULL_HANDLE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_GENERAL};
        if (i < AIR_VK_TEXTURE) {
            if (slot < MFCS_MAX_BUFFERS &&
                !buffer(u, &b->buffers[slot], l->type[i] == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, stage->extent[slot], slot,
                        &bi, err, err_size))
                return false;
        } else if (i < AIR_VK_SAMPLER || (i >= AIR_VK_IMAGE && i < AIR_VK_COLOR)) {
            const struct mfcs_texture *t = slot < MFCS_MAX_TEXTURES ? &b->textures[slot] : NULL;
            const bool written = i >= AIR_VK_IMAGE, both = l->used[AIR_VK_IMAGE + slot];
            if (t && t->handle) {
                struct mvk_image *im = mvk_image_get(
                    images, u, copy, t, VK_IMAGE_USAGE_SAMPLED_BIT | (both ? VK_IMAGE_USAGE_STORAGE_BIT : 0),
                    true, err, err_size);
                if (!im) return false;
                im->written |= written;
                const unsigned dim = stage->info.texture_dim[slot], levels = t->levels ? t->levels : 1;
                for (unsigned k = 0; k < l->used[i]; k++) {
                    ii[k].imageView = mvk_image_view(u, im, dim, !written ? -1 : k < levels ? (int)k : 0);
                    if (!ii[k].imageView)
                        return mvk_fail(err, err_size,
                                        "texture %u is not of the type the function wants (%u)", slot, dim);
                }
            }
        } else if (i < AIR_VK_IMAGE || i >= AIR_VK_SHADOW) {
            struct mfcs_sampler s = {0};
            if (slot >= MF_AIR_INLINE_SAMPLER_BASE)
                s = mvk_inline_sampler(stage->info.inline_sampler_bits[slot - MF_AIR_INLINE_SAMPLER_BASE]);
            else
                s = b->samplers[slot];
            ii[0].sampler = mvk_sampler(&s, i >= AIR_VK_SHADOW);
            if (!ii[0].sampler) return mvk_fail(err, err_size, "sampler %u is not supported", slot);
        } else {
            ii[0].imageView = b->color ? b->color[i - AIR_VK_COLOR] : VK_NULL_HANDLE;
            if (!ii[0].imageView)
                return mvk_fail(err, err_size, "reads colour attachment %u, which the pass does not have",
                                i - AIR_VK_COLOR);
        }
        const VkWriteDescriptorSet w = {
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, *out, i, 0, l->used[i], l->type[i], ii, &bi, NULL};
        vk.UpdateDescriptorSets(gpu.dev, 1, &w, 0, NULL);
    }
    return true;
}
