/* Leaving the firmware's hypervisor (Gunyah) after ExitBootServices. Qualcomm's firmware runs UEFI at EL1 under
 * Gunyah; Radxa's EnvDxe hands EL2 over at ExitBootServices when BIOS Hypervisor Override = Enabled. Without it the
 * loader issues the same request itself: the SiP SMC Qualcomm's U-Boot uses to exit Gunyah ("mach-snapdragon: Add
 * early EL2 hypervisor switch support": x0 0x02000121, x1 0x23, x2 0, x3 0, x4 1), after which execution continues
 * at the next instruction at EL2. Board evidence still open (spec gate G1). */
#ifndef Q8B_GUNYAH_H
#define Q8B_GUNYAH_H

#include <stdint.h>

static inline uint64_t q8b_current_el(void) {
    uint64_t el;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    return (el >> 2) & 3;
}

static inline void q8b_gunyah_exit(void) {
    register uint64_t x0 __asm__("x0") = 0x02000121u;
    register uint64_t x1 __asm__("x1") = 0x23u;
    register uint64_t x2 __asm__("x2") = 0u;
    register uint64_t x3 __asm__("x3") = 0u;
    register uint64_t x4 __asm__("x4") = 1u;
    __asm__ volatile("smc #0" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4) : : "memory");
}

/* EFI_RUNTIME_SERVICES.ResetSystem (the 11th function after the 24-byte table header), usable after
 * ExitBootServices; type 2 is EfiResetShutdown. Does not return. */
static inline void q8b_reset_system(const void *runtime_services, uint32_t type) {
    typedef void (*reset_fn)(uint32_t type, uint64_t status, uint64_t size, void *data);
    (*(const reset_fn *)((const uint8_t *)runtime_services + 24 + 10 * 8))(type, 0, 0, 0);
    for (;;)
        __asm__ volatile("wfe");
}

#endif
