// The way a game reaches the GPU: LWJGL's SDL3 and Vulkan bindings, unchanged, pointed at Malum's libraries by an
// environment variable and a system property. It asks for what Minecraft's Vulkan renderer is reported to require,
// makes a window's swapchain and waits for a timeline semaphore. Run by ../check_lwjgl.sh.
import java.nio.ByteBuffer;
import java.nio.IntBuffer;
import java.nio.LongBuffer;

import org.lwjgl.PointerBuffer;
import org.lwjgl.system.MemoryStack;
import org.lwjgl.vulkan.*;

import static org.lwjgl.sdl.SDLError.SDL_GetError;
import static org.lwjgl.sdl.SDLInit.*;
import static org.lwjgl.sdl.SDLVideo.*;
import static org.lwjgl.sdl.SDLVulkan.*;
import static org.lwjgl.system.MemoryStack.stackPush;

public class LwjglCheck {
    static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what + ": " + SDL_GetError());
    }

    static final String[] REQUIRED = {"VK_KHR_swapchain", "VK_KHR_dynamic_rendering", "VK_KHR_synchronization2",
                                      "VK_KHR_push_descriptor"};

    static void vk(int result, String what) {
        if (result != 0) throw new AssertionError(what + ": VkResult " + result);
    }

    static void device(MemoryStack stack, VkPhysicalDevice physical, long surface) {
        var dynamic = VkPhysicalDeviceDynamicRenderingFeatures.calloc(stack).sType$Default().dynamicRendering(true);
        var sync2 = VkPhysicalDeviceSynchronization2Features.calloc(stack).sType$Default().synchronization2(true)
                                                            .pNext(dynamic.address());
        var vulkan12 = VkPhysicalDeviceVulkan12Features.calloc(stack).sType$Default().timelineSemaphore(true)
                                                       .hostQueryReset(true).pNext(sync2.address());
        PointerBuffer names = stack.mallocPointer(REQUIRED.length);
        for (String name : REQUIRED) names.put(stack.UTF8(name));
        var queues = VkDeviceQueueCreateInfo.calloc(1, stack).sType$Default().queueFamilyIndex(0)
                                            .pQueuePriorities(stack.floats(1));
        var info = VkDeviceCreateInfo.calloc(stack).sType$Default().pNext(vulkan12).pQueueCreateInfos(queues)
                                     .ppEnabledExtensionNames(names.flip());
        PointerBuffer handle = stack.mallocPointer(1);
        vk(VK10.vkCreateDevice(physical, info, null, handle), "device with the required extensions and features");
        var device = new VkDevice(handle.get(0), physical, info);
        VK10.vkGetDeviceQueue(device, 0, 0, handle);
        var queue = new VkQueue(handle.get(0), device);

        var chain = VkSwapchainCreateInfoKHR.calloc(stack).sType$Default().surface(surface).minImageCount(3)
            .imageFormat(VK10.VK_FORMAT_B8G8R8A8_UNORM).imageExtent(e -> e.set(640, 360)).imageArrayLayers(1)
            .imageUsage(VK10.VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT).preTransform(1).compositeAlpha(1)
            .presentMode(KHRSurface.VK_PRESENT_MODE_FIFO_KHR).clipped(true);
        LongBuffer swapchain = stack.mallocLong(1);
        vk(KHRSwapchain.vkCreateSwapchainKHR(device, chain, null, swapchain), "swapchain");

        // a submission without commands that signals a timeline, waited for
        var type = VkSemaphoreTypeCreateInfo.calloc(stack).sType$Default()
                                            .semaphoreType(VK12.VK_SEMAPHORE_TYPE_TIMELINE);
        var create = VkSemaphoreCreateInfo.calloc(stack).sType$Default().pNext(type.address());
        LongBuffer timeline = stack.mallocLong(1);
        vk(VK10.vkCreateSemaphore(device, create, null, timeline), "timeline semaphore");
        var values = VkTimelineSemaphoreSubmitInfo.calloc(stack).sType$Default()
                                                  .signalSemaphoreValueCount(1).pSignalSemaphoreValues(stack.longs(1));
        var submit = VkSubmitInfo.calloc(stack).sType$Default().pNext(values.address()).pSignalSemaphores(timeline);
        vk(VK10.vkQueueSubmit(queue, submit, 0), "submit");
        var wait = VkSemaphoreWaitInfo.calloc(stack).sType$Default().semaphoreCount(1).pSemaphores(timeline)
                                      .pValues(stack.longs(1));
        vk(VK12.vkWaitSemaphores(device, wait, 1_000_000_000L), "wait for the timeline");

        KHRSwapchain.vkDestroySwapchainKHR(device, swapchain.get(0), null);
        VK10.vkDestroySemaphore(device, timeline.get(0), null);
        VK10.vkDestroyDevice(device, null);
        System.out.println("PASS vulkan: device, swapchain on the window, timeline semaphore");
    }

    static void vulkan() {
        check(SDL_Vulkan_LoadLibrary((ByteBuffer) null), "load the Vulkan library");
        long window = SDL_CreateWindow("LWJGL Vulkan", 640, 360, SDL_WINDOW_VULKAN);
        check(window != 0, "window");
        try (MemoryStack stack = stackPush()) {
            PointerBuffer extensions = SDL_Vulkan_GetInstanceExtensions();
            check(extensions != null, "instance extensions");
            var app = VkApplicationInfo.calloc(stack).sType$Default().apiVersion(VK12.VK_API_VERSION_1_2);
            var info = VkInstanceCreateInfo.calloc(stack).sType$Default().pApplicationInfo(app)
                                           .ppEnabledExtensionNames(extensions);
            PointerBuffer handle = stack.mallocPointer(1);
            check(VK10.vkCreateInstance(info, null, handle) == 0, "instance");
            var instance = new VkInstance(handle.get(0), info);
            LongBuffer surface = stack.mallocLong(1);
            check(SDL_Vulkan_CreateSurface(window, instance, null, surface), "surface");
            IntBuffer count = stack.ints(1);
            PointerBuffer device = stack.mallocPointer(1);
            VK10.vkEnumeratePhysicalDevices(instance, count, device);
            check(count.get(0) == 1, "one device");
            var physical = new VkPhysicalDevice(device.get(0), instance);
            var properties = VkPhysicalDeviceProperties.calloc(stack);
            VK10.vkGetPhysicalDeviceProperties(physical, properties);
            IntBuffer supported = stack.mallocInt(1);
            KHRSurface.vkGetPhysicalDeviceSurfaceSupportKHR(physical, 0, surface.get(0), supported);
            check(supported.get(0) == 1, "present support");
            int api = properties.apiVersion();
            System.out.println("renderer: " + properties.deviceNameString() + ", Vulkan " + (api >>> 22) + "."
                               + (api >>> 12 & 1023));
            device(stack, physical, surface.get(0));
            KHRSurface.vkDestroySurfaceKHR(instance, surface.get(0), null);
            VK10.vkDestroyInstance(instance, null);
        }
        SDL_DestroyWindow(window);
    }

    public static void main(String[] args) {
        check(SDL_Init(SDL_INIT_VIDEO), "SDL_Init");
        vulkan();
        SDL_Quit();
    }
}
