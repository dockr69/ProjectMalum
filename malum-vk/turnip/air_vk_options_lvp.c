/* air_vk_nir_options for Lavapipe (air_compare) */
#include "lvp_private.h"
#include "air_vk.h"
const struct nir_shader_compiler_options *air_vk_nir_options(VkDevice h) {
    VK_FROM_HANDLE(lvp_device, dev, h);
    return dev->pscreen->nir_options[MESA_SHADER_FRAGMENT];
}
void air_vk_render_mode(int mode) {
    (void)mode;
}
