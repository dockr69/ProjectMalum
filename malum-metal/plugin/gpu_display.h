/* gpu_display.h - the display calls of the plug-in's device layer (gpu_device.h): requests to the service the
 * plug-in was loaded for, on every machine. That one answers what it does not have with kIOReturnUnsupported. */
#pragma once
/* --- display (WindowServer) ---------------------------------------------- */

/* The display driver shows the swaps' surfaces itself: asked for version 2, a kernel that can answers 2. */
RV_GPU_CALL kern_return_t rv_gpu_display_swaps(mach_port_t conn, const uint64_t *version, uint64_t *answer,
                                               uint32_t *count) {
    return IOConnectCallScalarMethod(conn, MALUM_ENABLE_DISPLAY_SWAPS, version, 1u, answer, count);
}
/* A scanout buffer that is not on screen. in: timeout in us, buffers this process can map (inputs 1: an older
 * kernel, without the second). out: index, GPU address, size, index on screen, handle (*count 4: no handle). */
RV_GPU_CALL kern_return_t rv_gpu_scanout_acquire(mach_port_t conn, const uint64_t in[2], uint32_t inputs,
                                                 uint64_t out[5], uint32_t *count) {
    return IOConnectCallScalarMethod(conn, MALUM_ACQUIRE_SCANOUT, in, inputs, out, count);
}
/* Show that buffer from the next frame on. out: the frame's number, if *count is still 1. */
RV_GPU_CALL kern_return_t rv_gpu_scanout_flip(mach_port_t conn, const uint64_t *index, uint64_t out[1],
                                              uint32_t *count) {
    return IOConnectCallScalarMethod(conn, MALUM_FLIP_SCANOUT, index, 1, out, count);
}
/* Converting a surface straight into a scanout buffer. in: operation, surface and three arguments; operations 0
 * and 3 hand out a buffer (width, height, pitch -> index, GPU address, size, handle; bit 8 of the index: nobody
 * knows what the buffers hold), 1 shows it once a job is done (index, job), 2 gives it back (index), 4 says which
 * display the surface covers. inputs 6: the display comes last. */
RV_GPU_CALL kern_return_t rv_gpu_scanout_direct(mach_port_t conn, const uint64_t *in, uint32_t inputs,
                                                uint64_t *out, uint32_t *count) {
    return IOConnectCallScalarMethod(conn, MALUM_DIRECT_SCANOUT, in, inputs, out, count);
}
/* A swap of a surface shows a BGRA8 buffer in its place. in: surface, buffer's handle, pitch in bytes. */
RV_GPU_CALL kern_return_t rv_gpu_scanout_register(mach_port_t conn, const uint64_t in[3]) {
    return IOConnectCallScalarMethod(conn, MALUM_REGISTER_SCANOUT_CONVERSION, in, 3u, NULL, NULL);
}
