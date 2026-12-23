/* vma2_el2.c — 4-Core SMP EL2 Micro-Hypervisor for macOS 27.2.1 (26B131) vma2 on Cortex-A76
 *
 * Design invariants:
 *   - HCR_EL2.VM = 0 ALWAYS (zero Stage-2 overhead; native EL1 16 KiB hardware MMU).
 *   - On BCM2712 (TARGET_PI5), EL1 takes GIC-400 interrupts itself and WFI is not trapped. Each CPU
 *     first proves in el2_irq_check() that a pending timer, SGI and SPI raises its nIRQ.
 *   - Relay (a CPU that fails the check, or every CPU with malum_native_irq=0): trap EL1 WFI
 *     (HCR_EL2.TWI; WFE is never trapped) and, when ISR_EL1.I == 0 with a real pending PPI 27, SGI or
 *     registered SPI in GIC-400, pulse HCR_EL2.IMO|VI so EL1 enters its native sleh_irq handler. EL1
 *     clears IMO|VI via HVC 0x77770007 on sleh_irq entry (or EL2 clears it immediately if a physical
 *     IRQ arrives first). It was written when the vma2 IOSurface mapper still silenced nIRQ on every
 *     core about 1.4 s into the boot; malum_pack.py removes that node.
 *   - The delivery check and the native mode follow Pectin (github.com/Cosmo/pectin, ef7a2d3, 039e2a3,
 *     d31ba9e, adf68d7) by Cosmo; MIT.
 */
#include <stdint.h>

#ifdef TARGET_Q8B
/* Radxa Dragon Q8B (SC8280XP). Every address comes from the UEFI loader's handoff; see
 * q8b/q8b_abi.h and docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md. */
#include "q8b/q8b_abi.h"
#include "q8b/q8b_fbcon.h"
#include "q8b/q8b_gpucc.h"
#include "q8b/q8b_scm.h"
#include "q8b/q8b_smmu500.h"
#include "q8b/q8b_smmuv3.h"
#include "q8b/q8b_vgic.h"
#endif
#include "spi_relay.h"
#include "tlb_pages.h"

#ifdef TARGET_PI5
#ifndef MALUM_UART_BASE
#define MALUM_UART_BASE 0x1c00030000ULL /* RP1 UART0; malum_pack.py --console */
#endif
#define UART_BASE MALUM_UART_BASE
#ifndef GICD_BASE /* tests/el2_irq_qemu.c builds this file for QEMU's virt machine */
#define GICD_BASE 0x107fff9000ULL
#define GICC_BASE 0x107fffa000ULL
#endif
#ifndef MALUM_PSCI_AFF_SHIFT
#define MALUM_PSCI_AFF_SHIFT 8 /* BCM2712 Cortex-A76 uses Aff1 = core ID */
#endif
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
#define KERNEL_PA 0x43004000ULL /* malum_pack.py KC_PA */
#ifndef KERNEL_ENTRY_PA
#define KERNEL_ENTRY_PA (KERNEL_PA + (0x09ed0480ULL - 0x07004000ULL))
#endif
#define BOOT_ARGS_PA    0x48280000ULL
#define BOOT_CMDLINE_PA (BOOT_ARGS_PA + 0x6cULL) /* char[1024] */
/* First word of the kext's RW region (TRAP_ABI_VA in malum_el1_shim.c) and the relay switch in it. */
#define SHIM_ABI_PA (0x43004000ULL + (0x0ad1e000ULL - 0x07004000ULL))
#define SHIM_ABI_MAGIC 0x32534e4350415254ULL /* "TRAPCNS2" */
#define SHIM_ABI_NO_RELAY_PA (SHIM_ABI_PA + 64ULL)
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
#define HCR_TID1 (1ULL << 16)
#define HCR_TIDCP (1ULL << 20)
#define HCR_RW    (1ULL << 31)
#ifdef TARGET_Q8B
#define HCR_APK   (1ULL << 40)
#define HCR_API   (1ULL << 41)
#endif

#define MALUM_HVC_EL0_UNHANDLED 0x77770001ULL
#define MALUM_HVC_EL0_TIER1 0x77770002ULL
#define MALUM_HVC_BREADCRUMB 0x77770003ULL
#define MALUM_HVC_TIMER_RELAY_ACK 0x77770007ULL
#define MALUM_HVC_IRQ_STATS 0x77770020ULL /* x1 = cpu -> x0 = 0, x1 = mode, x2 = relayed, x3 = WFI traps */
#define MALUM_HVC_CONSOLE_PUTC 0x77770008ULL /* Q8B: XNU serial_putc relay, x1 = character */
#define MALUM_HVC_CONSOLE_GETC 0x77770009ULL /* Q8B: XNU serial_getc relay, returns character or -1 */
#define MALUM_HVC_SCREEN_CONSOLE_OFF 0x7777000aULL /* Q8B: the kext's desktop took the GOP framebuffer */

static volatile uint64_t g_cpu_entry[MAX_CPUS];
static volatile uint64_t g_cpu_ctx[MAX_CPUS];
static volatile uint32_t g_cpu_on_logged[MAX_CPUS]; /* the CPU_ON caller has printed its result */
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

static uint32_t g_geni_sending;

/* Waits until the character handed to the UART last is out. */
static void geni_drain(uint64_t base) {
    if (!g_geni_sending) return;
    g_geni_sending = 0u;
    for (uint32_t i = 0; i < CONSOLE_SPIN_LIMIT; ++i) {
        if (mmio_read32(base + 0x610) & 1u) { /* SE_GENI_M_IRQ_STATUS & M_CMD_DONE_EN */
            mmio_write32(base + 0x618, 1u);
            return;
        }
    }
    g_handoff.console_kind = MQ8B_CONSOLE_NONE;
}

/* Polled TX as in Linux qcom_geni_serial_poll_put_char(): the SE stays configured by firmware as a
 * FIFO-mode UART; each character is one UART_START_TX command of length 1. Returns while it is being sent, so the
 * ~87 us go into the screen copy or XNU; the next character waits for it. */
static void geni_putc(uint64_t base, char c) {
    geni_drain(base);
    if (g_handoff.console_kind != MQ8B_CONSOLE_GENI) return;
    mmio_write32(base + 0x618, 1u);       /* SE_GENI_M_IRQ_CLEAR = M_CMD_DONE_EN */
    mmio_write32(base + 0x270, 1u);       /* SE_UART_TX_TRANS_LEN */
    mmio_write32(base + 0x600, 1u << 27); /* SE_GENI_M_CMD0 = UART_START_TX << M_OPCODE_SHFT */
    mmio_write32(base + 0x700, (uint32_t)(unsigned char)c); /* SE_GENI_TX_FIFOn */
    g_geni_sending = 1u;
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

/* Polled RX as in Linux qcom_geni_serial_get_char() (CONFIG_CONSOLE_POLL): start the secondary sequencer
 * with UART_START_READ unless it already runs, then take one 32-bit FIFO word at a time. Like Linux this
 * assumes 4 bytes per RX FIFO word; whether UEFI leaves that packing is open until the board (HANDOFF §7). */
static uint32_t g_geni_rx_word, g_geni_rx_left;

static int geni_getc(uint64_t base) {
    if (g_geni_rx_left == 0u) {
        if ((mmio_read32(base + 0x40) & (1u << 12)) == 0u) /* SE_GENI_STATUS & S_GENI_CMD_ACTIVE */
            mmio_write32(base + 0x630, 1u << 27);           /* SE_GENI_S_CMD0 = UART_START_READ */
        /* S side only: the M-side status is geni_putc's command-done handshake */
        mmio_write32(base + 0x648, mmio_read32(base + 0x640)); /* SE_GENI_S_IRQ_CLEAR = S_IRQ_STATUS */
        uint32_t st = mmio_read32(base + 0x804);                /* SE_GENI_RX_FIFO_STATUS */
        uint32_t words = st & 0x1ffffffu;                       /* RX_FIFO_WC */
        if (words == 0u) return -1;
        g_geni_rx_left = (words == 1u && (st & (1u << 31))) ? (st >> 28) & 7u : 0u; /* RX_LAST_BYTE_VALID */
        if (g_geni_rx_left == 0u) g_geni_rx_left = 4u;
        g_geni_rx_word = mmio_read32(base + 0x780); /* SE_GENI_RX_FIFOn */
    }
    --g_geni_rx_left;
    int c = (int)(g_geni_rx_word & 0xffu);
    g_geni_rx_word >>= 8;
    return c;
}

static int pl011_getc(uint64_t base) {
    if (mmio_read32(base + 0x18) & (1u << 4)) return -1; /* UARTFR.RXFE */
    return (int)(mmio_read32(base) & 0xffu);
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
    if (g_handoff.console_kind == MQ8B_CONSOLE_GENI)
        geni_putc(g_handoff.console_base, c);
    else if (g_handoff.console_kind == MQ8B_CONSOLE_PL011)
        pl011_putc(g_handoff.console_base, c);
    mq8b_fbcon_putc(&g_fbcon, c); /* while the UART sends */
    con_unlock();
}

static int uart_getc(void) {
    con_lock();
    int c = g_handoff.console_kind == MQ8B_CONSOLE_GENI    ? geni_getc(g_handoff.console_base)
            : g_handoff.console_kind == MQ8B_CONSOLE_PL011 ? pl011_getc(g_handoff.console_base)
                                                           : -1;
    con_unlock();
    return c;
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

#ifdef TARGET_Q8B
/* GENI: the last character's M_CMD_DONE; a PL011 drains until UARTFR.BUSY clears. */
static void uart_flush(void) {
    if (g_handoff.console_kind == MQ8B_CONSOLE_GENI) {
        con_lock();
        geni_drain(g_handoff.console_base);
        con_unlock();
    }
    if (g_handoff.console_kind != MQ8B_CONSOLE_PL011) return;
    for (uint32_t i = 0; i < 1000000u && (mmio_read32(g_handoff.console_base + 0x18) & (1u << 3)); ++i) {
        __asm__ volatile("yield");
    }
}
#else
static void uart_flush(void) {
    volatile uint32_t *fr = (volatile uint32_t *)(UART_BASE + 0x18);
    for (uint32_t i = 0; i < 1000000u && (*fr & (1u << 3)); ++i) {
        __asm__ volatile("yield");
    }
}
#endif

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

#define MALUM_HVC_SPI_RELAY_SET 0x77770008ULL
static volatile uint8_t g_spi_relay[SPI_RELAY_LIMIT];

/* Returns 1 when GIC-400 has a genuine pending PPI 27 (vtimer), SGI (0..15),
 * or registered SPI (e.g. RP1 MIP0 MSI-X) on this core while physical nIRQ
 * (ISR_EL1.I) is not being asserted. */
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
    return spi_relay_enabled(g_spi_relay, hppir);
}

static volatile uint64_t g_wfx_traps[MAX_CPUS];

/* Per-CPU result of el2_irq_check(), as reported by MALUM_HVC_IRQ_STATS. */
#define IRQ_MODE_NATIVE (1u << 0)
#define IRQ_MODE_FORCED (1u << 1) /* malum_native_irq=0: relay without checking */
#define IRQ_MODE_PPI (1u << 2)    /* PPI 27 pending in GICC_HPPIR and seen in ISR_EL1 */
#define IRQ_MODE_SGI (1u << 3)
#define IRQ_MODE_SPI (1u << 4) /* CPU0 only: SPIs are shared */
static volatile uint32_t g_irq_mode[MAX_CPUS];

/* True if boot_args.CommandLine holds `word` as a whole, space-separated word. */
static int el2_cmdline_has(const char *word) {
    const volatile char *s = (const volatile char *)BOOT_CMDLINE_PA;
    for (uint32_t i = 0; i < 1024u && s[i];) {
        uint32_t k = 0;
        while (word[k] && i + k < 1024u && s[i + k] == word[k])
            ++k;
        if (!word[k] && (i + k >= 1024u || !s[i + k] || s[i + k] == ' ')) return 1;
        while (i < 1024u && s[i] && s[i] != ' ')
            ++i;
        while (i < 1024u && s[i] == ' ')
            ++i;
    }
    return 0;
}

/* Wait up to 500 us for `intid` to be the CPU interface's highest pending interrupt and for the core to
 * see it. The caller has made it pending; EL2 runs with DAIF.I set, so nothing is taken. */
static int el2_irq_seen(uint32_t intid) {
    volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;
    const uint64_t start = read_cntpct(), limit = read_cntfrq() / 2000ULL;
    do {
        if ((gicc[0x018 / 4] & 0x3ffu) == intid && (read_isr_el1() & 0x80ULL) != 0ULL) return 1;
    } while (read_cntpct() - start < limit);
    return 0;
}

/* Does a pending interrupt reach this core? Uses the priorities XNU will run with (all 0, PMR 0xff), so
 * the answer holds for XNU's own setup. Leaves nothing pending, active or newly enabled. */
static uint32_t el2_irq_check(uint64_t cpu) {
    volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;
    volatile uint8_t *gicd8 = (volatile uint8_t *)GICD_BASE;
    const uint32_t own = gicd[0x800 / 4] & 0xffu; /* banked GICD_ITARGETSR0: this CPU's interface bit */
    uint32_t got = 0u;

    __asm__ volatile("msr cntv_cval_el0, %0\nmsr cntv_ctl_el0, %1\nisb" ::"r"(0ULL), "r"(1ULL));
    if (el2_irq_seen(27u)) got |= IRQ_MODE_PPI;
    __asm__ volatile("msr cntv_ctl_el0, xzr\nisb");

    gicd[0xf00 / 4] = (2u << 24) | 0x8001u; /* GICD_SGIR: SGI 1 to this CPU only, Group 1 */
    __asm__ volatile("dsb sy" ::: "memory");
    if (el2_irq_seen(1u)) got |= IRQ_MODE_SGI;
    gicd8[0xf10 + 1] = (uint8_t)own; /* GICD_CPENDSGIR: not taken, so clear it by hand */
    __asm__ volatile("dsb sy" ::: "memory");

    if (cpu == 0ULL) {
        /* SPI 32: nothing has enabled it yet, and XNU sets priority and target again later. */
        const uint8_t target = gicd8[0x800 + 32], priority = gicd8[0x400 + 32];
        gicd8[0x400 + 32] = 0u;
        gicd8[0x800 + 32] = (uint8_t)own;
        gicd[0x104 / 4] = 1u; /* GICD_ISENABLER1 */
        gicd[0x204 / 4] = 1u; /* GICD_ISPENDR1 */
        __asm__ volatile("dsb sy" ::: "memory");
        if (el2_irq_seen(32u)) got |= IRQ_MODE_SPI;
        gicd[0x184 / 4] = 1u; /* GICD_ICENABLER1 */
        gicd[0x284 / 4] = 1u; /* GICD_ICPENDR1 */
        gicd8[0x800 + 32] = target;
        gicd8[0x400 + 32] = priority;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    return got;
}

/* Tell the EL1 shim whether sleh_irq can skip HVC 0x77770007. The word has a cache line to itself that EL1
 * never writes, so cleaning it around this uncached write cannot lose anything. Without the kext the magic
 * is missing and EL1 keeps making the call. */
static void el2_set_no_relay(uint64_t value) {
    if (*(volatile uint64_t *)SHIM_ABI_PA != SHIM_ABI_MAGIC) return;
    __asm__ volatile("dc civac, %0\ndsb sy" ::"r"(SHIM_ABI_NO_RELAY_PA) : "memory");
    *(volatile uint64_t *)SHIM_ABI_NO_RELAY_PA = value;
    __asm__ volatile("dsb sy\ndc civac, %0\ndsb sy" ::"r"(SHIM_ABI_NO_RELAY_PA) : "memory");
}

/* Choose this CPU's interrupt mode. Returns nonzero for native. */
static int el2_choose_irq_mode(uint64_t cpu) {
    uint32_t mode = 0u;
    if (el2_cmdline_has("malum_native_irq=0")) {
        mode = IRQ_MODE_FORCED;
    } else {
        const uint32_t want = IRQ_MODE_PPI | IRQ_MODE_SGI | (cpu == 0ULL ? IRQ_MODE_SPI : 0u);
        mode = el2_irq_check(cpu);
        if (mode == want) mode |= IRQ_MODE_NATIVE;
    }
    g_irq_mode[cpu] = mode;
    const int native = (mode & IRQ_MODE_NATIVE) != 0u;
    /* CPU0 decides first. One CPU on the relay is enough to need the acknowledge call. */
    if (cpu == 0ULL || !native) el2_set_no_relay(native ? 1ULL : 0ULL);

    uart_puts("[EL2 IRQ] cpu=");
    uart_putc((char)('0' + cpu));
    if (mode & IRQ_MODE_FORCED) {
        uart_puts(" malum_native_irq=0");
    } else {
        uart_puts(" ppi=");
        uart_putc((mode & IRQ_MODE_PPI) ? '1' : '0');
        uart_puts(" sgi=");
        uart_putc((mode & IRQ_MODE_SGI) ? '1' : '0');
        uart_puts(" spi=");
        uart_putc(cpu != 0ULL ? '-' : (mode & IRQ_MODE_SPI) ? '1' : '0');
    }
    uart_puts(native ? " -> native\n" : " -> relay\n");
    return native;
}

static void el2_handle_wfx(TrapFrame *tf, uint32_t iss) {
    tf->elr += 4;
    uint64_t cpu = el2_current_cpu();
    g_wfx_traps[cpu]++;
    if (g_relay_active[cpu]) {
        return;
    }

    const int is_wfe = ((iss & 1u) != 0u);
    if (is_wfe) {
        /* Never stall WFE (EL0 locks or EL1 spinlocks with DAIF.I=1) in EL2, and never
         * inject IMO|VI on an IRQ-masked WFE spinlock. */
        return;
    }
    uint64_t freq = read_cntfrq();
    uint64_t start = read_cntpct();
    /* Cap WFI (machine_idle) poll window to 2 ms; return immediately on real or relayed IRQ. */
    uint64_t limit = freq / 500ULL;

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
        __asm__ volatile("yield");
    } while ((read_cntpct() - start) < limit);
}
#endif /* TARGET_PI5 */

#ifdef TARGET_Q8B
static void q8b_gic_state_print(const char *what, const struct mq8b_vgic_state *s) {
    /* arrays, not pointers: the stub is position-independent */
    static const char names[8][12] = {" group=",  " enabled=", " pending=", " active=",
                                      " prio24=", " RPR=",     " AP1R0=",   " HPPIR1="};
    const uint32_t v[] = {s->group,  s->enabled,      s->pending,      s->active,
                          s->prio24, s->running_prio, s->active_prios, s->highest_pending};
    uart_puts(EL2_TAG);
    uart_puts(what);
    for (uint32_t i = 0; i < 8u; ++i) {
        uart_puts(names[i]);
        uart_hex(v[i]);
    }
    uart_puts("\n");
}

#ifdef MQ8B_IDLE_DIAG
#include "q8b/q8b_idle_diag.inc"
#include "q8b/q8b_gic_trace.inc"
#endif

#define SC8280XP_GICR 0x17a60000ULL
#define SC8280XP_GICD 0x17a00000ULL
#define QEMU_VIRT_GICR 0x080a0000ULL
#define QEMU_VIRT_GICD 0x08000000ULL
#define GICD_CTLR_GRP1A 0x02u /* Non-secure view of a GIC with DS = 0 */
#define GICD_CTLR_ARE_NS 0x10u

/* The board's firmware leaves Non-secure Group 1 off in the distributor (GICD_CTLR = 0x10), and XNU, which expects
 * DS = 1, sets other bits before its driver starts: no interrupt would arrive, not even the timer. */
static void q8b_distributor_on(void) {
    const uint64_t gicd = g_handoff.gicr_base == SC8280XP_GICR    ? SC8280XP_GICD
                          : g_handoff.gicr_base == QEMU_VIRT_GICR ? QEMU_VIRT_GICD
                                                                  : 0;
    if (!gicd || g_handoff.gic_ds) return;
    const uint32_t found = mmio_read32(gicd);
    if (!(found & GICD_CTLR_ARE_NS)) mmio_write32(gicd, found | GICD_CTLR_ARE_NS);
    mmio_write32(gicd, found | GICD_CTLR_ARE_NS | GICD_CTLR_GRP1A);
    uart_puts(EL2_TAG "G8 GICD_CTLR=");
    uart_hex(found);
    uart_puts(" -> ");
    uart_hex(mmio_read32(gicd));
    uart_puts("\n");
}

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
#ifdef MQ8B_IDLE_DIAG
        hcr |= HCR_TWI | gic_trace_init();
#endif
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
    if (!err) q8b_gic_state_print("G8 found", mq8b_vgic_found((uint32_t)cpu_id));
    if (!err && cpu_id == 0) q8b_distributor_on();
#ifdef MQ8B_TEST_STUCK_PPI
    /* QEMU only: INTID 28 (CNTHV, out of XNU's reach) asserted for good, like the PPI 18 the board leaves pending */
    __asm__ volatile("msr S3_4_C14_C3_2, xzr\n msr S3_4_C14_C3_1, %0\n isb" ::"r"(1ULL));
#endif
#ifdef MQ8B_IDLE_DIAG
    if (!err) diag_start(cpu_id);
#endif
    con_unlock();
}
#endif

static void el2_setup_cpu(uint64_t cpu_id) {
    uint64_t midr = 0;
    __asm__ volatile("mrs %0, midr_el1" : "=r"(midr));
    uint64_t hcr = HCR_RW | HCR_TIDCP | HCR_TSC;
#ifdef MALUM_ROSETTA_AIDR
    /* Trap AIDR_EL1/REVIDR_EL1 reads (TID1) so EL1 sees the AIDR bits the vma2 kernel's
     * static_if init checks before it lets exec accept x86_64 (Rosetta 2). */
    hcr |= HCR_TID1;
#endif
#ifdef TARGET_Q8B
    /* macOS's arm64e userland uses PAuth instructions outside the HINT space. A core without FEAT_PAuth raises UNDEF
     * and the EL1 shim emulates them; the A78C/X1C have it, so with API = 0 they would trap here instead. Let them
     * run: with SCTLR_EL1.EnIA/EnIB/EnDA/EnDB clear (q8b_kernel.patch_pauth_off) they neither sign nor check. */
    hcr |= HCR_APK | HCR_API;
#endif
#ifdef TARGET_PI5
    /* Each PSCI CPU_ON must inherit the same counter rate as the packed Apple DeviceTree. */
    uint64_t hz = read_cntfrq();
    if (hz != 24000000ULL) {
        uart_puts("[EL2] Expected 24 MHz from malum-24mhz.bin, CPU=");
        uart_hex(cpu_id);
        uart_puts(" CNTFRQ=");
        uart_hex(hz);
        uart_puts("\n");
        for (;;)
            __asm__ volatile("wfe");
    }
    /* Until the check below says otherwise, trap WFI (machine_idle) only; do NOT trap WFE (HCR_TWE).
     * XNU machine_idle() executes WFI, while WFE is used by EL1 spinlocks (with DAIF.I=1)
     * and EL0 os_unfair_lock/pthread_mutex. Trapping WFE caused a 5 us stall on every
     * contended kernel spinlock and trapped every userland WFE into EL2. */
    hcr |= HCR_TWI; /* HCR_EL2.VM remains 0 ALWAYS */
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
#ifdef TARGET_Q8B
    /* EL1's TLB entries carry VTTBR_EL2.VMID even while HCR_EL2.VM = 0, and a broadcast TLBI only reaches cores with
     * the sender's VMID. Reset leaves the register unknown and the firmware used it on the boot core: with different
     * values the other cores keep reading through replaced mappings. One VMID for all, and no entries from before. */
    uint64_t vttbr = 0;
    __asm__ volatile("mrs %0, vttbr_el2" : "=r"(vttbr));
    __asm__ volatile("msr vttbr_el2, xzr\n isb\n tlbi alle1\n dsb nsh\n isb" ::: "memory");
    con_lock();
    uart_puts("[Q8B-EL2] VTTBR_EL2 set to 0, cpu="); uart_hex(cpu_id);
    uart_puts(" firmware left "); uart_hex(vttbr); uart_puts("\n");
    con_unlock();
#endif
#ifdef TARGET_PI5
    /* Enable this core's banked GIC-400 PPI 27 (virtual timer), SGIs 0..15 and CPU interface. */
    volatile uint32_t *gicd = (volatile uint32_t *)GICD_BASE;
    volatile uint32_t *gicc = (volatile uint32_t *)GICC_BASE;
    if (cpu_id == 0ULL) gicd[0] = 3u; /* GICD_CTLR, as the EL1 shim writes it */
    gicd[0x080 / 4] = 0xffffffffu;    /* GICD_IGROUPR0 = Group 1 (NS) */
    for (uint32_t i = 0; i < 8u; ++i) gicd[(0x400 / 4) + i] = 0u;
    gicd[0x100 / 4] = 0x0800ffffu;   /* GICD_ISENABLER0 = SGIs 0..15 + PPI 27 */
    gicc[0x008 / 4] = 3u;            /* GICC_BPR */
    gicc[0x004 / 4] = 0xffu;         /* GICC_PMR */
    /* GICC_CTLR = EnableGrp0 | EnableGrp1 (FIQEn=0); keep firmware's bypass-disable bits 5 and 6. */
    gicc[0x000 / 4] = (gicc[0x000 / 4] & 0x60u) | 7u;
    __asm__ volatile("dsb sy\nisb" ::: "memory");
    if (cpu_id < MAX_CPUS && el2_choose_irq_mode(cpu_id)) {
        hcr &= ~HCR_TWI;
        g_relay_hcr[cpu_id] = hcr;
        __asm__ volatile("msr hcr_el2, %0\nisb" ::"r"(hcr));
    }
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
        const int hyp_timer = mq8b_vgic_handle((uint32_t)cpu, 0);
        const uint32_t masked = mq8b_vgic_newly_masked((uint32_t)cpu);
        if (masked) {
            con_lock();
            uart_puts("\n" EL2_TAG "G8 masked PPIs XNU has no handler for, cpu=");
            uart_hex(cpu);
            uart_puts(" INTIDs=");
            uart_hex(masked);
            uart_puts("\n");
            con_unlock();
        }
#ifdef MQ8B_IDLE_DIAG
        if (hyp_timer) sample_print(tf);
#else
        (void)hyp_timer;
#endif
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

#ifdef MQ8B_IDLE_DIAG
    if (ec == 0x01u) {
        idle_diag_wfi(tf);
        return;
    }
    if (ec == 0x16u || ec == 0x17u) diag_call(ec, tf);
    if (ec == 0x24u && gic_trace_abort(tf, iss | (esr & (1ULL << 24)), far)) return;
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
#ifdef MALUM_ROSETTA_AIDR
        {
            uint32_t op0 = (iss >> 20) & 3u, op2 = (iss >> 17) & 7u, op1 = (iss >> 14) & 7u;
            uint32_t crn = (iss >> 10) & 15u, crm = (iss >> 1) & 15u;
            if (is_read && op0 == 3u && crn == 0u && crm == 0u &&
                ((op1 == 1u && op2 == 7u) || (op1 == 0u && op2 == 6u))) {
                uint64_t v = 0;
                if (op1 == 1u) {
                    /* AIDR_EL1: bits 9, 19, 20, 23 = the four keys of the kernel's x86_64 exec gate.
                     * The A76 has none of these features (no hardware TSO); Rosetta runs anyway. */
                    v = 0x980200ULL;
                } else {
                    __asm__ volatile("mrs %0, revidr_el1" : "=r"(v));
                }
                if (rt < 31) tf->x[rt] = v;
                tf->elr += 4;
                return;
            }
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
        if (fid == MALUM_HVC_TIMER_RELAY_ACK) {
            el2_relay_clear(el2_current_cpu());
            tf->x[0] = 0ULL;
#ifdef TARGET_PI5
        } else if (fid == MALUM_HVC_IRQ_STATS) {
            const uint64_t cpu = tf->x[1];
            const int ok = cpu < MAX_CPUS;
            tf->x[0] = ok ? 0ULL : (uint64_t)-2LL;
            tf->x[1] = ok ? g_irq_mode[cpu] : 0ULL;
            tf->x[2] = ok ? g_relay_pulses[cpu] : 0ULL;
            tf->x[3] = ok ? g_wfx_traps[cpu] : 0ULL;
#endif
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
                uint64_t psci_mpidr = target << MALUM_PSCI_AFF_SHIFT;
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
                g_cpu_on_logged[target] = 1u;
                __asm__ volatile("sev" ::: "memory");
                tf->x[0] = (rc == 0 || rc == (uint64_t)-4LL) ? 0ULL : rc;
            } else {
                tf->x[0] = (uint64_t)-2LL; /* INVALID_PARAMETERS */
            }
#ifdef TARGET_Q8B
        } else if (fid == MALUM_HVC_CONSOLE_PUTC) {
            uart_putc((char)(tf->x[1] & 0xffU));
            tf->x[0] = 0ULL;
        } else if (fid == MALUM_HVC_CONSOLE_GETC) {
            tf->x[0] = (uint64_t)(int64_t)uart_getc();
        } else if (fid == MALUM_HVC_SCREEN_CONSOLE_OFF) {
            con_lock();
            const int was_on = g_fbcon.base != 0;
            mq8b_fbcon_off(&g_fbcon);
            con_unlock();
            if (was_on) uart_puts("[Q8B-EL2] screen console off: the desktop owns the framebuffer\n");
            tf->x[0] = 0ULL;
        } else if (ec == 0x17u && q8b_scm_allowed(tf->x)) {
            /* the GPU SMMU aperture SCM call and its availability query, passed on to TrustZone */
            q8b_scm_forward(tf->x);
#endif
        } else if (fid == MALUM_HVC_BREADCRUMB) {
            uart_puts("[BREADCRUMB] id="); uart_hex(tf->x[1]);
            uart_puts(" a0="); uart_hex(tf->x[2]);
            uart_puts(" a1="); uart_hex(tf->x[3]); uart_puts("\n");
            tf->x[0] = 0ULL;
        } else if (fid == MALUM_HVC_EL0_TIER1) {
            if (g_t1_logs < 12) {
                g_t1_logs++;
                uart_puts("[EL1-(e) TIER1] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" page_rewrites="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if (fid == MALUM_HVC_EL0_UNHANDLED) {
            if (g_unhandled_el0_logs < 24) {
                g_unhandled_el0_logs++;
                uart_puts("[EL1-(e) UNHANDLED EL0] pc="); uart_hex(tf->x[1]);
                uart_puts(" insn="); uart_hex(tf->x[2]);
                uart_puts(" pa="); uart_hex(tf->x[3]); uart_puts("\n");
            }
            tf->x[0] = 0ULL;
        } else if (fid == 0x77770008ULL) {
#ifdef TARGET_PI5
            /* Routed to all 4 Cortex-A76 cores (GIC-400 1-N model) so any idle core in WFI/EL2 delivers it. */
            tf->x[0] = (uint64_t)spi_relay_set(g_spi_relay, (volatile uint8_t *)GICD_BASE, (uint32_t)tf->x[1],
                                               (uint32_t)tf->x[2] != 0u);
            __asm__ volatile("dsb sy\nisb" ::: "memory");
#else
            tf->x[0] = 0ULL;
#endif
        } else if ((fid & 0xffff0000ULL) == 0xc1000000ULL) {
            tf->x[0] = 0ULL;
        } else if (fid == 0x84000008ULL || fid == 0x84000009ULL) {
            /* PSCI SYSTEM_OFF / SYSTEM_RESET: advertised by PSCI_FEATURES below, so they
             * must actually reach firmware. On success neither call returns. */
            uart_puts(fid == 0x84000008ULL ? "[EL2] PSCI SYSTEM_OFF\n" : "[EL2] PSCI SYSTEM_RESET\n");
            uart_flush();
            uint64_t rc = psci_smc4(fid, 0ULL, 0ULL, 0ULL);
            uart_puts("[EL2] PSCI rc=");
            uart_hex(rc);
            uart_puts("\n");
            uart_flush();
            tf->x[0] = rc;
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
#ifdef TARGET_PI5
    /* Let the caller finish its line first, so that this CPU's lines stay readable. At most 20 ms. */
    for (uint64_t start = read_cntpct();
         !g_cpu_on_logged[cpu_id] && read_cntpct() - start < read_cntfrq() / 50ULL;)
        __asm__ volatile("yield");
#endif
    el2_setup_cpu(cpu_id);
    con_lock();
    uart_puts("[EL2 SMP] Secondary CPU online -> EL1 cpu="); uart_hex(cpu_id); uart_puts("\n");
    con_unlock();
    enter_el1_kernel(entry, ctx);
}

void el2_main(void);

#ifdef TARGET_Q8B
#include "q8b/q8b_el2_gates.inc"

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
    g_handoff.gpucc_base = h->gpucc_base;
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
    q8b_gpu_power();
    el2_main();
}
#endif
#ifndef TARGET_Q8B
/* Page-sized TLB flushes (tlb_pages.h). No other core runs the kernel yet; the caches are cleaned before
 * the writes, so no old line can land on them, and after, so none stays behind. */
static void el2_tlb_pages(void) {
    for (int pass = 0;; ++pass) {
        for (uint32_t i = 0; i < TLB_PAGES_SITES; ++i)
            __asm__ volatile("dc civac, %0" ::"r"(KERNEL_PA + (tlb_pages_sites[i].va - TLB_PAGES_KC_VA)));
        __asm__ volatile("dsb sy\nic iallu\ndsb sy\nisb" ::: "memory");
        if (pass == 1) return;
        switch (
            tlb_pages_apply((volatile uint8_t *)KERNEL_PA, (const volatile char *)BOOT_CMDLINE_PA, 1024u)) {
        case TLB_PAGES_ON:
            uart_puts("[PI5-M27-EL2] TLB: flushing page by page\n");
            break;
        case TLB_PAGES_OFF:
            uart_puts("[PI5-M27-EL2] TLB: malum_tlb_pages=0, range flushes empty it\n");
            break;
        default:
            uart_puts("[PI5-M27-EL2] TLB: unknown kernel, left as it is\n");
            break;
        }
    }
}
#endif

void el2_main(void) {
    for (int i = 0; i < MAX_CPUS; ++i) {
        g_cpu_entry[i]    = 0ULL;
        g_cpu_ctx[i]      = 0ULL;
        g_cpu_on_logged[i] = 0u;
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

#ifndef TARGET_Q8B
    el2_tlb_pages();
#endif
    uart_puts(EL2_TAG "Entering macOS 27.2.1 (26B131) EL1 @ ");
    uart_hex(KERNEL_ENTRY_PA);
    uart_puts(" boot_args="); uart_hex(BOOT_ARGS_PA); uart_puts("\n");
    uart_puts("============================================================\n");

    enter_el1_kernel(KERNEL_ENTRY_PA, BOOT_ARGS_PA);
}
