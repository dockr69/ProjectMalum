/* air_vk_nir_options: needs Turnip's own headers, hence C++ and a file of its own. */
#include "tu_device.h"
#include "ir3/ir3_nir.h"
#include "air_vk.h"
const struct nir_shader_compiler_options *air_vk_nir_options(VkDevice h) {
    VK_FROM_HANDLE(tu_device, dev, h);
    return ir3_get_compiler_options(dev->compiler);
}
