"""malum-gl/vk_shim.c, the libvulkan.1.dylib Zink opens, over a fake driver (macOS, needs Vulkan headers)."""
import os
import pathlib
import shutil
import subprocess
import sys

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
MESA_INCLUDE = pathlib.Path(os.environ.get("MESA_INCLUDE", pathlib.Path.home() / "Downloads/mesa-pin/include"))

DRIVER = r"""
#include <string.h>
#include <vulkan/vulkan_core.h>
static void fake_function(void) {}
static void device_function(void) {}
static PFN_vkVoidFunction gdpa(VkDevice d, const char *name) { return !strcmp(name, "vkQueueSubmit") ? device_function : 0; }
__attribute__((visibility("default"))) PFN_vkVoidFunction vk_icdGetInstanceProcAddr(VkInstance i, const char *name) {
    if (!strcmp(name, "vkCreateInstance")) return fake_function;
    if (i && !strcmp(name, "vkGetDeviceProcAddr")) return (PFN_vkVoidFunction)gdpa;
    return 0;
}
"""

PROGRAM = r"""
#include <assert.h>
#include <dlfcn.h>
#include <vulkan/vulkan_core.h>
int main(int argc, char **argv) {
    void *lib = dlopen(argv[1], RTLD_NOW);
    assert(lib);
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)dlsym(lib, "vkGetDeviceProcAddr");
    assert(gipa && gdpa);
    assert(gipa(0, "vkCreateInstance") && !gipa(0, "vkNoSuchThing"));
    assert(gipa(0, "vkGetInstanceProcAddr") == (PFN_vkVoidFunction)gipa);
    assert(!gdpa(0, "vkQueueSubmit")); /* no instance yet */
    uint32_t layers = 7;
    PFN_vkEnumerateInstanceLayerProperties enumerate =
        (PFN_vkEnumerateInstanceLayerProperties)gipa(0, "vkEnumerateInstanceLayerProperties");
    assert(enumerate && enumerate(&layers, 0) == VK_SUCCESS && layers == 0);
    gipa((VkInstance)&layers, "vkCreateDevice");
    assert(gdpa(0, "vkQueueSubmit"));
    return 0;
}
"""


@pytest.mark.skipif(sys.platform != "darwin" or not shutil.which("clang") or not MESA_INCLUDE.is_dir(),
                    reason="needs macOS, clang and the Vulkan headers of a Mesa tree")
def test_shim_forwards_to_the_driver(tmp_path):
    flags = ["clang", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-I", str(MESA_INCLUDE)]
    (tmp_path / "driver.c").write_text(DRIVER)
    (tmp_path / "program.c").write_text(PROGRAM)
    subprocess.run([*flags, "-dynamiclib", "-fvisibility=hidden", str(ROOT / "malum-gl/vk_shim.c"),
                    "-o", str(tmp_path / "libvulkan.1.dylib")], check=True)
    subprocess.run([*flags, "-dynamiclib", str(tmp_path / "driver.c"), "-o",
                    str(tmp_path / "libvulkan_freedreno.dylib")], check=True)
    subprocess.run([*flags, str(tmp_path / "program.c"), "-o", str(tmp_path / "program")], check=True)
    env = {k: v for k, v in os.environ.items() if k != "MALUM_GL_ICD"}
    # the default driver is the one next to the shim
    subprocess.run([str(tmp_path / "program"), str(tmp_path / "libvulkan.1.dylib")], check=True, env=env)
