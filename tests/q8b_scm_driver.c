#define Q8B_SCM_HOST_TEST
#include "q8b/q8b_scm.h"
#include <stdio.h>
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main(void) {
    const uint64_t ap[6] = {0x42000c1b, 4, 0xffff0000, 0xffffffff, 0xffffffff, 0xffffffff};
    const uint64_t q[6] = {0x42000601, 1, 0x02000c1b, 0, 0, 0};
    CHECK(q8b_scm_allowed(ap) && q8b_scm_allowed(q));
    uint64_t x[6];
    for (int i = 0; i < 6; ++i) x[i] = ap[i];
    x[2] = 0xffff0003; CHECK(q8b_scm_allowed(x));          /* another context bank */
    x[2] = 0xfffe0000; CHECK(!q8b_scm_allowed(x));
    x[2] = 0xffff0000; x[1] = 5; CHECK(!q8b_scm_allowed(x));
    x[1] = 4; x[5] = 0; CHECK(!q8b_scm_allowed(x));
    for (int i = 0; i < 6; ++i) x[i] = q[i];
    x[2] = 0x02000601; CHECK(!q8b_scm_allowed(x));          /* asking about any other call */
    const uint64_t psci[6] = {0xc4000003, 0, 0, 0, 0, 0}, other[6] = {0x42000c1c, 4, 0xffff0000, 0xffffffff, 0xffffffff, 0xffffffff};
    CHECK(!q8b_scm_allowed(psci) && !q8b_scm_allowed(other));
    /* the FIDs are the SMCCC encoding of the Linux constants */
    CHECK(Q8B_SCM_FID_GPU_APERTURE == (1ull << 30 | 2ull << 24 | 0x0c << 8 | 0x1b));
    CHECK(Q8B_SCM_FID_IS_AVAIL == (1ull << 30 | 2ull << 24 | 0x06 << 8 | 0x01));
    CHECK(Q8B_SCM_APERTURE_QUERY_ARG == (2ull << 24 | 0x0c << 8 | 0x1b));
    printf("PASS q8b_scm\n");
    return 0;
}
