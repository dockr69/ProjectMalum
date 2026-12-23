#pragma once
/* The A690 P3 service in IOKit: `MalumA690Accelerator` (an IOService) and its `IOAccelA690UserClient`. The logic
 * is host-tested elsewhere (a690svc::Service, a690uc::dispatch); this file only wires it to the kernel:
 * one IOLock around the service, buffer backings as IOBufferMemoryDescriptors (mapped to the client by
 * clientMemoryForType with the buffer's handle as the type), client page tables from uncached DMA chunks.
 *
 * Table switches: by the CPU with the GPU idle (default), or with boot-arg malum_gpu_cp_switch=1 and the SCM
 * aperture call accepted by TrustZone, by the CP on the ring (Linux's way, perf counters cleared on each switch).
 *
 * Open to any task, like the Pi5 accelerator (single-user bring-up policy): each client gets its own GPU
 * address space (TTBR0 table), and its buffers are reachable only through its own handles. */

#include "gpu_spike.hpp"
#include "vma2_kpi.hpp"

namespace malum::gpu_a690_accel {

/* Builds the queue and the service on a bring-up's handoff and registers the accelerator. False (logged) when
 * memory or the registration fails; the GPU is then left as the spike left it. Called once. */
bool start(const gpu_spike::Handoff &h) noexcept;

/* The IOServiceOpen type ('A690') with which MalumV3DAccelerator hands out a client of this service: the
 * sandboxes of applications (system.sb, system-graphics) let a graphics client through when its provider is an
 * IOAccelerator, which MalumA690Accelerator is not. User space: malum-vk/malum_msm_iokit.c. */
inline constexpr uint32_t kOpenType = 0x41363930u;

/* A client of this service whose provider is `provider`; kIOReturnUnsupported while there is no service. */
IOReturn open_client(IOService *provider, task_t task, void *security, OSDictionary *props,
                     IOUserClient **handler) noexcept;

} // namespace malum::gpu_a690_accel
