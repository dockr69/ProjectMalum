/* CPU-only accelerator protocol; see cpu_accel_proto.hpp. */
#include "cpu_accel_proto.hpp"

namespace malum::cpu_accel {

namespace {

bool usable(const Framebuffer &fb) {
    return fb.phys && fb.width && fb.height && fb.stride >= 4ull * fb.width &&
           fb.size >= static_cast<uint64_t>(fb.stride) * fb.height && fb.size <= UINT32_MAX;
}

void zero(void *p, size_t n) {
    auto *b = static_cast<uint8_t *>(p);
    for (size_t i = 0; i < n; ++i) b[i] = 0;
}

}  // namespace

uint32_t dispatch(Call &c, const Framebuffer &fb) noexcept {
    const uint32_t cap = c.nout;
    c.nout = 0;
    switch (c.selector) {
    case MALUM_GPU_INFO: {
        if (!c.struct_out || c.struct_out_size < sizeof(MalumGpuInfo)) return kBadArgument;
        auto *info = static_cast<MalumGpuInfo *>(c.struct_out);
        zero(info, sizeof(*info));
        info->ver = kVer, info->iprev = kIprev, info->total_qpus = kQpus;
        c.struct_out_size = sizeof(*info);
        return kSuccess;
    }
    case MALUM_WAIT_SEQNO:
        if (!c.in || c.nin < 2 || c.in[0] != 0) return kBadArgument;
        [[fallthrough]];
    case MALUM_QUERY_QUEUE: {
        if (!c.out) return kSuccess;
        const uint32_t n = cap < MALUM_QUEUE_WORDS ? cap : uint32_t{MALUM_QUEUE_WORDS};
        for (uint32_t i = 0; i < n; ++i) c.out[i] = 0;
        c.nout = n;
        return kSuccess;
    }
    case MALUM_FRAMEBUFFER_INFO:
        if (!c.out || cap < 5) return kBadArgument;
        if (!usable(fb)) return kNotFound;
        c.out[0] = fb.generation, c.out[1] = fb.width, c.out[2] = fb.height, c.out[3] = fb.stride;
        c.out[4] = fb.size;
        c.nout = 5;
        return kSuccess;
    default:
        return kUnsupported;
    }
}

uint32_t memory_for_type(uint32_t type, bool may_scan_out, const Framebuffer &fb, uint64_t &phys,
                         uint64_t &size) noexcept {
    if (type != MALUM_FB_PRIMARY || !usable(fb)) return kNotFound;
    if (!may_scan_out) return kNotPrivileged;
    phys = fb.phys, size = fb.size;
    return kSuccess;
}

bool desktop_takes_screen(uint32_t type, uint32_t rc, uint32_t uid) noexcept {
    return type == MALUM_FB_PRIMARY && rc == kSuccess && uid == 88u;
}

}  // namespace malum::cpu_accel
