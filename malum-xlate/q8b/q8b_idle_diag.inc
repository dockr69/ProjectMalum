/* Q8B EL2 stub, diagnostic builds only (build_q8b.py --idle-diag): says where XNU hangs.
 * 1. EL2's own timer interrupts XNU every few seconds, whatever XNU masks, and prints where it is.
 * 2. XNU's idle WFI traps here (HCR_EL2.TWI) and is waited out by polling. If its virtual timer expired a second
 * ago, or nothing at all happened for ten, the state of the timer and the interrupt controller is printed.
 * Included by malum_el2.c after the console; needs the GIC relay. */
#define IDLE_DIAG_REPORTS 4U
#define SAMPLE_REPORTS 12U
#define SAMPLE_SECONDS 2ULL
#define SAMPLE_FRAMES 14U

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

static void sample_arm(void) {
    uint64_t hz;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    __asm__ volatile("msr cnthp_tval_el2, %0\n msr cnthp_ctl_el2, %1\n isb" ::"r"(hz * SAMPLE_SECONDS), "r"(1ULL));
}

/* Physical address of an EL1 kernel address, 0 if it is not mapped. */
static uint64_t sample_translate(uint64_t va) {
    uint64_t par;
    __asm__ volatile("at s1e1r, %1\n isb\n mrs %0, par_el1" : "=r"(par) : "r"(va));
    return (par & 1ULL) ? 0 : (par & 0x0000fffffffff000ULL) | (va & 0xfffULL);
}

static int sample_read64(uint64_t va, uint64_t *v) {
    const uint64_t pa = (va & 7ULL) ? 0 : sample_translate(va);
    if (pa < g_handoff.phys_base || pa >= g_handoff.phys_base + g_handoff.mem_size) return 0;
    __asm__ volatile("dc civac, %0\n dsb sy" ::"r"(pa) : "memory"); /* EL2 reads with its MMU off */
    *v = *(volatile uint64_t *)pa;
    return 1;
}

/* INTID 26, EL2's timer: where XNU is, its last EL1 exception and its call chain. */
static void sample_print(const TrapFrame *tf) {
    static uint32_t reports;
    if (reports++ >= SAMPLE_REPORTS) {
        __asm__ volatile("msr cnthp_ctl_el2, xzr\n isb");
        return;
    }
    uint64_t esr, elr, far, par;
    __asm__ volatile("mrs %0, esr_el1" : "=r"(esr));
    __asm__ volatile("mrs %0, elr_el1" : "=r"(elr));
    __asm__ volatile("mrs %0, far_el1" : "=r"(far));
    __asm__ volatile("mrs %0, par_el1" : "=r"(par));
    con_lock();
    uart_puts("\n" EL2_TAG "SAMPLE PC=");
    uart_hex(tf->elr);
    uart_puts(" SPSR=");
    uart_hex(tf->spsr);
    uart_puts(" EL1: ESR=");
    uart_hex(esr);
    uart_puts(" ELR=");
    uart_hex(elr);
    uart_puts(" FAR=");
    uart_hex(far);
    uart_puts("\n" EL2_TAG "SAMPLE x0-x3, x8=");
    for (uint32_t i = 0; i < 5u; ++i) {
        uart_hex(tf->x[i < 4u ? i : 8u]);
        uart_puts(" ");
    }
    uart_puts("\n" EL2_TAG "SAMPLE LR=");
    uart_hex(tf->x[30]);
    uint64_t fp = tf->x[29], next, lr;
    for (uint32_t i = 0; i < SAMPLE_FRAMES && sample_read64(fp, &next) && sample_read64(fp + 8ULL, &lr); ++i) {
        uart_puts(" ");
        uart_hex(lr);
        if (next <= fp) break;
        fp = next;
    }
    uart_puts("\n");
    con_unlock();
    __asm__ volatile("msr par_el1, %0" ::"r"(par));
    sample_arm();
}

#define SC8280XP_GICR 0x17a60000ULL
#define SC8280XP_GICD 0x17a00000ULL
#define QEMU_VIRT_GICR 0x080a0000ULL
#define QEMU_VIRT_GICD 0x08000000ULL

/* Fires EL2's timer after 10 ms with interrupts masked and reports whether the CPU sees it (ISR_EL1.I). */
static int irq_self_test(const char *what, uint64_t cpu) {
    struct mq8b_vgic_state s;
    uint64_t hz, start, now, isr = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    __asm__ volatile("msr cnthp_tval_el2, %0\n msr cnthp_ctl_el2, %1\n isb" ::"r"(hz / 100ULL), "r"(1ULL));
    __asm__ volatile("mrs %0, cntpct_el0" : "=r"(start));
    do {
        __asm__ volatile("isb\n mrs %0, isr_el1" : "=r"(isr));
        __asm__ volatile("mrs %0, cntpct_el0" : "=r"(now));
    } while (!(isr & 0xc0ULL) && now - start < hz / 10ULL);
    mq8b_vgic_read_state((uint32_t)cpu, &s);
    uart_puts(EL2_TAG "SELFTEST ");
    uart_puts(what);
    uart_puts((isr & 0xc0ULL) ? ": interrupt arrives, ISR=" : ": NO interrupt, ISR=");
    uart_hex(isr);
    uart_puts("\n");
    q8b_gic_state_print("SELFTEST", &s);
    __asm__ volatile("msr cnthp_ctl_el2, xzr\n isb");
    return (isr & 0xc0ULL) != 0;
}

/* Before XNU: does the GIC deliver at all? If not, enables Non-secure Group 1 in the distributor and tries again. */
static void diag_start(uint64_t cpu) {
    const uint64_t gicd = g_handoff.gicr_base == SC8280XP_GICR    ? SC8280XP_GICD
                          : g_handoff.gicr_base == QEMU_VIRT_GICR ? QEMU_VIRT_GICD
                                                                  : 0;
    mq8b_vgic_enable_hyp_timer((uint32_t)cpu);
    con_lock();
    if (gicd) {
        uart_puts(EL2_TAG "SELFTEST GICD_CTLR=");
        uart_hex(mmio_read32(gicd));
        uart_puts(" TYPER=");
        uart_hex(mmio_read32(gicd + 4ULL));
        uart_puts("\n");
    }
    if (!irq_self_test("as found", cpu) && gicd) {
        mmio_write32(gicd, mmio_read32(gicd) | 0x10u); /* ARE_NS */
        mmio_write32(gicd, mmio_read32(gicd) | 0x02u); /* EnableGrp1A */
        uart_puts(EL2_TAG "SELFTEST GICD_CTLR now ");
        uart_hex(mmio_read32(gicd));
        uart_puts("\n");
        irq_self_test("distributor on", cpu);
    }
    con_unlock();
    sample_arm();
}
