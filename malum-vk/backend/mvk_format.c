/* Pixel formats, vertex formats */
#include "mvk.h"

#define C VK_IMAGE_ASPECT_COLOR_BIT
#define Z VK_IMAGE_ASPECT_DEPTH_BIT
#define S VK_IMAGE_ASPECT_STENCIL_BIT
static const struct mvk_format formats[] = {
    {1, VK_FORMAT_A8_UNORM, 1, 1, MVK_FLOAT, C},
    {10, VK_FORMAT_R8_UNORM, 1, 1, MVK_FLOAT, C},
    {11, VK_FORMAT_R8_SRGB, 1, 1, MVK_FLOAT, C},
    {12, VK_FORMAT_R8_SNORM, 1, 1, MVK_FLOAT, C},
    {13, VK_FORMAT_R8_UINT, 1, 1, MVK_UINT, C},
    {14, VK_FORMAT_R8_SINT, 1, 1, MVK_SINT, C},
    {20, VK_FORMAT_R16_UNORM, 2, 1, MVK_FLOAT, C},
    {22, VK_FORMAT_R16_SNORM, 2, 1, MVK_FLOAT, C},
    {23, VK_FORMAT_R16_UINT, 2, 1, MVK_UINT, C},
    {24, VK_FORMAT_R16_SINT, 2, 1, MVK_SINT, C},
    {25, VK_FORMAT_R16_SFLOAT, 2, 1, MVK_FLOAT, C},
    {30, VK_FORMAT_R8G8_UNORM, 2, 1, MVK_FLOAT, C},
    {31, VK_FORMAT_R8G8_SRGB, 2, 1, MVK_FLOAT, C},
    {32, VK_FORMAT_R8G8_SNORM, 2, 1, MVK_FLOAT, C},
    {33, VK_FORMAT_R8G8_UINT, 2, 1, MVK_UINT, C},
    {34, VK_FORMAT_R8G8_SINT, 2, 1, MVK_SINT, C},
    {53, VK_FORMAT_R32_UINT, 4, 1, MVK_UINT, C},
    {54, VK_FORMAT_R32_SINT, 4, 1, MVK_SINT, C},
    {55, VK_FORMAT_R32_SFLOAT, 4, 1, MVK_FLOAT, C},
    {60, VK_FORMAT_R16G16_UNORM, 4, 1, MVK_FLOAT, C},
    {62, VK_FORMAT_R16G16_SNORM, 4, 1, MVK_FLOAT, C},
    {63, VK_FORMAT_R16G16_UINT, 4, 1, MVK_UINT, C},
    {64, VK_FORMAT_R16G16_SINT, 4, 1, MVK_SINT, C},
    {65, VK_FORMAT_R16G16_SFLOAT, 4, 1, MVK_FLOAT, C},
    {70, VK_FORMAT_R8G8B8A8_UNORM, 4, 1, MVK_FLOAT, C},
    {71, VK_FORMAT_R8G8B8A8_SRGB, 4, 1, MVK_FLOAT, C},
    {72, VK_FORMAT_R8G8B8A8_SNORM, 4, 1, MVK_FLOAT, C},
    {73, VK_FORMAT_R8G8B8A8_UINT, 4, 1, MVK_UINT, C},
    {74, VK_FORMAT_R8G8B8A8_SINT, 4, 1, MVK_SINT, C},
    {80, VK_FORMAT_B8G8R8A8_UNORM, 4, 1, MVK_FLOAT, C},
    {81, VK_FORMAT_B8G8R8A8_SRGB, 4, 1, MVK_FLOAT, C},
    {90, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 1, MVK_FLOAT, C},
    {91, VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, 1, MVK_UINT, C},
    {92, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 1, MVK_FLOAT, C},
    {93, VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4, 1, MVK_FLOAT, C},
    {94, VK_FORMAT_A2R10G10B10_UNORM_PACK32, 4, 1, MVK_FLOAT, C},
    {MVK_XR, VK_FORMAT_A2R10G10B10_UNORM_PACK32, 4, 1, MVK_FLOAT, C}, /* converted in the shaders */
    {103, VK_FORMAT_R32G32_UINT, 8, 1, MVK_UINT, C},
    {104, VK_FORMAT_R32G32_SINT, 8, 1, MVK_SINT, C},
    {105, VK_FORMAT_R32G32_SFLOAT, 8, 1, MVK_FLOAT, C},
    {110, VK_FORMAT_R16G16B16A16_UNORM, 8, 1, MVK_FLOAT, C},
    {112, VK_FORMAT_R16G16B16A16_SNORM, 8, 1, MVK_FLOAT, C},
    {113, VK_FORMAT_R16G16B16A16_UINT, 8, 1, MVK_UINT, C},
    {114, VK_FORMAT_R16G16B16A16_SINT, 8, 1, MVK_SINT, C},
    {115, VK_FORMAT_R16G16B16A16_SFLOAT, 8, 1, MVK_FLOAT, C},
    {123, VK_FORMAT_R32G32B32A32_UINT, 16, 1, MVK_UINT, C},
    {124, VK_FORMAT_R32G32B32A32_SINT, 16, 1, MVK_SINT, C},
    {125, VK_FORMAT_R32G32B32A32_SFLOAT, 16, 1, MVK_FLOAT, C},
    {194, VK_FORMAT_ASTC_8x8_SRGB_BLOCK, 16, 8, MVK_FLOAT, C},
    {212, VK_FORMAT_ASTC_8x8_UNORM_BLOCK, 16, 8, MVK_FLOAT, C},
    {250, VK_FORMAT_D16_UNORM, 2, 1, MVK_FLOAT, Z},
    {252, VK_FORMAT_D32_SFLOAT, 4, 1, MVK_FLOAT, Z},
    {253, VK_FORMAT_S8_UINT, 1, 1, MVK_UINT, S},
    {260, VK_FORMAT_D32_SFLOAT_S8_UINT, 0, 1, MVK_FLOAT, Z | S}, /* two planes: mvk_texture.c */
    {261, VK_FORMAT_R8_UINT, 1, 1, MVK_UINT, C},                 /* a stencil plane read by a shader */
};
const struct mvk_format *mvk_format(uint32_t mtl) {
    for (unsigned i = 0; i < sizeof formats / sizeof *formats; i++)
        if (formats[i].mtl == mtl) return &formats[i];
    return NULL;
}
/* MTLVertexFormat. 'as': the format for an unsigned, signed and float shader input. */
VkFormat mvk_vertex_format(uint32_t mtl, unsigned wants) {
#define F(n) VK_FORMAT_##n
#define INT(n) {F(n##_USCALED), F(n##_UINT), F(n##_UINT)}
#define SINT(n) {F(n##_SSCALED), F(n##_SINT), F(n##_SINT)}
#define ONE(n)                                                                                               \
    {                                                                                                        \
        F(n), F(n), F(n)                                                                                     \
    }
    static const VkFormat k[56][3] = {[1] = INT(R8G8),
                                      INT(R8G8B8),
                                      INT(R8G8B8A8),
                                      SINT(R8G8),
                                      SINT(R8G8B8),
                                      SINT(R8G8B8A8),
                                      [7] = ONE(R8G8_UNORM),
                                      ONE(R8G8B8_UNORM),
                                      ONE(R8G8B8A8_UNORM),
                                      [10] = ONE(R8G8_SNORM),
                                      ONE(R8G8B8_SNORM),
                                      ONE(R8G8B8A8_SNORM),
                                      [13] = INT(R16G16),
                                      INT(R16G16B16),
                                      INT(R16G16B16A16),
                                      SINT(R16G16),
                                      SINT(R16G16B16),
                                      SINT(R16G16B16A16),
                                      [19] = ONE(R16G16_UNORM),
                                      ONE(R16G16B16_UNORM),
                                      ONE(R16G16B16A16_UNORM),
                                      [22] = ONE(R16G16_SNORM),
                                      ONE(R16G16B16_SNORM),
                                      ONE(R16G16B16A16_SNORM),
                                      [25] = ONE(R16G16_SFLOAT),
                                      ONE(R16G16B16_SFLOAT),
                                      ONE(R16G16B16A16_SFLOAT),
                                      [28] = ONE(R32_SFLOAT),
                                      ONE(R32G32_SFLOAT),
                                      ONE(R32G32B32_SFLOAT),
                                      ONE(R32G32B32A32_SFLOAT),
                                      [32] = ONE(R32_SINT),
                                      ONE(R32G32_SINT),
                                      ONE(R32G32B32_SINT),
                                      ONE(R32G32B32A32_SINT),
                                      [36] = ONE(R32_UINT),
                                      ONE(R32G32_UINT),
                                      ONE(R32G32B32_UINT),
                                      ONE(R32G32B32A32_UINT),
                                      [40] = ONE(A2B10G10R10_SNORM_PACK32),
                                      ONE(A2B10G10R10_UNORM_PACK32),
                                      ONE(B8G8R8A8_UNORM),
                                      [45] = INT(R8),
                                      SINT(R8),
                                      ONE(R8_UNORM),
                                      ONE(R8_SNORM),
                                      [49] = INT(R16),
                                      SINT(R16),
                                      ONE(R16_UNORM),
                                      ONE(R16_SNORM),
                                      [53] = ONE(R16_SFLOAT),
                                      ONE(B10G11R11_UFLOAT_PACK32),
                                      ONE(E5B9G9R9_UFLOAT_PACK32)};
    return mtl < 56 ? k[mtl][wants] : VK_FORMAT_UNDEFINED;
#undef F
}
VkFormat mvk_linear(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_SRGB:
        return VK_FORMAT_R8_UNORM;
    case VK_FORMAT_R8G8_SRGB:
        return VK_FORMAT_R8G8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB:
        return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB:
        return VK_FORMAT_B8G8R8A8_UNORM;
    default:
        return f;
    }
}
