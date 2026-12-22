#pragma once
/* The user-client protocol of a CPU-only accelerator for the upstream Metal plug-in (MalumV3DMetal), free of kernel
 * calls (host-tested in tests/cpu_accel_proto.cpp). It answers just what the plug-in needs to run WindowServer's
 * compositor on the CPU into the boot framebuffer (malum-metal: v3d/iokit_probe.h, renderer/display.h):
 *
 *   MALUM_GPU_INFO          a MalumGpuInfo that passes malum_probe_gpu (ver 71, iprev and total_qpus non-zero)
 *   MALUM_QUERY_QUEUE       an idle queue (all counters 0)
 *   MALUM_WAIT_SEQNO        seqno 0 is done at once; nothing else was ever submitted
 *   MALUM_FRAMEBUFFER_INFO  generation, width, height, stride, size of the framebuffer
 *   memory type MALUM_FB_PRIMARY  the framebuffer itself (plane 0); further planes do not exist
 *
 * Every other selector (buffers, submissions, scanout flips, display swaps) is refused with kIOReturnUnsupported,
 * so the plug-in's GPU context (malum_initialize) fails to allocate and it stays on its CPU paths. */
#include <stddef.h>
#include <stdint.h>

#include "v3d_jobs.h"

namespace malum::cpu_accel {

inline constexpr uint32_t kSuccess = 0, kNotPrivileged = 0xe00002c1u, kBadArgument = 0xe00002c2u,
                          kUnsupported = 0xe00002c7u, kNotFound = 0xe00002f0u;

/* The identity reported in MALUM_GPU_INFO: V3D 7.1.7, the Pi 5's production part, so the plug-in's checks pass;
 * one QPU, as nothing is ever run on it. */
inline constexpr uint32_t kVer = 71, kIprev = 7, kQpus = 1;

struct Framebuffer {
    uint64_t phys, size;
    uint32_t width, height, stride;
    uint64_t generation; /* changes when the framebuffer is replaced; constant for the GOP buffer */
};

struct Call {
    uint32_t selector;
    const uint64_t *in;
    uint32_t nin;
    uint64_t *out;
    uint32_t nout; /* capacity in, count written out */
    void *struct_out;
    uint32_t struct_out_size; /* capacity in, bytes written out */
};

/* Answers one external method; returns an IOReturn value. */
uint32_t dispatch(Call &c, const Framebuffer &fb) noexcept;

/* The framebuffer behind memory type `type` for clientMemoryForType, or kNotFound/kNotPrivileged. */
uint32_t memory_for_type(uint32_t type, bool may_scan_out, const Framebuffer &fb, uint64_t &phys,
                         uint64_t &size) noexcept;

/* The EL2 stub's hypercall that stops its console on the GOP framebuffer (malum_el2.c
 * MALUM_HVC_SCREEN_CONSOLE_OFF); otherwise every kernel log line lands on the desktop. */
inline constexpr uint64_t kHvcScreenConsoleOff = 0x7777000aull;

/* True when this mapping hands the screen to the desktop: WindowServer (uid 88) got the primary framebuffer. */
bool desktop_takes_screen(uint32_t type, uint32_t rc, uint32_t uid) noexcept;

}  // namespace malum::cpu_accel
