// Host checks for malum-kext/gpu_a690_screen.hpp: who may hand the screen to the GPU, and how large it is.
#include "gpu_a690_screen.hpp"
#include <cstdio>

using namespace malum::a690screen;

#define CHECK(e)                                                                                             \
    do {                                                                                                     \
        if (!(e)) {                                                                                          \
            std::fprintf(stderr, "line %d: %s\n", __LINE__, #e);                                             \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

int main() {
    CHECK(may_import(true, 88, "WindowServer"));
    CHECK(may_import(true, 0, "backend_test"));
    CHECK(!may_import(true, 501, "WindowServer"));
    CHECK(!may_import(true, 88, "WindowServerX"));
    CHECK(!may_import(true, 88, "other"));
    CHECK(!may_import(false, 88, "WindowServer")); /* the boot-arg is not set */
    CHECK(!may_import(false, 0, "backend_test"));

    const uint64_t uhd = 15360ull * 2160;
    CHECK(bytes(0xc6200000ull, uhd, 3840, 2160, 15360, 32) == uhd);
    CHECK(bytes(0xc6200000ull, 7680ull * 1080, 1920, 1080, 7680, 32) == 7680ull * 1080);
    CHECK(bytes(0xc6200100ull, uhd, 3840, 2160, 15360, 32) == 0); /* not on a page */
    CHECK(bytes(0, uhd, 3840, 2160, 15360, 32) == 0);
    CHECK(bytes(0xc6200000ull, uhd - 1, 3840, 2160, 15360, 32) == 0);
    CHECK(bytes(0xc6200000ull, uhd, 3840, 2160, 15356, 32) == 0); /* a row is shorter than its pixels */
    CHECK(bytes(0xc6200000ull, uhd, 3840, 2160, 15360, 24) == 0);
    CHECK(bytes(0xc6200000ull, uhd, 0, 2160, 15360, 32) == 0);
    CHECK(bytes(0xc6200000ull, 1ull << 40, 3840, 2160, 15360, 32) == uhd); /* only the picture's rows */
    std::printf("PASS q8b_gpu_screen\n");
    return 0;
}
