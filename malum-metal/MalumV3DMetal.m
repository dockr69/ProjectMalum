/* Metal device and encoders for the Raspberry Pi 5 VideoCore VII GPU.
 * WindowServer and applications share the device and resource implementations.
 * Application shaders enter through the AIR compiler.
 *
 * One translation unit: the parts below are not compiled on their own. The draw and present paths
 * need their small static functions inlined across these files. The order matters. */
#ifndef MALUM_CPU_COMPOSITOR
#define MALUM_CPU_COMPOSITOR 0 /* 1: no GPU compute back end (build_malum_metal.py) */
#endif
#include "plugin/runtime.inc"
#include "plugin/objects.inc"
#include "plugin/surfaces.inc"
#include "plugin/texture_table.inc"
#include "plugin/raster_pixels.inc"
#include "plugin/raster_effects.inc"
#if MALUM_CPU_COMPOSITOR
#include "plugin/raster_rows.inc"
#endif
#include "plugin/raster_triangle.inc"
#if MALUM_CPU_COMPOSITOR
#include "plugin/raster_bands.inc"
#endif
#include "plugin/reflection.inc"
#include "plugin/pipeline_classify.inc"
#include "plugin/buffers.inc"
#include "plugin/textures.inc"
#include "plugin/pipeline_objects.inc"
#include "plugin/heaps_events.inc"
#include "plugin/blit_encoder.inc"
#include "plugin/compute_encoder.inc"
#include "plugin/blit_kernels.inc"
#include "plugin/desktop_encoder.inc"
#include "plugin/app_encoder.inc"
#include "plugin/recorded_encoders.inc"
#include "plugin/command_buffer.inc"
#include "plugin/command_queue.inc"
#include "plugin/device.inc"
