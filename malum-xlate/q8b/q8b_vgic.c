/* GICv3 timer relay for the EL2 stub; see q8b_vgic.h. Runs at EL2 with the MMU off, so MMIO and data
 * accesses are Device memory; all state is per CPU and touched only by that CPU. */
#include "q8b_vgic.h"

#define SYSREG_RD(name, v) __asm__ volatile("mrs %0, " name : "=r"(v))
#define SYSREG_WR(name, v) __asm__ volatile("msr " name ", %0" ::"r"((uint64_t)(v)))

/* Physical CPU interface (EL2 accesses are never virtualised) */
#define ICC_IAR0 "S3_0_C12_C8_0"
#define ICC_EOIR0 "S3_0_C12_C8_1"
#define ICC_IAR1 "S3_0_C12_C12_0"
#define ICC_EOIR1 "S3_0_C12_C12_1"
#define ICC_AP1R0 "S3_0_C12_C9_0"
#define ICC_HPPIR1 "S3_0_C12_C12_2"
#define ICC_RPR "S3_0_C12_C11_3"
#define ICC_DIR "S3_0_C12_C11_1"
#define ICC_SGI1R "S3_0_C12_C11_5"
#define ICC_PMR "S3_0_C4_C6_0"
#define ICC_CTLR "S3_0_C12_C12_4"
#define ICC_IGRPEN0 "S3_0_C12_C12_6"
#define ICC_IGRPEN1 "S3_0_C12_C12_7"
/* Hypervisor control of the virtual CPU interface */
#define ICH_AP0R0 "S3_4_C12_C8_0"
#define ICH_AP1R0 "S3_4_C12_C9_0"
#define ICH_HCR "S3_4_C12_C11_0"
#define ICH_VTR "S3_4_C12_C11_1"
#define ICH_ELRSR "S3_4_C12_C11_5"
#define ICH_VMCR "S3_4_C12_C11_7"

#define ICH_HCR_EN (1ULL << 0)
#define ICH_HCR_UIE (1ULL << 1) /* maintenance interrupt when at most one list register is valid */

#define LR_STATE_SHIFT 62
#define LR_PENDING (1ULL << 62)
#define LR_ACTIVE (2ULL << 62)
#define LR_HW (1ULL << 61)
#define LR_GROUP1 (1ULL << 60)
#define LR_PRIO_SHIFT 48
#define LR_PINTID_SHIFT 32

#define INTID_MAINTENANCE 25U /* PPI 9 on the SC8280XP (firmware DTB) and on QEMU virt */
#define INTID_HYP_TIMER 26U   /* PPI 10, CNTHP: only diagnostic stubs use it */
#define INTID_PMU 23U         /* PPI 7, the PMU interrupt in XNU's device tree (cpus/cpuN "interrupts") */
#define INTID_VTIMER 27U      /* PPI 11; XNU's pe_fiq.c hard-codes it */
#define INTID_SPECIAL 1020U   /* 1020-1023: none pending / spurious */
#define INTID_LPI 8192U

#define PRIO_TIMER 0x80U
#define PRIO_OTHER 0xA0U

#define GICR_TYPER 0x08U
#define GICR_TYPER_VLPIS (1U << 1)
#define GICR_TYPER_LAST (1U << 4)
#define GICR_SGI 0x10000U /* SGI_base frame */
#define GICR_IGROUPR0 0x080U
#define GICR_ISENABLER0 0x100U
#define GICR_ICENABLER0 0x180U
#define GICR_ISPENDR0 0x200U
#define GICR_ICPENDR0 0x280U
#define GICR_ISACTIVER0 0x300U
#define GICR_ICACTIVER0 0x380U
#define GICR_IPRIORITYR 0x400U

#define QUEUE_LEN 32U

struct vgic_cpu {
    uint32_t queue[QUEUE_LEN]; /* intid | 1 << 31 for Group 0 */
    uint32_t head, count;
    uint32_t masked, reported; /* PPIs masked because XNU does not handle them; the part the stub has reported */
    uint64_t frame;               /* this CPU's redistributor */
    struct mq8b_vgic_state found; /* as the firmware left it */
};

static struct vgic_cpu g_vgic[MQ8B_VGIC_MAX_CPUS];
static uint32_t g_list_regs;

static inline uint32_t rd32(uint64_t a) {
    return *(volatile uint32_t *)(uintptr_t)a;
}

static inline void wr32(uint64_t a, uint32_t v) {
    *(volatile uint32_t *)(uintptr_t)a = v;
}

#define LR_CASE(n, crm, op2)                                                                                 \
    case n:                                                                                                  \
        if (write)                                                                                           \
            SYSREG_WR("S3_4_C12_C" #crm "_" #op2, v);                                                        \
        else                                                                                                 \
            SYSREG_RD("S3_4_C12_C" #crm "_" #op2, v);                                                        \
        break;

/* ICH_LR<n>_EL2 has no index register; n < 16. */
static uint64_t lr_access(uint32_t n, int write, uint64_t v) {
    switch (n) {
        LR_CASE(0, 12, 0)
        LR_CASE(1, 12, 1)
        LR_CASE(2, 12, 2)
        LR_CASE(3, 12, 3)
        LR_CASE(4, 12, 4)
        LR_CASE(5, 12, 5)
        LR_CASE(6, 12, 6)
        LR_CASE(7, 12, 7)
        LR_CASE(8, 13, 0)
        LR_CASE(9, 13, 1)
        LR_CASE(10, 13, 2)
        LR_CASE(11, 13, 3)
        LR_CASE(12, 13, 4)
        LR_CASE(13, 13, 5)
        LR_CASE(14, 13, 6)
        LR_CASE(15, 13, 7)
    default:
        break;
    }
    return v;
}

uint32_t mq8b_vgic_list_registers(void) {
    return g_list_regs;
}

static uint64_t affinity(uint64_t mpidr) {
    return (mpidr & 0xffffffULL) | ((mpidr >> 8) & 0xff000000ULL); /* Aff3.Aff2.Aff1.Aff0 */
}

void mq8b_vgic_read_state(uint32_t cpu, struct mq8b_vgic_state *s) {
    const uint64_t sgi = g_vgic[cpu < MQ8B_VGIC_MAX_CPUS ? cpu : 0].frame + GICR_SGI;
    uint64_t v;
    s->group = rd32(sgi + GICR_IGROUPR0);
    s->enabled = rd32(sgi + GICR_ISENABLER0);
    s->pending = rd32(sgi + GICR_ISPENDR0);
    s->active = rd32(sgi + GICR_ISACTIVER0);
    s->prio24 = rd32(sgi + GICR_IPRIORITYR + 24U);
    SYSREG_RD(ICC_RPR, v);
    s->running_prio = (uint32_t)v;
    SYSREG_RD(ICC_AP1R0, v);
    s->active_prios = (uint32_t)v;
    SYSREG_RD(ICC_HPPIR1, v);
    s->highest_pending = (uint32_t)v;
}

const struct mq8b_vgic_state *mq8b_vgic_found(uint32_t cpu) {
    return &g_vgic[cpu < MQ8B_VGIC_MAX_CPUS ? cpu : 0].found;
}

int mq8b_vgic_virtual_pending(void) {
    for (uint32_t i = 0; i < g_list_regs; ++i)
        if (lr_access(i, 0, 0) & LR_PENDING) return 1;
    return 0;
}

const char *mq8b_vgic_init_cpu(uint32_t cpu, uint64_t mpidr, uint64_t gicr_base, uint64_t gicr_size,
                               int group0) {
    if (cpu >= MQ8B_VGIC_MAX_CPUS) return "CPU index out of range";
    if (gicr_base == 0 || gicr_size < 0x20000ULL || (gicr_base & 0xffffULL)) return "no redistributor region";
    uint64_t frame = 0, want = affinity(mpidr);
    for (uint64_t off = 0; off + 0x20000ULL <= gicr_size;) {
        uint64_t f = gicr_base + off;
        uint32_t lo = rd32(f + GICR_TYPER), hi = rd32(f + GICR_TYPER + 4);
        if ((uint64_t)hi == want) {
            frame = f;
            break;
        }
        if (lo & GICR_TYPER_LAST) break;
        off += (lo & GICR_TYPER_VLPIS) ? 0x40000ULL : 0x20000ULL;
    }
    if (!frame) return "no redistributor frame matches this CPU's MPIDR";

    /* The firmware's hypervisor may have left with an interrupt it took still active: the redistributor then never
     * signals that one again, and an active priority holds back all others. Nobody will finish them: clear both. */
    g_vgic[cpu].frame = frame;
    mq8b_vgic_read_state(cpu, &g_vgic[cpu].found);
    wr32(frame + GICR_SGI + GICR_ICACTIVER0, 0xffffffffU);
    wr32(frame + GICR_SGI + GICR_ICPENDR0, 0xffffffffU);
    SYSREG_WR(ICC_AP1R0, 0);

    uint64_t vtr;
    SYSREG_RD(ICH_VTR, vtr);
    g_list_regs = (uint32_t)(vtr & 0x1fU) + 1U;

    /* maintenance PPI: priority below the timer's, then enabled (ISENABLER is write-1-to-set) */
    uint64_t prio = frame + GICR_SGI + GICR_IPRIORITYR + (INTID_MAINTENANCE & ~3U);
    uint32_t shift = 8U * (INTID_MAINTENANCE & 3U);
    wr32(prio, (rd32(prio) & ~(0xffU << shift)) | (PRIO_OTHER << shift));
    wr32(frame + GICR_SGI + GICR_ISENABLER0, 1U << INTID_MAINTENANCE);

    g_vgic[cpu].head = g_vgic[cpu].count = 0;
    for (uint32_t i = 0; i < g_list_regs; ++i)
        lr_access(i, 1, 0);
    SYSREG_WR(ICH_AP0R0, 0);
    SYSREG_WR(ICH_AP1R0, 0);
    SYSREG_WR(ICH_VMCR, 0);
    SYSREG_WR(ICH_HCR, ICH_HCR_EN);

    uint64_t ctlr;
    SYSREG_RD(ICC_CTLR, ctlr);
    SYSREG_WR(ICC_CTLR, ctlr | (1ULL << 1)); /* EOImode 1: EOIR drops priority, deactivation is separate */
    SYSREG_WR(ICC_PMR, 0xff);
    SYSREG_WR(ICC_IGRPEN1, 1);
    /* Group 0 registers are Secure-only when GICD_CTLR.DS = 0; touch them only on a one-state GIC */
    if (group0) SYSREG_WR(ICC_IGRPEN0, 1);
    __asm__ volatile("isb" ::: "memory");
    return 0;
}

/* Places intid in a free list register; merges with one already holding it. Returns 0, or -1 if full. */
static int inject(uint32_t intid, int group0) {
    uint64_t elrsr;
    SYSREG_RD(ICH_ELRSR, elrsr);
    for (uint32_t i = 0; i < g_list_regs; ++i) {
        if (elrsr & (1ULL << i)) continue;
        uint64_t lr = lr_access(i, 0, 0);
        if ((uint32_t)lr != intid) continue;
        /* software (SGI) entry: active -> active+pending. A HW entry cannot fire again while its physical
         * interrupt is still active, and pending+active is not allowed with HW = 1. */
        if ((lr >> LR_STATE_SHIFT) == 2U && !(lr & LR_HW)) lr_access(i, 1, lr | LR_PENDING);
        return 0;
    }
    for (uint32_t i = 0; i < g_list_regs; ++i) {
        if (!(elrsr & (1ULL << i))) continue;
        uint64_t prio = group0 ? PRIO_TIMER : PRIO_OTHER;
        uint64_t lr = LR_PENDING | (prio << LR_PRIO_SHIFT) | intid | (group0 ? 0 : LR_GROUP1);
        /* PPIs and SPIs: the guest's virtual EOI deactivates the physical interrupt */
        if (intid >= 16U && intid < INTID_SPECIAL) lr |= LR_HW | ((uint64_t)intid << LR_PINTID_SHIFT);
        lr_access(i, 1, lr);
        return 0;
    }
    return -1;
}

static void refill(struct vgic_cpu *v) {
    while (v->count) {
        uint32_t e = v->queue[v->head];
        if (inject(e & 0x7fffffffU, (int)(e >> 31))) break;
        v->head = (v->head + 1U) % QUEUE_LEN;
        --v->count;
    }
    uint64_t hcr;
    SYSREG_RD(ICH_HCR, hcr);
    hcr = v->count ? (hcr | ICH_HCR_UIE) : (hcr & ~ICH_HCR_UIE);
    SYSREG_WR(ICH_HCR, hcr);
    __asm__ volatile("isb" ::: "memory");
}

uint32_t mq8b_vgic_newly_masked(uint32_t cpu) {
    struct vgic_cpu *v = &g_vgic[cpu < MQ8B_VGIC_MAX_CPUS ? cpu : 0];
    const uint32_t fresh = v->masked & ~v->reported;
    v->reported |= fresh;
    return fresh;
}

void mq8b_vgic_enable_hyp_timer(uint32_t cpu) {
    const uint64_t sgi = g_vgic[cpu < MQ8B_VGIC_MAX_CPUS ? cpu : 0].frame + GICR_SGI;
    const uint32_t shift = 8U * (INTID_HYP_TIMER & 3U);
    wr32(sgi + GICR_IPRIORITYR + 24U, rd32(sgi + GICR_IPRIORITYR + 24U) & ~(0xffU << shift)); /* highest */
    wr32(sgi + GICR_ISENABLER0, 1U << INTID_HYP_TIMER);
}

int mq8b_vgic_handle(uint32_t cpu, int fiq) {
    int hyp_timer = 0;
    struct vgic_cpu *v = &g_vgic[cpu < MQ8B_VGIC_MAX_CPUS ? cpu : 0];
    for (;;) {
        uint64_t intid;
        if (fiq)
            SYSREG_RD(ICC_IAR0, intid);
        else
            SYSREG_RD(ICC_IAR1, intid);
        intid &= 0xffffffULL;
        if (intid >= INTID_SPECIAL && intid < INTID_LPI) break;
#ifdef MQ8B_IDLE_DIAG
        mq8b_diag_irq((uint32_t)intid);
#endif
        /* The maintenance PPI is level: it stays asserted while UIE is set and at most one list register is
         * valid. Refill first (which fills the list registers or clears UIE), or it would fire again at once. */
        if (intid == INTID_MAINTENANCE) refill(v);
        if (fiq)
            SYSREG_WR(ICC_EOIR0, intid); /* priority drop only (EOImode 1) */
        else
            SYSREG_WR(ICC_EOIR1, intid);
        if (intid == INTID_HYP_TIMER) {
            __asm__ volatile("msr cnthp_ctl_el2, xzr\n isb"); /* level: off before it is deactivated */
            hyp_timer = 1;
        }
        /* AppleARMGICv3 enables every PPI of the CPU at start, also those the firmware left asserted (PPI 18 on the
         * Q8B). XNU has no handler for them, so a level one would fire again for good: mask it here instead. */
        if (intid >= 16U && intid < 32U && intid != INTID_VTIMER && intid != INTID_PMU &&
            intid != INTID_MAINTENANCE && intid != INTID_HYP_TIMER) {
            wr32(v->frame + GICR_SGI + GICR_ICENABLER0, 1U << intid);
            __asm__ volatile("dsb sy" ::: "memory");
            SYSREG_WR(ICC_DIR, intid);
            v->masked |= 1U << intid;
            continue;
        }
        int hw = intid >= 16U && intid < INTID_SPECIAL && intid != INTID_MAINTENANCE && intid != INTID_HYP_TIMER;
        /* SGIs and the maintenance PPI end here; LPIs have no active state */
        if (!hw && intid < INTID_SPECIAL) SYSREG_WR(ICC_DIR, intid);
        if (intid == INTID_MAINTENANCE || intid == INTID_HYP_TIMER) continue;
        int group0 = intid == INTID_VTIMER;
        if (v->count || inject((uint32_t)intid, group0)) {
            if (v->count < QUEUE_LEN) {
                v->queue[(v->head + v->count) % QUEUE_LEN] = (uint32_t)intid | ((uint32_t)group0 << 31);
                ++v->count;
            } else if (hw) {
                /* dropped: deactivate it, so a level interrupt (the timer) fires again instead of staying
                 * active for good; a dropped edge interrupt or SGI is lost */
                SYSREG_WR(ICC_DIR, intid);
            }
        }
    }
    refill(v);
    __asm__ volatile("isb" ::: "memory");
    return hyp_timer;
}

/* ISS of an MSR/MRS trap without Rt (bits 9:5) and direction (bit 0): Op0 3, Op2 5, Op1 0, CRn 12, CRm 11 */
#define ISS_SGI1R ((3U << 20) | (5U << 17) | (0U << 14) | (12U << 10) | (11U << 1))
#define ISS_MASK 0x3ffc1eU

int mq8b_vgic_trap_sgi(uint32_t iss, uint64_t value) {
    if ((iss & ISS_MASK) != ISS_SGI1R || (iss & 1U)) return 0;
    SYSREG_WR(ICC_SGI1R, value); /* virtual and physical MPIDRs match, so the target list is valid as is */
    __asm__ volatile("isb" ::: "memory");
    return 1;
}
