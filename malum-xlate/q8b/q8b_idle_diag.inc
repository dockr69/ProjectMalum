/* Q8B EL2 stub, diagnostic builds only (build_q8b.py --idle-diag): says where XNU hangs.
 * 1. EL2's own timer interrupts XNU every few seconds, whatever XNU masks, and prints where it is.
 * 2. XNU's idle WFI traps here (HCR_EL2.TWI) and is waited out by polling. If its virtual timer expired a second
 * ago, or nothing at all happened for ten, the state of the timer and the interrupt controller is printed.
 * Included by malum_el2.c after the console; needs the GIC relay. */
#define IDLE_DIAG_REPORTS 4U
#define SAMPLE_REPORTS 30U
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

#define DIAG_WAIT_SECONDS 14ULL

/* Reads one word of every 16 KiB page XNU gets and writes it back: a page the firmware protects stops the board
 * here, with the last printed GiB and one dot per 128 MiB, and not somewhere inside XNU. */
static void diag_touch_memory(void) {
    const uint64_t end = g_handoff.phys_base + g_handoff.mem_size;
    uart_puts(EL2_TAG "MEMTEST from ");
    uart_hex(g_handoff.phys_base);
    uart_puts(" to ");
    uart_hex(end);
    for (uint64_t pa = g_handoff.phys_base; pa < end; pa += 0x4000ULL) {
        if (pa == g_handoff.phys_base || !(pa & 0x3fffffffULL)) {
            uart_puts("\n" EL2_TAG "MEMTEST ");
            uart_hex(pa);
            uart_puts(" ");
        }
        if (!(pa & 0x7ffffffULL)) uart_putc('.');
        volatile uint64_t *p = (volatile uint64_t *)pa;
        *p = *p;
        __asm__ volatile("dsb sy");
    }
    uart_puts("\n" EL2_TAG "MEMTEST done\n");
}

/* Waits past the 10 s after ExitBootServices at which the board stopped, to tell a time limit from XNU's doing. */
static void diag_wait(void) {
    uint64_t hz, start, now;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    __asm__ volatile("isb\n mrs %0, cntpct_el0" : "=r"(start));
    for (uint64_t s = 1; s <= DIAG_WAIT_SECONDS; ++s) {
        do {
            __asm__ volatile("isb\n mrs %0, cntpct_el0" : "=r"(now));
        } while (now - start < s * hz);
        uart_puts(EL2_TAG "WAIT s=");
        uart_hex(s);
        uart_puts("\n");
    }
}

/* Before XNU: does the GIC deliver at all? */
static void diag_start(uint64_t cpu) {
    mq8b_vgic_enable_hyp_timer((uint32_t)cpu);
    con_lock();
    irq_self_test("before XNU", cpu);
    if (cpu == 0) {
        diag_touch_memory();
        diag_wait();
    }
    con_unlock();
    sample_arm();
}
