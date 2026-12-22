#pragma once
/* A CPU-only accelerator for the upstream Metal plug-in on the Q8B (boot-arg malum_ws_cpu=1): publishes the
 * service the plug-in matches (MetalPluginName RavynV3DMetal) on the GOP framebuffer, answering the protocol in
 * cpu_accel_proto.hpp, so WindowServer composites on the CPU without an A690 driver. Needs register_display()
 * to have found the GOP buffer. */
namespace ravyn::q8b_cpu_accel {
bool start_if_requested(bool display) noexcept;
}
