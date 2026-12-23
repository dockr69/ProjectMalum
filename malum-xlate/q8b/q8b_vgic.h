/* Timer relay through the GICv3 virtual CPU interface (EL2 stub, TARGET_Q8B).
 *
 * XNU (26B131) takes its virtual timer, INTID 27, as a Group 0 FIQ and makes INTIDs 25-30 Group 0 by
 * writing GICR_IGROUPR0. On a GIC with two security states (GICD_CTLR.DS = 0) Non-secure writes to
 * IGROUPR0 are ignored, so the timer would arrive as a Group 1 IRQ instead. With the relay on, every
 * physical interrupt is taken at EL2 (HCR_EL2.IMO = FMO = 1), acknowledged there and injected through
 * the ICH list registers: INTID 27 as virtual Group 0 (vFIQ), everything else as virtual Group 1. XNU's
 * ICC_* accesses go to the virtual CPU interface; its ICC_SGI1R writes trap and are re-issued.
 * Design notes: docs/superpowers/specs/2026-12-16-radxa-dragon-q8b-port-design.md, Stage 2.
 */
#ifndef MQ8B_VGIC_H
#define MQ8B_VGIC_H

#include <stdint.h>

#define MQ8B_VGIC_MAX_CPUS 8U

/* This CPU's SGIs and PPIs (GICR_*R0) and its physical CPU interface, for reports. */
struct mq8b_vgic_state {
    uint32_t group, enabled, pending, active, prio24; /* prio24: priorities of INTIDs 24-27 */
    uint32_t running_prio, active_prios, highest_pending;
};
void mq8b_vgic_read_state(uint32_t cpu, struct mq8b_vgic_state *s);
/* The state mq8b_vgic_init_cpu found before it cleared what the firmware had left active or pending. */
const struct mq8b_vgic_state *mq8b_vgic_found(uint32_t cpu);
/* PPIs (bit = INTID) masked since the last call because XNU has no handler for them, each reported once. */
uint32_t mq8b_vgic_newly_masked(uint32_t cpu);
void mq8b_diag_irq(uint32_t intid); /* diagnostic stubs: malum_el2.c */
void mq8b_vgic_enable_hyp_timer(uint32_t cpu);
/* 1 if a list register holds a pending interrupt for XNU. */
int mq8b_vgic_virtual_pending(void);

/* Prepares this CPU: finds its redistributor frame in [gicr_base, gicr_base + gicr_size) by MPIDR
 * affinity, enables the maintenance PPI there, sets up the physical CPU interface for EL2 (PMR, EOImode 1,
 * Group 1 enable, Group 0 enable only if group0 is nonzero) and enables the virtual CPU interface.
 * Returns NULL on success or a static reason; then the caller must leave HCR_EL2.IMO/FMO clear. */
const char *mq8b_vgic_init_cpu(uint32_t cpu, uint64_t mpidr, uint64_t gicr_base, uint64_t gicr_size,
                               int group0);

/* Handles the physical interrupts pending for this CPU: fiq selects Group 0 (ICC_IAR0) over Group 1. Returns 1 if
 * EL2's own timer (CNTHP, INTID 26, for diagnostic stubs) was among them; it is stopped then, not given to XNU. */
int mq8b_vgic_handle(uint32_t cpu, int fiq);

/* If iss (ESR_EL2.ISS of an EC 0x18 trap) is a write to ICC_SGI1R_EL1, re-issues it with value and
 * returns 1; else returns 0. */
int mq8b_vgic_trap_sgi(uint32_t iss, uint64_t value);

/* Number of list registers, valid after mq8b_vgic_init_cpu succeeded. */
uint32_t mq8b_vgic_list_registers(void);

#endif
