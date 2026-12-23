/* Q8B EL2 stub, diagnostic builds only (build_q8b.py --idle-diag): says why XNU's timer does not arrive.
 * XNU's idle WFI traps here (HCR_EL2.TWI) and is waited out by polling. If its virtual timer expired a second
 * ago, or nothing at all happened for ten, the state of the timer and the interrupt controller is printed.
 * Included by malum_el2.c after the console; needs the GIC relay. */
#define IDLE_DIAG_REPORTS 4U

static uint32_t g_idle_reports;

static void idle_diag_print(const char *why, uint64_t elr) {
    struct mq8b_vgic_state s;
    uint64_t ctl, cval, now, isr;
    __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(ctl));
    __asm__ volatile("mrs %0, cntv_cval_el0" : "=r"(cval));
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
    __asm__ volatile("mrs %0, isr_el1" : "=r"(isr));
    mq8b_vgic_read_state((uint32_t)el2_current_cpu(), &s);
    con_lock();
    uart_puts(EL2_TAG "IDLE ");
    uart_puts(why);
    uart_puts(" ELR=");
    uart_hex(elr);
    uart_puts(" CNTV_CTL=");
    uart_hex(ctl);
    uart_puts(" CVAL=");
    uart_hex(cval);
    uart_puts(" CNTVCT=");
    uart_hex(now);
    uart_puts(" ISR=");
    uart_hex(isr);
    uart_puts("\n");
    q8b_gic_state_print("IDLE", &s);
    con_unlock();
}

/* A trapped WFI (EC 0x01): returns when an interrupt is pending, physical or virtual, or after a report. */
static void idle_diag_wfi(TrapFrame *tf) {
    uint64_t hz, start, now, ctl, cval, isr;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(start));
    for (;;) {
        __asm__ volatile("isb\n mrs %0, isr_el1" : "=r"(isr));
        if ((isr & 0xc0ULL) || mq8b_vgic_virtual_pending()) break;
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
        __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(ctl));
        __asm__ volatile("mrs %0, cntv_cval_el0" : "=r"(cval));
        const int expired = (ctl & 7ULL) == 5ULL && now - cval > hz && now > cval; /* enabled, unmasked, met */
        if (expired || now - start > 10ULL * hz) {
            if (g_idle_reports < IDLE_DIAG_REPORTS) {
                ++g_idle_reports;
                idle_diag_print(expired ? "timer expired, no interrupt" : "nothing for 10 s", tf->elr);
            }
            break;
        }
        __asm__ volatile("yield");
    }
    tf->elr += 4;
}
