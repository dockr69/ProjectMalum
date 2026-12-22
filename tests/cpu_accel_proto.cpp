// Host scenarios for malum-kext/cpu_accel_proto: the plug-in's own checks (malum-metal v3d/iokit_probe.h and
// renderer/display.h) are restated here and must pass on the answers. Usage: cpu_accel_proto <scenario>.
#include "cpu_accel_proto.hpp"

#include <cstdio>
#include <cstring>
#include <string>

using namespace malum::cpu_accel;

namespace {

int g_fail = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);              \
            ++g_fail;                                                             \
        }                                                                         \
    } while (0)

const Framebuffer kFb{0x9c000000ull, 1920ull * 1080 * 4, 1920, 1080, 1920 * 4, 1};

uint32_t scalar(uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t &nout) {
    Call c{sel, in, nin, out, nout, nullptr, 0};
    const uint32_t rc = dispatch(c, kFb);
    nout = c.nout;
    return rc;
}

void passes_the_plugin_probe() {
    MalumGpuInfo info;
    std::memset(&info, 0xff, sizeof(info));
    Call c{MALUM_GPU_INFO, nullptr, 0, nullptr, 0, &info, sizeof(info)};
    CHECK(dispatch(c, kFb) == kSuccess);
    // iokit_probe.h: size == sizeof, ver == 71, iprev and total_qpus non-zero
    CHECK(c.struct_out_size == sizeof(info) && info.ver == 71 && info.iprev && info.total_qpus);
    CHECK(info.fb_blits == 0 && info.self_test_pass == 0);  // the rest is zeroed, not left as it was
    uint64_t q[6];
    uint32_t n = 6;
    CHECK(scalar(MALUM_QUERY_QUEUE, nullptr, 0, q, n) == kSuccess && n == MALUM_QUEUE_WORDS);
    for (uint64_t w : q) CHECK(w == 0);
    MalumGpuInfo small;
    Call s{MALUM_GPU_INFO, nullptr, 0, nullptr, 0, &small, sizeof(small) - 1};
    CHECK(dispatch(s, kFb) == kBadArgument);
}

void describes_the_framebuffer() {
    uint64_t info[5];
    uint32_t n = 5;
    CHECK(scalar(MALUM_FRAMEBUFFER_INFO, nullptr, 0, info, n) == kSuccess && n == 5);
    // display.h malum_display_mode: [1..4] non-zero and 32-bit, stride >= 4 * width, size >= stride * height
    for (unsigned i = 1; i < 5; ++i) CHECK(info[i] && info[i] <= UINT32_MAX);
    CHECK(info[3] >= 4 * info[1] && info[4] >= info[3] * info[2]);
    CHECK(info[1] == 1920 && info[2] == 1080 && info[0] == 1);
    n = 4;
    CHECK(scalar(MALUM_FRAMEBUFFER_INFO, nullptr, 0, info, n) == kBadArgument);
    uint64_t phys = 0, size = 0;
    CHECK(memory_for_type(MALUM_FB_PRIMARY, true, kFb, phys, size) == kSuccess && phys == kFb.phys &&
          size == kFb.size);
    CHECK(memory_for_type(MALUM_FB_PRIMARY, false, kFb, phys, size) == kNotPrivileged);
    CHECK(memory_for_type(MALUM_FB_BACK, true, kFb, phys, size) == kNotFound);
    CHECK(memory_for_type(7, true, kFb, phys, size) == kNotFound);  // a buffer handle: none exist
    Framebuffer short_fb = kFb;
    short_fb.size = kFb.size - 4;  // a buffer that cannot hold stride * height
    CHECK(memory_for_type(MALUM_FB_PRIMARY, true, short_fb, phys, size) == kNotFound);
    Framebuffer none{};
    CHECK(memory_for_type(MALUM_FB_PRIMARY, true, none, phys, size) == kNotFound);
    n = 5;
    CHECK(scalar(MALUM_FRAMEBUFFER_INFO, nullptr, 0, info, n) == kSuccess);
    Call c{MALUM_FRAMEBUFFER_INFO, nullptr, 0, info, 5, nullptr, 0};
    CHECK(dispatch(c, none) == kNotFound);
}

void refuses_gpu_work() {
    const uint32_t refused[] = {MALUM_SET_CLOCKS,   MALUM_CREATE_BUFFER,         MALUM_RELEASE_BUFFER,
                                MALUM_SUBMIT_TFU,   MALUM_SUBMIT_CL,             MALUM_SUBMIT_CSD,
                                MALUM_SYNC_BUFFER,  MALUM_IMPORT_SURFACE,        MALUM_FRAMEBUFFER_VA,
                                MALUM_SUBMIT_BATCH, MALUM_ACQUIRE_SCANOUT,       MALUM_FLIP_SCANOUT,
                                MALUM_ENABLE_DISPLAY_SWAPS, MALUM_REGISTER_SCANOUT_CONVERSION,
                                MALUM_DIRECT_SCANOUT, 99};
    for (uint32_t sel : refused) {
        const uint64_t in[3] = {4096, 0, 0};
        uint64_t out[3] = {7, 7, 7};
        uint32_t n = 3;
        CHECK(scalar(sel, in, 1, out, n) == kUnsupported);
        CHECK(n == 0);
    }
}

void waits_only_for_nothing() {
    const uint64_t zero[2] = {0, 0}, one[2] = {1, 0};
    uint64_t out[6];
    uint32_t n = 6;
    CHECK(scalar(MALUM_WAIT_SEQNO, zero, 2, out, n) == kSuccess && n == 6);
    n = 6;
    CHECK(scalar(MALUM_WAIT_SEQNO, one, 2, out, n) == kBadArgument);
    n = 6;
    CHECK(scalar(MALUM_WAIT_SEQNO, nullptr, 0, out, n) == kBadArgument);
}

}  // namespace

void desktop_takes_the_screen() {
    CHECK(desktop_takes_screen(0xFB00u, kSuccess, 88u));   // WindowServer mapped the primary framebuffer
    CHECK(!desktop_takes_screen(0xFB00u, kSuccess, 0u));   // root (a tool) leaves the console on
    CHECK(!desktop_takes_screen(0xFB00u, kNotPrivileged, 88u));
    CHECK(!desktop_takes_screen(0xFB01u, kSuccess, 88u));  // only the primary buffer is the screen
    CHECK(kHvcScreenConsoleOff == 0x7777000aull);
    if (!g_fail) std::puts("desktop_takes_the_screen PASS");
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const std::string s = argv[1];
    if (s == "passes_the_plugin_probe") passes_the_plugin_probe();
    else if (s == "describes_the_framebuffer") describes_the_framebuffer();
    else if (s == "refuses_gpu_work") refuses_gpu_work();
    else if (s == "waits_only_for_nothing") waits_only_for_nothing();
    else if (s == "desktop_takes_the_screen") desktop_takes_the_screen();
    else return 2;
    if (g_fail) return 1;
    std::printf("%s PASS\n", s.c_str());
    return 0;
}
