/* Q8B EL2 stub, diagnostic builds only (build_q8b.py --idle-diag): logs every GIC register access of XNU before
 * it is carried out, so an access the board never answers is the last thing on the console. Stage 2 maps all
 * memory 1:1 except the 2 MiB block that holds GICD, GITS and GICR; those accesses trap and are done here. */
#define HCR_VM (1ULL << 0)
#define S2_BLOCK 0x7fdULL /* AF, inner shareable, read/write, stage 1's memory type, block */
#define S2_TABLES 3U      /* two concatenated level 1 tables (40-bit IPA), one level 2 table for the first GiB */
#define GIC_TRACE_LINES 600U

static uint8_t g_s2_space[(S2_TABLES + 2U) * 4096U];
static uint64_t g_trace_addr, g_trace_value;
static uint32_t g_trace_write, g_trace_lines, g_trace_dots;

/* Returns the HCR_EL2 bit to add, 0 if the GIC is not where the trace can cover it. */
static uint64_t gic_trace_init(void) {
    const uint64_t gic = g_handoff.gicr_base & ~0x1fffffULL;
    if (gic == 0 || gic >= (1ULL << 30)) return 0;
    const uint64_t base = ((uint64_t)(uintptr_t)g_s2_space + 0x1fffULL) & ~0x1fffULL;
    volatile uint64_t *l1 = (volatile uint64_t *)(uintptr_t)base;
    volatile uint64_t *l2 = l1 + 1024;
    for (uint64_t a = base; a < base + S2_TABLES * 4096ULL; a += 64ULL)
        __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy");
    for (uint64_t i = 0; i < 1024ULL; ++i) l1[i] = (i << 30) | S2_BLOCK;
    for (uint64_t i = 0; i < 512ULL; ++i) l2[i] = (i << 21) == gic ? 0ULL : (i << 21) | S2_BLOCK;
    l1[0] = (uint64_t)(uintptr_t)l2 | 3ULL;
    /* 40-bit IPA and PA, 4 KiB granule, walk from level 1, non-cacheable walks (written with the MMU off) */
    const uint64_t vtcr = (1ULL << 31) | (2ULL << 16) | (1ULL << 6) | 24ULL;
    __asm__ volatile("dsb sy\n msr vtcr_el2, %0\n msr vttbr_el2, %1\n isb" ::"r"(vtcr), "r"(base));
    __asm__ volatile("tlbi vmalls12e1\n dsb sy\n isb");
    return HCR_VM;
}

static void gic_trace_line(uint32_t write, uint64_t pa, uint32_t bytes, uint64_t value) {
    const int run = write == g_trace_write && g_trace_lines &&
                    (write ? value == g_trace_value && pa - g_trace_addr <= 8ULL : pa == g_trace_addr);
    g_trace_write = write;
    g_trace_addr = pa;
    g_trace_value = value;
    if (g_trace_lines >= GIC_TRACE_LINES) return;
    if (run) { /* the same value to the next register, or a poll: one dot each, at most 64 */
        if (++g_trace_dots <= 64u) uart_putc('.');
        return;
    }
    g_trace_dots = 0;
    ++g_trace_lines;
    uart_puts(write ? "\n[GIC] W" : "\n[GIC] R");
    uart_putc((char)('0' + bytes));
    uart_puts(" ");
    uart_hex(pa);
    if (write) {
        uart_puts(" <- ");
        uart_hex(value);
    }
    uart_puts(" ");
}

/* LDR/STR (immediate, pre- or post-indexed) come without a decoded syndrome (ISV = 0): builds it from the
 * instruction and does the base register's writeback. 0 if it is another instruction. */
static uint64_t gic_trace_decode(TrapFrame *tf, uint64_t iss) {
    uint64_t word;
    if (!sample_read64(tf->elr & ~7ULL, &word)) return 0;
    const uint32_t insn = (uint32_t)(word >> (8U * (tf->elr & 4ULL)));
    const uint32_t opc = (insn >> 22) & 3u, rn = (insn >> 5) & 31u, rt = insn & 31u;
    if ((insn & 0x3f200400u) != 0x38000400u || opc > 1u || rn == 31u) return 0;
    uint64_t imm = (insn >> 12) & 0x1ffu;
    if (imm & 0x100u) imm |= ~0x1ffULL;
    tf->x[rn] += imm;
    return (iss & 0x3fffffULL & ~(0x1fULL << 16)) | (1ULL << 24) | ((uint64_t)(insn >> 30) << 22) |
           ((uint64_t)rt << 16);
}

/* Data abort from EL1: 1 if it was a GIC access and has been carried out. */
static int gic_trace_abort(TrapFrame *tf, uint64_t iss, uint64_t far) {
    uint64_t hpfar;
    __asm__ volatile("mrs %0, hpfar_el2" : "=r"(hpfar));
    const uint64_t pa = ((hpfar & 0xfffffffff0ULL) << 8) | (far & 0xfffULL);
    if ((iss & (1ULL << 7)) || (pa >> 21) != (g_handoff.gicr_base >> 21)) return 0;
    if (!(iss & (1ULL << 24)) && (iss = gic_trace_decode(tf, iss)) == 0) return 0;
    const uint32_t bytes = 1u << ((iss >> 22) & 3u), rt = (uint32_t)(iss >> 16) & 31u, write = (iss >> 6) & 1u;
    uint64_t v = write && rt < 31u ? tf->x[rt] : 0ULL;
    if (bytes < 8u) v &= (1ULL << (8u * bytes)) - 1ULL;
    con_lock();
    gic_trace_line(write, pa, bytes, v);
    __asm__ volatile("dsb sy");
    if (write) {
        if (bytes == 1u) *(volatile uint8_t *)pa = (uint8_t)v;
        else if (bytes == 2u) *(volatile uint16_t *)pa = (uint16_t)v;
        else if (bytes == 4u) *(volatile uint32_t *)pa = (uint32_t)v;
        else *(volatile uint64_t *)pa = v;
    } else {
        if (bytes == 1u) v = *(volatile uint8_t *)pa;
        else if (bytes == 2u) v = *(volatile uint16_t *)pa;
        else if (bytes == 4u) v = *(volatile uint32_t *)pa;
        else v = *(volatile uint64_t *)pa;
        if (rt < 31u) tf->x[rt] = v;
        if (g_trace_dots == 0u && g_trace_lines < GIC_TRACE_LINES) {
            uart_puts("= ");
            uart_hex(v);
        }
    }
    __asm__ volatile("dsb sy\n isb");
    con_unlock();
    tf->elr += 4ULL;
    return 1;
}

/* Called by q8b_vgic.c for every acknowledged interrupt: names each INTID once. */
void mq8b_diag_irq(uint32_t intid) {
    static uint32_t seen[32];
    if (intid >= 1020u || (seen[intid / 32u] & (1u << (intid % 32u)))) return;
    seen[intid / 32u] |= 1u << (intid % 32u);
    con_lock();
    uart_puts("\n[GIC] first interrupt INTID=");
    uart_hex(intid);
    uart_puts("\n");
    con_unlock();
}
