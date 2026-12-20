/* The two Qualcomm SCM (TrustZone) calls the EL2 stub passes on for XNU: the GPU SMMU aperture (Linux
 * qcom_scm_set_gpu_smmu_aperture, called by adreno_hw_init before the CP may switch page tables itself) and the
 * availability query for exactly that call. Every other SMC from EL1 stays refused, as before.
 *
 * Encoding from Linux drivers/firmware/qcom (qcom_scm.h, qcom_scm.c, qcom_scm-smc.c, mainline, read
 * 2026-12-20): SCM_SMC_FNID(svc, cmd) = svc << 8 | cmd; x0 = ARM_SMCCC_CALL_VAL(STD_CALL, SMC_64, OWNER_SIP,
 * fnid); x1 = arginfo (QCOM_SCM_ARGS(n) = n for value arguments); x2..x5 = args[0..3].
 *   aperture:  svc QCOM_SCM_SVC_MP 0x0c, cmd QCOM_SCM_MP_CP_SMMU_APERTURE_ID 0x1b, 4 args:
 *              0xffff0000 | context_bank (bits 7:0), 0xffffffff, 0xffffffff, 0xffffffff
 *   available: svc QCOM_SCM_SVC_INFO 0x06, cmd QCOM_SCM_INFO_IS_CALL_AVAIL 0x01, 1 arg:
 *              fnid(0x0c, 0x1b) | OWNER_SIP << 24; the answer is a1 != 0 with a0 == 0
 * A standard call may come back QCOM_SCM_INTERRUPTED (1): it is re-issued with x0 = 1 and the x6 the secure
 * side returned (the QCOM_A6 quirk). Board evidence open. */
#ifndef Q8B_SCM_H
#define Q8B_SCM_H

#include <stdint.h>

#define Q8B_SCM_FID_IS_AVAIL 0x42000601ull
#define Q8B_SCM_FID_GPU_APERTURE 0x42000c1bull
#define Q8B_SCM_APERTURE_QUERY_ARG 0x02000c1bull
#define Q8B_SCM_INTERRUPTED 1ull
#define Q8B_SCM_MAX_RESUMES 1000u

/* x[0..5] as XNU passed them: nonzero when the stub may pass the call on unchanged. */
static inline int q8b_scm_allowed(const uint64_t *x) {
    if (x[0] == Q8B_SCM_FID_IS_AVAIL)
        return x[1] == 1u && x[2] == Q8B_SCM_APERTURE_QUERY_ARG;
    if (x[0] == Q8B_SCM_FID_GPU_APERTURE)
        return x[1] == 4u && (x[2] & ~0xffull) == 0xffff0000ull && x[3] == 0xffffffffull &&
               x[4] == 0xffffffffull && x[5] == 0xffffffffull;
    return 0;
}

#if defined(__aarch64__) && !defined(Q8B_SCM_HOST_TEST)
/* Issues an allowed call from EL2 and writes a0..a3 back into x[0..3]. */
static inline void q8b_scm_forward(uint64_t *x) {
    uint64_t a0 = x[0], a6 = 0;
    for (uint32_t n = 0; n <= Q8B_SCM_MAX_RESUMES; ++n) {
        register uint64_t r0 __asm__("x0") = a0;
        register uint64_t r1 __asm__("x1") = x[1];
        register uint64_t r2 __asm__("x2") = x[2];
        register uint64_t r3 __asm__("x3") = x[3];
        register uint64_t r4 __asm__("x4") = x[4];
        register uint64_t r5 __asm__("x5") = x[5];
        register uint64_t r6 __asm__("x6") = a6;
        register uint64_t r7 __asm__("x7") = 0;
        __asm__ volatile("smc #0"
                         : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r5), "+r"(r6), "+r"(r7)
                         :
                         : "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "memory");
        if (r0 != Q8B_SCM_INTERRUPTED) {
            x[0] = r0;
            x[1] = r1;
            x[2] = r2;
            x[3] = r3;
            return;
        }
        a0 = Q8B_SCM_INTERRUPTED;
        a6 = r6;
    }
    x[0] = (uint64_t)-1LL; /* never finished resuming */
}
#endif

#endif
