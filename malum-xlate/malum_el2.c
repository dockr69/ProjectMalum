/* vma2_el2.c — 4-Core SMP EL2 Micro-Hypervisor for macOS 27.2.1 (26B131) vma2 on Cortex-A76
 *
 * Design invariants:
 *   - HCR_EL2.VM = 0 ALWAYS (zero Stage-2 overhead; native EL1 16 KiB hardware MMU).
 *   - On BCM2712 (TARGET_PI5), GIC-400 occasionally stops asserting physical nIRQ after early
 *     boot even while PPI 27 (ARM Virtual Timer) or an SGI is pending in GICC_HPPIR.
 *     We trap EL1 WFI/WFE (HCR_EL2.TWI|TWE) per-CPU and, when EL1 IRQs are unmasked and
 *     ISR_EL1.I == 0 with a real pending PPI 27 or SGI in GIC-400, pulse HCR_EL2.IMO|VI
 *     so EL1 enters its native sleh_irq handler. EL1 clears IMO|VI via HVC 0x77770007 on
 *     sleh_irq entry (or EL2 clears it immediately if a physical IRQ arrives first).
 */
#include <stdint.h>

#ifdef TARGET_Q8B
/* Radxa Dragon Q8B (SC8280XP). Every address comes from the UEFI loader's handoff; see
 * q8b/q8b_abi.h and docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md. */
#include "q8b/q8b_abi.h"
#include "q8b/q8b_fbcon.h"
#include "q8b/q8b_smmu500.h"
#include "q8b/q8b_smmuv3.h"
#include "q8b/q8b_vgic.h"
#endif

#ifdef TARGET_PI5
#ifndef MALUM_UART_BASE
#define MALUM_UART_BASE 0x1c00030000ULL /* RP1 UART0; malum_pack.py --console */
#endif
#define UART_BASE MALUM_UART_BASE
#define GICD_BASE 0x107fff9000ULL
#define GICC_BASE 0x107fffa000ULL
#elif !defined(TARGET_Q8B)
#define UART_BASE 0x09000000ULL
#endif

#ifdef TARGET_Q8B
#define EL2_TAG "[Q8B-EL2] "
#define MAX_CPUS 8
#define EL2_STACK_SIZE 0x4000U /* malum_el2.S EL2_STACK_SIZE */
static struct mq8b_handoff g_handoff;
static struct mq8b_fbcon g_fbcon; /* GOP framebuffer mirror of the console (gate G6 fallback) */
/* Per-CPU EL2 stacks; malum_el2.S points SP at the top of slot N for CPU N. */
uint8_t el2_stacks[MAX_CPUS][EL2_STACK_SIZE] __attribute__((aligned(16)));
#define KERNEL_ENTRY_PA (g_handoff.kernel_entry_pa)
/* Logical CPU n has MPIDR n << shift (DT reg, VMPIDR_EL2 and the firmware's PSCI target alike). */
#define CPU_AFF_SHIFT (g_handoff.cpu_aff_shift)
#define BOOT_ARGS_PA (g_handoff.boot_args_pa)
#else
#define EL2_TAG "[PI5-M27-EL2] "
#define KERNEL_ENTRY_PA (0x43004000ULL + (0x09ed0480ULL - 0x07004000ULL))
#define BOOT_ARGS_PA    0x48280000ULL
#define RAMDISK_PA 0x48400000ULL       /* malum_pack.py RD_PA */
#define RAMDISK_STAGE_PA 0x08000000ULL /* malum_pack.py INITRD_STAGE_PA */
#define MAX_CPUS        4
#endif
#ifndef CPU_AFF_SHIFT
#define CPU_AFF_SHIFT 0U
#endif

#define HCR_FMO   (1ULL << 3)
#define HCR_IMO   (1ULL << 4)
#define HCR_VI    (1ULL << 7)
#define HCR_TWI   (1ULL << 13)
#define HCR_TWE   (1ULL << 14)
#define HCR_TSC   (1ULL << 19)
#define HCR_TIDCP (1ULL << 20)
#define HCR_RW    (1ULL << 31)

#define RAVYN_HVC_EL0_UNHANDLED   0x77770001ULL
#define RAVYN_HVC_EL0_TIER1       0x77770002ULL
#define RAVYN_HVC_BREADCRUMB      0x77770003ULL
#define RAVYN_HVC_TIMER_RELAY_ACK 0x77770007ULL
#define RAVYN_HVC_CONSOLE_PUTC    0x77770008ULL /* Q8B: XNU serial_putc relay, x1 = character */

static volatile uint64_t g_cpu_entry[MAX_CPUS];
static volatile uint64_t g_cpu_ctx[MAX_CPUS];
static volatile uint64_t g_relay_hcr[MAX_CPUS];
static volatile uint32_t g_relay_active[MAX_CPUS];
static volatile uint64_t g_relay_pulses[MAX_CPUS];

#ifdef TARGET_Q8B
/* Iteration bound for polled console waits. One character at 115200 baud takes ~87 us, far below this
 * many MMIO reads; on timeout the console is switched off so a dead UART cannot stall the boot. */
#define CONSOLE_SPIN_LIMIT 1000000U

static inline uint32_t mmio_read32(uint64_t addr) {
    return *(volatile uint32_t *)addr;
}
static inline void mmio_write32(uint64_t addr, uint32_t v) {
    *(volatile uint32_t *)addr = v;
}

/* Polled TX as in Linux qcom_geni_serial_poll_put_char(): the SE stays configured by firmware as a
 * FIFO-mode UART; each character is one UART_START_TX command of length 1. */
static void geni_putc(uint64_t base, char c) {
    mmio_write32(base + 0x618, 1u);       /* SE_GENI_M_IRQ_CLEAR = M_CMD_DONE_EN */
    mmio_write32(base + 0x270, 1u);       /* SE_UART_TX_TRANS_LEN */
    mmio_write32(base + 0x600, 1u << 27); /* SE_GENI_M_CMD0 = UART_START_TX << M_OPCODE_SHFT */
    mmio_write32(base + 0x700, (uint32_t)(unsigned char)c); /* SE_GENI_TX_FIFOn */
    for (uint32_t i = 0; i < CONSOLE_SPIN_LIMIT; ++i) {
        if (mmio_read32(base + 0x610) & 1u) { /* SE_GENI_M_IRQ_STATUS & M_CMD_DONE_EN */
            mmio_write32(base + 0x618, 1u);
            return;
        }
    }
    g_handoff.console_kind = MQ8B_CONSOLE_NONE;
}

static void pl011_putc(uint64_t base, char c) {
    for (uint32_t i = 0; i < CONSOLE_SPIN_LIMIT; ++i) {
        if ((mmio_read32(base + 0x18) & (1u << 5)) == 0u) { /* UARTFR.TXFF clear */
            mmio_write32(base, (uint32_t)(unsigned char)c);
            return;
        }
    }
    g_handoff.console_kind = MQ8B_CONSOLE_NONE;
}

/* Console lock for several CPUs. The stub runs with its MMU off, so its data is Device-nGnRnE and
 * LDXR/STXR or LSE atomics on it are CONSTRAINED UNPREDICTABLE; Lamport's bakery lock needs only
 * ordered loads and stores. Recursive, so a message can hold it across uart_puts/uart_hex calls. */
static volatile uint32_t g_con_choosing[MAX_CPUS];
static volatile uint32_t g_con_ticket[MAX_CPUS];
static volatile uint32_t g_con_owner = MAX_CPUS;
static uint32_t g_con_depth;

static uint32_t con_cpu(void) {
    uint64_t mpidr = 0;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    uint64_t cpu = (mpidr >> CPU_AFF_SHIFT) & 0xffULL;
    return cpu < MAX_CPUS ? (uint32_t)cpu : 0u;
}

static void con_lock(void) {
    uint32_t me = con_cpu();
    if (g_con_owner == me) {
        ++g_con_depth;
        return;
    }
    g_con_choosing[me] = 1u;
    __asm__ volatile("dmb sy" ::: "memory");
    uint32_t max = 0;
    for (uint32_t j = 0; j < MAX_CPUS; ++j)
        max = g_con_ticket[j] > max ? g_con_ticket[j] : max;
    g_con_ticket[me] = max + 1u;
    __asm__ volatile("dmb sy" ::: "memory");
    g_con_choosing[me] = 0u;
    __asm__ volatile("dmb sy" ::: "memory");
    for (uint32_t j = 0; j < MAX_CPUS; ++j) {
        if (j == me) continue;
        while (g_con_choosing[j]) {
        }
        __asm__ volatile("dmb sy" ::: "memory");
        for (;;) {
            uint32_t tj = g_con_ticket[j];
            if (tj == 0u || tj > g_con_ticket[me] || (tj == g_con_ticket[me] && j > me)) break;
        }
    }
    __asm__ volatile("dmb sy" ::: "memory");
    g_con_owner = me;
    g_con_depth = 1u;
}

static void con_unlock(void) {
    if (--g_con_depth != 0u) return;
    g_con_owner = MAX_CPUS;
    __asm__ volatile("dmb sy" ::: "memory");
    g_con_ticket[con_cpu()] = 0u;
    __asm__ volatile("dmb sy" ::: "memory");
}

static void uart_putc(char c) {
    con_lock();
    mq8b_fbcon_putc(&g_fbcon, c);
    if (g_handoff.console_kind == MQ8B_CONSOLE_GENI)
        geni_putc(g_handoff.console_base, c);
    else if (g_handoff.console_kind == MQ8B_CONSOLE_PL011)
        pl011_putc(g_handoff.console_base, c);
    con_unlock();
}
#else
/* One CPU prints at a time on the other targets; expand to nothing so their stubs stay unchanged. */
#define con_lock()
#define con_unlock()

static inline void uart_putc(char c) {
    volatile uint32_t *dr = (volatile uint32_t *)(UART_BASE + 0x00);
    volatile uint32_t *fr = (volatile uint32_t *)(UART_BASE + 0x18);
    while (*fr & (1u << 5)) {}
    *dr = (uint32_t)(unsigned char)c;
}
#endif

static void uart_puts(const char *s) {
    con_lock();
    while (*s) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s++);
    }
    con_unlock();
}

static void uart_hex(uint64_t v) {
    static const char h[] = "0123456789abcdef";
    con_lock();
    uart_puts("0x");
    for (int i = 60; i >= 0; i -= 4) uart_putc(h[(v >> i) & 0xf]);
    con_unlock();
}

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
} TrapFrame;

static uint32_t g_sysreg_logs = 0;
static uint32_t g_hvc_logs = 0;
static uint32_t g_t1_logs = 0;
static uint32_t g_unhandled_el0_logs = 0;

static inline uint64_t el2_current_cpu(void) {
    uint64_t vmpidr = 0;
    __asm__ volatile("mrs %0, vmpidr_el2" : "=r"(vmpidr));
    uint64_t cpu = (vmpidr >> CPU_AFF_SHIFT) & 0xffULL;
    return (cpu < MAX_CPUS) ? cpu : 0ULL;
}

static inline void el2_relay_clear(uint64_t cpu) {
    if (g_relay_active[cpu]) {
        g_relay_active[cpu] = 0u;
        __asm__ volatile("msr hcr_el2, %0\nisb" :: "r"(g_relay_hcr[cpu]) : "memory");
    }
}

#ifdef TARGET_PI5
static inline uint64_t read_cntpct(void) {
    uint64_t v = 0;
    __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_cntfrq(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_cntv_ctl(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, cntv_ctl_el0" : "=r"(v));
    return v;
}

static inline uint64_t read_isr_el1(void) {
    uint64_t v = 0;
    __asm__ volatile("mrs %0, isr_el1" : "=r"(v));
    return v;
}

/* Returns 1 when GIC-400 has a genuine pending PPI 27 (vtimer) or SGI (0..15)
 * on this core while physical nIRQ (ISR_EL1.I) is not being asserted. */
static inline int el2_gic_needs_relay(void) {
    if ((read_isr_el1() & 0x80ULL) != 0ULL) {
        return 0;
    }
    volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;
    uint32_t hppir = gicc[0x018 / 4] & 0x3ffu;
    if (hppir == 27u) {
        return ((read_cntv_ctl() & 7ULL) == 5ULL) ? 1 : 0;
    }
    if (hppir < 16u) {
        return 1;
    }
    return 0;
}

static volatile uint64_t g_wfx_traps[MAX_CPUS];

static void el2_handle_wfx(TrapFrame *tf, uint32_t iss) {
    tf->elr += 4;
    uint64_t cpu = el2_current_cpu();
    g_wfx_traps[cpu]++;
    if (g_relay_active[cpu]) {
        return;
    }

    const int is_wfe = ((iss & 1u) != 0u);
    const int is_idle_wfe = ((tf->spsr & 0xFu) != 0u) && ((tf->spsr & 0x80u) != 0u);
    uint64_t freq = read_cntfrq();
    if (freq == 0ULL) freq = 54000000ULL;
    uint64_t start = read_cntpct();
    /* 0 us for EL0/IRQ-enabled WFE locks, 5 us for EL1 IRQ-masked WFE, 2 ms for WFI */
    uint64_t limit = !is_wfe ? (freq / 500ULL) : (is_idle_wfe ? (freq / 200000ULL) : 0ULL);

    do {
        if ((read_isr_el1() & 0x80ULL) != 0ULL) {
            return; /* Real physical IRQ arrived; let EL1 take it natively. */
        }
        if (el2_gic_needs_relay()) {
            g_relay_active[cpu] = 1u;
            g_relay_pulses[cpu]++;
            __asm__ volatile("msr hcr_el2, %0\nisb"
                             :: "r"(g_relay_hcr[cpu] | HCR_IMO | HCR_VI) : "memory");
            return;
        }
        if (limit == 0ULL) return;
        __asm__ volatile("yield");
    } while ((read_cntpct() - start) < limit);
}
#endif /* TARGET_PI5 */

#ifdef TARGET_Q8B
/* Gate G8 fallback: route this CPU's physical IRQs and FIQs to EL2 and relay them through the virtual CPU
 * interface (q8b/q8b_vgic.h). On failure the CPU keeps native delivery and the reason is printed. */
static void el2_gic_relay_cpu(uint64_t cpu_id, uint64_t hcr) {
    uint64_t mpidr, sre;
    __asm__ volatile("mrs %0, mpidr_el1" : "=r"(mpidr));
    /* SRE must be 1 before IMO/FMO: then virtual Group 0 is signalled as vFIQ (VFIQEn is RES1) */
    __asm__ volatile("mrs %0, S3_0_C12_C12_5" : "=r"(sre));
    __asm__ volatile("msr S3_0_C12_C12_5, %0\nisb" ::"r"(sre | 1ULL));
    const char *err = mq8b_vgic_init_cpu((uint32_t)cpu_id, mpidr, g_handoff.gicr_base, g_handoff.gicr_size,
                                         (int)g_handoff.gic_ds);
    if (!err) {
        hcr |= HCR_IMO | HCR_FMO;
        if (cpu_id < MAX_CPUS) g_relay_hcr[cpu_id] = hcr;
        __asm__ volatile("msr hcr_el2, %0\nisb" ::"r"(hcr) : "memory");
    }
    con_lock();
    uart_puts(EL2_TAG "G8 GIC relay cpu=");
    uart_hex(cpu_id);
    if (err) {
        uart_puts(" OFF: ");
        uart_puts(err);
    } else {
        uart_puts(" on, list registers=");
        uart_hex(mq8b_vgic_list_registers());
        uart_puts(g_handoff.gic_ds ? " (Group 0 physical)" : " (Group 1 only)");
    }
    uart_puts("\n");
    con_unlock();
}
#endif

static void el2_setup_cpu(uint64_t cpu_id) {
    uint64_t midr = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    uint64_t hcr = HCR_RW | HCR_TIDCP | HCR_TSC;
#ifdef TARGET_PI5
    /* Trap WFI & WFE so machine_idle() WFE relays GIC-400 IRQs, while el2_handle_wfx()
     * fast-paths EL0/IRQ-enabled WFE (0 us) and caps EL1 IRQ-masked WFE to 5 us! */
    hcr |= HCR_TWI | HCR_TWE; /* HCR_EL2.VM remains 0 ALWAYS */
#endif
    if (cpu_id < MAX_CPUS) {
        g_relay_hcr[cpu_id] = hcr;
        g_relay_active[cpu_id] = 0u;
    }
    __asm__ volatile("msr hcr_el2, %0" :: "r"(hcr));
    __asm__ volatile("msr cnthctl_el2, %0" :: "r"(3ULL));
    __asm__ volatile("msr cntvoff_el2, %0" :: "r"(0ULL));
    __asm__ volatile("msr cptr_el2, %0" :: "r"(0x33ffULL));
    __asm__ volatile("msr vpidr_el2, %0" :: "r"(midr));
    __asm__ volatile("msr vmpidr_el2, %0" :: "r"(0x80000000ULL | (cpu_id << CPU_AFF_SHIFT)));
#ifdef TARGET_PI5
    /* Enable this core's banked GIC-400 Distributor PPI 27 (vtimer) + SGIs 0..15 & CPU interface
     * so ALL 4 Cortex-A76 cores receive live 54 MHz timer IRQs and IPIs immediately! */
    volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;
    volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;
    gicd[0x080 / 4] = 0xffffffffu;   /* GICD_IGROUPR0 = Group 1 (NS) */
    for (uint32_t i = 0; i < 8u; ++i) gicd[(0x400 / 4) + i] = 0u;
    gicd[0x100 / 4] = 0x0800ffffu;   /* GICD_ISENABLER0 = SGIs 0..15 + PPI 27 */
    gicc[0x008 / 4] = 3u;            /* GICC_BPR */
    gicc[0x004 / 4] = 0xffu;         /* GICC_PMR */
    gicc[0x000 / 4] = 7u;            /* GICC_CTLR = EnableGrp0 | EnableGrp1 (FIQEn=0) */
    __asm__ volatile("dsb sy\nisb" ::: "memory");
#endif
    uint64_t pfr0 = 0;
    __asm__ volatile("mrs %0, id_aa64pfr0_el1" : "=r"(pfr0));
    if (((pfr0 >> 24) & 0xfULL) != 0ULL) {
        /* GICv3 system register interface present */
        __asm__ volatile("msr S3_4_C12_C9_5, %0" :: "r"(0xfULL)); /* ICC_SRE_EL2 */
        __asm__ volatile("msr S3_4_C12_C11_0, %0" :: "r"(0ULL));  /* ICH_HCR_EL2 */
    }
#ifdef TARGET_Q8B
    if (g_handoff.gic_relay) el2_gic_relay_cpu(cpu_id, hcr);
#endif
    __asm__ volatile("msr sctlr_el1, %0" :: "r"(0x30d00800ULL));
    __asm__ volatile("msr cpacr_el1, %0" :: "r"(3ULL << 20));
    __asm__ volatile("isb");
}

#if defined(TARGET_PI5) || defined(TARGET_Q8B)
/* Clean physical address range [pa, pa+len) from CPU0's PIPT L1/L2/L3 caches to PoC
 * so secondary Cortex-A76 cores starting with SCTLR_EL1.M=0 (non-cacheable) see
 * CPU0's ResetHandlerData, CpuDataEntries, cpu_data_t, const_boot_args, and cpu_ttep! */
static void el2_clean_poc_range(uint64_t pa, uint64_t len) {
    uint64_t p = pa & ~63ULL;
    uint64_t end = pa + len;
    while (p < end) {
        __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        p += 64ULL;
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
#endif

#ifdef TARGET_Q8B
/* What a secondary reads with its MMU off before it turns translation on: the same 26B131 kernel
 * objects el2_flush_xnu_smp_handoff() cleans on the Pi 5, as offsets from the kernel image base
 * (Pi 5 PA - 0x43004000): ResetHandlerData, const boot_args, the bootstrap page tables and cpu_ttep,
 * then the CpuDataEntries array and each cpu_data it points to (physical addresses, range-checked). */
#define XNU_ENTRY_OFFSET (0x09ed0480ULL - 0x07004000ULL)
static void el2_flush_xnu_smp_handoff(void) {
    const uint64_t lo = g_handoff.phys_base, hi = g_handoff.phys_base + g_handoff.mem_size;
    const uint64_t kbase = g_handoff.kernel_entry_pa - XNU_ENTRY_OFFSET;
    const uint64_t reset_data_pa = kbase + 0x88c000ULL;
    if (kbase < lo || reset_data_pa + 0x100ULL > hi || kbase + 0x92c100ULL > hi) return;
    el2_clean_poc_range(reset_data_pa, 0x100ULL);
    el2_clean_poc_range(kbase + 0x8a0c40ULL, 0x1000ULL);  /* const boot_args */
    el2_clean_poc_range(kbase + 0x8a4000ULL, 0x20000ULL); /* bootstrap page tables */
    el2_clean_poc_range(kbase + 0x92c000ULL, 0x100ULL);   /* cpu_ttep */
    uint64_t entries_pa = *(volatile uint64_t *)(reset_data_pa + 8ULL);
    if (entries_pa < lo || entries_pa + 0x200ULL > hi) return;
    el2_clean_poc_range(entries_pa, 0x200ULL);
    for (uint32_t i = 0; i < 32u; ++i) {
        uint64_t cd_pa = *(volatile uint64_t *)(entries_pa + (uint64_t)i * 16ULL);
        if (cd_pa >= lo && cd_pa + 0x1000ULL <= hi) el2_clean_poc_range(cd_pa, 0x1000ULL);
    }
}
#endif

#ifdef TARGET_PI5
static void el2_flush_xnu_smp_handoff(void) {
    const uint64_t reset_data_pa = 0x43890000ULL;
    const uint64_t boot_args_pa  = 0x438a4c40ULL;
    const uint64_t boot_pt_pa    = 0x438a8000ULL;
    const uint64_t cpu_ttep_pa   = 0x43930000ULL;

    el2_clean_poc_range(reset_data_pa, 0x100ULL);
    el2_clean_poc_range(boot_args_pa,  0x1000ULL);
    el2_clean_poc_range(boot_pt_pa,    0x20000ULL);
    el2_clean_poc_range(cpu_ttep_pa,   0x100ULL);

    uint64_t entries_pa = *(volatile uint64_t *)(reset_data_pa + 8ULL);
    if (entries_pa >= 0x40000000ULL && entries_pa < 0x200000000ULL) {
        el2_clean_poc_range(entries_pa, 0x200ULL);
        for (uint32_t i = 0; i < 32u; ++i) {
            uint64_t cd_pa = *(volatile uint64_t *)(entries_pa + (uint64_t)i * 16ULL);
            if (cd_pa >= 0x40000000ULL && cd_pa < 0x200000000ULL) {
                el2_clean_poc_range(cd_pa, 0x1000ULL);
            }
        }
    }
}
#endif

extern void el2_secondary_trampoline(void);

static inline uint64_t psci_smc4(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    register uint64_t x0 __asm__("x0") = a0;
    register uint64_t x1 __asm__("x1") = a1;
    register uint64_t x2 __asm__("x2") = a2;
    register uint64_t x3 __asm__("x3") = a3;
    __asm__ volatile("smc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3) : "memory");
    return x0;
}

void el2_handle_unhandled(TrapFrame *tf);

void el2_handle_irq(TrapFrame *tf) {
    uint64_t cpu = el2_current_cpu();
#ifdef TARGET_Q8B
    if (g_handoff.gic_relay) {
        mq8b_vgic_handle((uint32_t)cpu, 0);
        return;
    }
#endif
    if (g_relay_active[cpu]) {
        /* Physical IRQ arrived during the brief IMO|VI handoff window:
         * drop IMO|VI and return to EL1 so hardware delivers the IRQ natively. */
        el2_relay_clear(cpu);
        return;
    }
    el2_handle_unhandled(tf);
}

#ifdef TARGET_Q8B
static uint32_t g_fiq_logs;

/* Physical FIQ from EL1 (malum_el2.S): only with the relay on, which sets HCR_EL2.FMO. */
void el2_handle_fiq(TrapFrame *tf) {
    if (!g_handoff.gic_relay) {
        el2_handle_unhandled(tf);
        return;
    }
    if (g_handoff.gic_ds) {
        mq8b_vgic_handle((uint32_t)el2_current_cpu(), 1);
        return;
    }
    /* DS = 0: Group 0 and Secure Group 1 FIQs belong to EL3, and Non-secure code cannot acknowledge them
     * (ICC_IAR0 may even trap to EL3). They reach EL2 only if SCR_EL3.FIQ = 0. A one-off is ignored; a
     * level-triggered one returns at once and would freeze the CPU silently, so stop with a reason. */
    if (++g_fiq_logs == 1u) {
        con_lock();
        uart_puts(EL2_TAG "G8 unexpected Secure FIQ at EL2, ignored\n");
        con_unlock();
    }
    if (g_fiq_logs >= 0x10000u) {
        con_lock();
        uart_puts(EL2_TAG
                  "G8 FATAL: Secure FIQs keep reaching EL2 (SCR_EL3.FIQ = 0?); the GIC relay cannot run "
                  "here. Rebuild the bundle with --gic-relay off\n");
        con_unlock();
        for (;;)
            __asm__ volatile("wfe");
    }
}
#endif

void el2_handle_sync(TrapFrame *tf) {
    uint64_t esr = 0, far = 0;
    __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    uint32_t ec  = (uint32_t)((esr >> 26) & 0x3f);
    uint32_t iss = (uint32_t)(esr & 0x1ffffff);

#ifdef TARGET_PI5
    if (ec == 0x01u) {
        el2_handle_wfx(tf, iss);
        return;
    }
#endif

    if (ec == 0x18u) {
        uint32_t is_read = iss & 1u;
        uint32_t rt      = (iss >> 5) & 31u;
#ifdef TARGET_Q8B
        /* With HCR_EL2.IMO = 1 XNU's ICC_SGI1R_EL1 writes (IPIs) trap here */
        if (g_handoff.gic_relay && mq8b_vgic_trap_sgi(iss, rt < 31 ? tf->x[rt] : 0ULL)) {
            tf->elr += 4;
            return;
        }
#endif
        if (g_sysreg_logs < 24) {
            g_sysreg_logs++;
            uart_puts("[EL2 SYSREG] ");
            uart_puts(is_read ? "MRS " : "MSR ");
            uart_hex(iss); uart_puts(" @ "); uart_hex(tf->elr); uart_puts("\n");
        }
        if (is_read && rt < 31) tf->x[rt] = 0;
        tf->elr += 4;
        return;
    }

    if (ec == 0x16u || ec == 0x17u) {
        uint64_t fid = tf->x[0];
        if (fid == RAVYN_HVC_TIMER_RELAY_ACK) {
            el2_relay_clear(el2_current_cpu());
            tf->x[0] = 0ULL;
        } else if (fid == 0xc4000003ULL) {
            /* PSCI_CPU_ON(target_mpidr, entry_pa, context_id) */
            uint64_t target = (tf->x[1] >> CPU_AFF_SHIFT) & 0xffULL;
            uint64_t entry  = tf->x[2];
            uint64_t ctx    = tf->x[3];
            con_lock();
            uart_puts("[EL2 SMP] PSCI_CPU_ON cpu="); uart_hex(target);
            uart_puts(" entry="); uart_hex(entry);
            uart_puts(" ctx="); uart_hex(ctx); uart_puts("\n");
            con_unlock();
            if (target > 0 && target < MAX_CPUS) {
                g_cpu_ctx[target] = ctx;
                __asm__ volatile("dmb ishst" ::: "memory");
                g_cpu_entry[target] = entry;
                __asm__ volatile("dsb ishst" ::: "memory");
                /* Wake secondary CPU via firmware/QEMU PSCI SMC into our EL2 trampoline */
                __asm__ volatile("dc civac, %0\ndc civac, %1\ndsb sy"
                                 :: "r"(&g_cpu_ctx[target]), "r"(&g_cpu_entry[target]) : "memory");
#ifdef TARGET_PI5
                el2_flush_xnu_smp_handoff();
                uint64_t psci_mpidr = target << 8; /* BCM2712 Cortex-A76 uses Aff1 = core ID */
#elif defined(TARGET_Q8B)
                /* The secondary starts XNU's reset path with SCTLR_EL1.M=0, so the data it reads must be
                 * at PoC. */
                el2_flush_xnu_smp_handoff();
                uint64_t psci_mpidr = target << CPU_AFF_SHIFT; /* SC8280XP: Aff1 = core */
#else
                uint64_t psci_mpidr = target;
#endif
                uint64_t rc = psci_smc4(0xc4000003ULL, psci_mpidr,
                                        (uint64_t)(uintptr_t)el2_secondary_trampoline, target);
                con_lock();
                uart_puts("[EL2 SMP] smc PSCI_CPU_ON rc="); uart_hex(rc); uart_puts("\n");
                con_unlock();
                __asm__ volatile("sev" ::: "memory");
                tf->x[0] = (rc == 0 || rc == (uint64_t)-4LL) ? 0ULL : rc;
            } else {
                tf->x[0] = (uint64_t)-2LL; /* INVALID_PARAMETERS */
            }
#ifdef TARGET_Q8B
        } else if (fid == RAVYN_HVC_CONSOLE_PUTC) {
            uart_putc((char)(tf->x[1] & 0xffU));
            tf->x[0] = 0ULL;
#endif
        } else if (fid == RAVYN_HVC_BREADCRUMB) {
            uart_puts("[BREADCRUMB] id="); uart_hex(tf->x[1]);
            uart_puts(" a0="); uart_hex(tf->x[2]);
            uart_puts(" a1="); uart_hex(tf->x[3]); uart_puts("\n");
            tf->x[0] = 0ULL;
        } else if (fid == RAVYN_HVC_EL0_TIER1) {
            if (g_t1_logs < 12) {
                g_t1_logs++;
                uart_puts("[EL1-(e) TIER1] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" page_rewrites="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if (fid == RAVYN_HVC_EL0_UNHANDLED) {
            if (g_unhandled_el0_logs < 24) {
                g_unhandled_el0_logs++;
                uart_puts("[EL1-(e) UNHANDLED EL0] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" pa="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if ((fid & 0xffff0000ULL) == 0xc1000000ULL) {
            tf->x[0] = 0ULL;
        } else if (fid == 0x84000008ULL || fid == 0x84000009ULL) {
            /* PSCI SYSTEM_OFF / SYSTEM_RESET: advertised by PSCI_FEATURES below, so they
             * must actually reach firmware. On success neither call returns. */
            uart_puts(fid == 0x84000008ULL ? "[EL2] PSCI SYSTEM_OFF\n" : "[EL2] PSCI SYSTEM_RESET\n");
            tf->x[0] = psci_smc4(fid, 0ULL, 0ULL, 0ULL);
        } else if (fid == 0x84000000ULL) {
            tf->x[0] = 0x00010001ULL; /* PSCI 1.1 */
        } else if (fid == 0x8400000aULL) {
            tf->x[0] = (tf->x[1] == 0xc4000003ULL || tf->x[1] == 0x84000008ULL ||
                        tf->x[1] == 0x84000009ULL) ? 0ULL : (uint64_t)-1LL;
        } else {
            if (g_hvc_logs < 8) {
                g_hvc_logs++;
                uart_puts("[EL2 HVC/SMC] fid="); uart_hex(fid);
                uart_puts(" @ "); uart_hex(tf->elr); uart_puts("\n");
            }
            tf->x[0] = (uint64_t)-1LL;
        }
        if (ec == 0x17u) tf->elr += 4;
        return;
    }

#ifdef TARGET_Q8B
    if (ec == 0x09u) {
        /* HCR_EL2.API = 0 traps PAuth instructions on cores with FEAT_PAuth (gate G3). */
        uart_puts("\n[Q8B-EL2] PAuth instruction trapped (gate G3) ELR=");
        uart_hex(tf->elr);
        uart_puts("\n");
        for (;;)
            __asm__ volatile("wfe");
    }
#endif
    uart_puts("\n[EL2 UNEXPECTED SYNC] EC="); uart_hex(ec);
    uart_puts(" ESR="); uart_hex(esr);
    uart_puts(" ELR="); uart_hex(tf->elr);
    uart_puts(" FAR="); uart_hex(far); uart_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

void el2_handle_unhandled(TrapFrame *tf) {
    uint64_t esr = 0, far = 0;
    __asm__ volatile("mrs %0, esr_el2" : "=r"(esr));
    __asm__ volatile("mrs %0, far_el2" : "=r"(far));
    uart_puts("\n[EL2 UNHANDLED] ESR="); uart_hex(esr);
    uart_puts(" ELR="); uart_hex(tf->elr);
    uart_puts(" FAR="); uart_hex(far); uart_puts("\n");
    for (;;) __asm__ volatile("wfe");
}

extern void enter_el1_kernel(uint64_t entry_pa, uint64_t x0_arg);

#ifdef MALUM_EL2_RAMDISK_CHECK
static uint64_t apfs_fletcher64(const volatile uint32_t *blk) {
    uint64_t s1 = 0, s2 = 0;
    for (int i = 2; i < 1024; ++i) {
        s1 = (s1 + blk[i]) % 0xFFFFFFFFULL;
        s2 = (s2 + s1) % 0xFFFFFFFFULL;
    }
    uint64_t c1 = 0xFFFFFFFFULL - ((s1 + s2) % 0xFFFFFFFFULL);
    uint64_t c2 = 0xFFFFFFFFULL - ((s1 + c1) % 0xFFFFFFFFULL);
    return (c2 << 32) | c1;
}

/* Verify the ramdisk's APFS container superblock (Fletcher-64) at the firmware's load address
 * and after stage 1 copied it, and report where the two first differ. */
static void el2_check_ramdisk(void) {
    const volatile uint32_t *src = (const volatile uint32_t *)RAMDISK_STAGE_PA;
    const volatile uint32_t *dst = (const volatile uint32_t *)RAMDISK_PA;
    if (dst[8] != 0x4253584EU) return; /* no "NXSB" at +32: no ramdisk staged */
    uart_puts("[PI5-M27-EL2] Ramdisk NXSB cksum stored=");
    uart_hex(dst[0] | ((uint64_t)dst[1] << 32));
    uart_puts(" staged=");
    uart_hex(apfs_fletcher64(src));
    uart_puts(" copied=");
    uart_hex(apfs_fletcher64(dst));
    uart_puts("\n");
    uint64_t diffs = 0, first = ~0ULL;
    for (uint64_t i = 0; i < 1024; ++i) {
        if (src[i] != dst[i]) {
            if (first == ~0ULL) first = i;
            ++diffs;
        }
    }
    if (first != ~0ULL) {
        uart_puts("[PI5-M27-EL2] Ramdisk copy differs: words=");
        uart_hex(diffs);
        uart_puts(" first@");
        uart_hex(first * 4);
        uart_puts(" staged=");
        uart_hex(src[first]);
        uart_puts(" copied=");
        uart_hex(dst[first]);
        uart_puts("\n");
    }
}
#endif

void el2_secondary_main(uint64_t cpu_id) {
    if (cpu_id >= MAX_CPUS) { for (;;) __asm__ volatile("wfe"); }
    while (g_cpu_entry[cpu_id] == 0) {
        __asm__ volatile("wfe" ::: "memory");
    }
    __asm__ volatile("dmb ish" ::: "memory");
    uint64_t entry = g_cpu_entry[cpu_id];
    uint64_t ctx   = g_cpu_ctx[cpu_id];
    el2_setup_cpu(cpu_id);
    con_lock();
    uart_puts("[EL2 SMP] Secondary CPU online -> EL1 cpu="); uart_hex(cpu_id); uart_puts("\n");
    con_unlock();
    enter_el1_kernel(entry, ctx);
}

void el2_main(void);

#ifdef TARGET_Q8B
/* Gate G7: the APSS watchdog in the kpss-wdt register layout (Linux drivers/watchdog/qcom-wdt.c). */
#define WDT_EN 0x08U
#define WDT_STS 0x0cU
#define WDT_BARK_TIME 0x10U
#define WDT_BITE_TIME 0x14U

static void q8b_watchdog(void) {
    uint64_t base = g_handoff.wdt_base;
    if (g_handoff.wdt_mode == MQ8B_WDT_NONE) return;
    uart_puts("[Q8B-EL2] G7 watchdog EN=");
    uart_hex(mmio_read32(base + WDT_EN));
    uart_puts(" STS=");
    uart_hex(mmio_read32(base + WDT_STS));
    uart_puts(" BARK=");
    uart_hex(mmio_read32(base + WDT_BARK_TIME));
    uart_puts(" BITE=");
    uart_hex(mmio_read32(base + WDT_BITE_TIME));
    if (g_handoff.wdt_mode == MQ8B_WDT_DISABLE) {
        mmio_write32(base + WDT_EN, 0u); /* qcom_wdt_stop() */
        uart_puts(" -> disabled, EN=");
        uart_hex(mmio_read32(base + WDT_EN));
    }
    uart_puts("\n");
}


/* Polls until (reg & mask) == want, for at most 10 ms of the system counter. */
static int q8b_poll32(uint64_t addr, uint32_t mask, uint32_t want) {
    uint64_t freq = 0, start = 0, now = 0;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(freq));
    __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(start));
    const uint64_t limit = freq / 100u ? freq / 100u : 1u;
    do {
        if ((mmio_read32(addr) & mask) == want) return 1;
        __asm__ volatile("isb\nmrs %0, cntpct_el0" : "=r"(now));
    } while (now - start < limit);
    return (mmio_read32(addr) & mask) == want;
}

static void q8b_pcie_smmu(void) {
    const uint64_t base = g_handoff.pcie_smmu_base;
    if (g_handoff.pcie_smmu_mode == MQ8B_PSMMU_NONE || base == 0) return;
    const uint32_t cr0 = mmio_read32(base + SMMU_CR0), gbpa = mmio_read32(base + SMMU_GBPA);
    uart_puts("[Q8B-EL2] G9 pcie_smmu CR0=");
    uart_hex(cr0);
    uart_puts(" GBPA=");
    uart_hex(gbpa);
    if (g_handoff.pcie_smmu_mode != MQ8B_PSMMU_BYPASS) {
        uart_puts(" -> left as found\n");
        return;
    }
    if (cr0 & SMMU_CR0_SMMUEN) {
        mmio_write32(base + SMMU_CR0, cr0 & ~SMMU_CR0_SMMUEN);
        if (!q8b_poll32(base + SMMU_CR0ACK, SMMU_CR0_SMMUEN, 0u)) {
            uart_puts(" -> FAIL: CR0ACK.SMMUEN still set after 10 ms\n");
            return;
        }
    }
#ifdef MQ8B_TEST_PCIE_SMMU_ABORT
    const uint32_t abort = SMMU_GBPA_ABORT; /* QEMU negative control only (qemu_xnu.py --smmu-abort-test) */
#else
    const uint32_t abort = 0u;
#endif
    /* An earlier GBPA update must have completed before the new one (q8b_smmuv3.h) is written */
    int done = q8b_poll32(base + SMMU_GBPA, SMMU_GBPA_UPDATE, 0u);
    if (done) {
        mmio_write32(base + SMMU_GBPA, mq8b_gbpa_bypass_write(mmio_read32(base + SMMU_GBPA), abort));
        done = q8b_poll32(base + SMMU_GBPA, SMMU_GBPA_UPDATE, 0u);
    }
    if (!done) {
        uart_puts(" -> FAIL: GBPA.UPDATE still set after 10 ms\n");
        return;
    }
    /* Only the readback says whether the writes took: a write-ignored GBPA keeps ABORT with UPDATE at 0 */
    const uint32_t gbpa_now = mmio_read32(base + SMMU_GBPA);
    if (!mq8b_gbpa_took(mmio_read32(base + SMMU_CR0), gbpa_now, abort))
        uart_puts(" -> FAIL: writes did not take, GBPA=");
    else
        uart_puts(abort ? " -> abort (test build), GBPA=" : " -> bypass, GBPA=");
    uart_hex(gbpa_now);
    uart_puts("\n");
}

/* USB gadget: the stream's route in apps_smmu, read here at EL2 (before ExitBootServices the loader may run at EL1
 * under the firmware's hypervisor, which owns the SMMU). A translating or faulting group's S2CR becomes bypass so
 * the controller's DMA addresses are physical; only then does the DT's dma cell become 1 and the kext start the
 * controller. UEFI's own USB stack is stopped now. */
/* One string at a fixed stride, indexed: clang turns any choice between string literals (switch or if chain)
 * into a pointer table, an absolute address, and the stub must stay position-free. */
static void q8b_put_s2cr_type(uint32_t s2cr) {
    static const char names[] = "translate\0bypass\0\0\0\0fault\0\0\0\0\0reserved";
    uart_puts(names + 10u * ((s2cr >> SMMU500_S2CR_TYPE_SHIFT) & 3u));
}

static void q8b_usb_dma_on(void) {
    *(volatile uint32_t *)g_handoff.usb_dma_cell = 1u; /* Apple DT: little-endian, as fixup 12 writes it */
    el2_clean_poc_range(g_handoff.usb_dma_cell, 4u);
    uart_puts(", USB DMA on\n");
}

static void q8b_usb_smmu(void) {
    if (g_handoff.usb_sid == 0u || g_handoff.apps_smmu_base == 0u || g_handoff.usb_dma_cell == 0u) return;
    static const char off[] = "unmatched stream faults\0multiple SMRs match\0\0\0\0\0S2CR TYPE reserved";
    const int32_t route = mq8b_usb_route((const volatile uint32_t *)g_handoff.apps_smmu_base,
                                         (uint16_t)g_handoff.usb_sid);
    uart_puts("[Q8B-EL2] usb SID ");
    uart_hex(g_handoff.usb_sid);
    if (route == MQ8B_USB_READY) {
        uart_puts(" bypasses apps_smmu");
        q8b_usb_dma_on();
        return;
    }
    if (route < 0) {
        uart_puts(": ");
        uart_puts(off + 24u * (uint32_t)(-route - 2));
        uart_puts(", USB DMA stays off\n");
        return;
    }
    const uint64_t reg = g_handoff.apps_smmu_base + SMMU500_GR0_S2CR((uint32_t)route);
    const uint32_t s2cr = mmio_read32(reg);
    uint32_t want;
    uart_puts(" S2CR[");
    uart_hex((uint32_t)route);
    uart_puts("] TYPE ");
    q8b_put_s2cr_type(s2cr);
    (void)mq8b_s2cr_bypass(s2cr, &want);
    mmio_write32(reg, want);
    const uint32_t now = mmio_read32(reg);
    if (now == want) {
        uart_puts(" -> bypass");
        q8b_usb_dma_on();
        return;
    }
    uart_puts(" -> FAIL: write did not take, S2CR=");
    uart_hex(now);
    uart_puts(", USB DMA stays off\n");
}

void el2_q8b_main(const struct mq8b_handoff *h) {
    if (h->magic != MQ8B_HANDOFF_MAGIC || h->version != MQ8B_ABI_VERSION) {
        for (;;)
            __asm__ volatile("wfe"); /* no console address to report through */
    }
    /* Field by field: a struct copy would become a memcpy call, and the stub has no libc. */
    g_handoff.magic = h->magic;
    g_handoff.version = h->version;
    g_handoff.console_kind = h->console_kind;
    g_handoff.console_base = h->console_base;
    g_handoff.kernel_entry_pa = h->kernel_entry_pa;
    g_handoff.boot_args_pa = h->boot_args_pa;
    g_handoff.phys_base = h->phys_base;
    g_handoff.mem_size = h->mem_size;
    g_handoff.fb_base = h->fb_base;
    g_handoff.fb_size = h->fb_size;
    g_handoff.fb_stride = h->fb_stride;
    g_handoff.fb_width = h->fb_width;
    g_handoff.fb_height = h->fb_height;
    g_handoff.wdt_base = h->wdt_base;
    g_handoff.wdt_mode = h->wdt_mode;
    g_handoff.cpu_aff_shift = h->cpu_aff_shift < 64u ? h->cpu_aff_shift : 0u;
    g_handoff.gicr_base = h->gicr_base;
    g_handoff.gicr_size = h->gicr_size;
    g_handoff.gic_relay = h->gic_relay && h->gicr_base != 0;
    g_handoff.gic_ds = h->gic_ds;
    g_handoff.pcie_smmu_base = h->pcie_smmu_base;
    g_handoff.pcie_smmu_mode = h->pcie_smmu_mode;
    g_handoff.apps_smmu_base = h->apps_smmu_base;
    g_handoff.usb_sid = h->usb_sid;
    g_handoff.usb_dma_cell = h->usb_dma_cell;
    mq8b_fbcon_init(&g_fbcon, g_handoff.fb_base, g_handoff.fb_stride, g_handoff.fb_width,
                    g_handoff.fb_height);
    uint64_t el = 0, isar1 = 0;
    __asm__ volatile("mrs %0, CurrentEL" : "=r"(el));
    __asm__ volatile("mrs %0, id_aa64isar1_el1" : "=r"(isar1));
    uart_puts("\n[Q8B-EL2] EL2 stub after ExitBootServices: CurrentEL=");
    uart_hex((el >> 2) & 3);
    uart_puts(" ISAR1=");
    uart_hex(isar1);
    uart_puts("\n[Q8B-EL2] phys_base=");
    uart_hex(g_handoff.phys_base);
    uart_puts(" mem_size=");
    uart_hex(g_handoff.mem_size);
    if (g_fbcon.base) {
        uart_puts("\n[Q8B-EL2] G6 screen console on, framebuffer=");
        uart_hex(g_fbcon.base);
    } else {
        uart_puts("\n[Q8B-EL2] G6 screen console off");
    }
    uart_puts("\n");
    q8b_watchdog();
    q8b_pcie_smmu();
    q8b_usb_smmu();
    el2_main();
}
#endif

void el2_main(void) {
    for (int i = 0; i < MAX_CPUS; ++i) {
        g_cpu_entry[i]    = 0ULL;
        g_cpu_ctx[i]      = 0ULL;
        g_relay_hcr[i]    = 0ULL;
        g_relay_active[i] = 0u;
        g_relay_pulses[i] = 0ULL;
#ifdef TARGET_PI5
        g_wfx_traps[i]    = 0ULL;
#endif
    }
    g_sysreg_logs = 0u;
    g_hvc_logs = 0u;
    g_t1_logs = 0u;
    g_unhandled_el0_logs = 0u;

    uart_puts("\n============================================================\n");
#ifdef TARGET_Q8B
    uart_puts("[Q8B-EL2] Radxa Dragon Q8B EL2 stub, target macOS 27.2.1 (26B131) vma2\n");
#else
    uart_puts("[PI5-M27-EL2] 4-Core SMP Cortex-A76 EL2 Micro-Hypervisor Online!\n");
    uart_puts("[PI5-M27-EL2] Target: Apple macOS 27.2.1 (26B131) vma2\n");
#endif

    uint64_t midr = 0, mmfr0 = 0, cntfrq = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(cntfrq));
    uart_puts(EL2_TAG "MIDR=");
    uart_hex(midr);
    uart_puts(" MMFR0="); uart_hex(mmfr0);
    uart_puts(" CNTFRQ="); uart_hex(cntfrq); uart_puts("\n");

    el2_setup_cpu(0);
#ifdef MALUM_EL2_RAMDISK_CHECK
    el2_check_ramdisk();
#endif

    uart_puts(EL2_TAG "Entering macOS 27.2.1 (26B131) EL1 @ ");
    uart_hex(KERNEL_ENTRY_PA);
    uart_puts(" boot_args="); uart_hex(BOOT_ARGS_PA); uart_puts("\n");
    uart_puts("============================================================\n");

    enter_el1_kernel(KERNEL_ENTRY_PA, BOOT_ARGS_PA);
}
