/* Q8B EL2 stub, diagnostic builds only (build_q8b.py --idle-diag): logs every GIC register access of XNU before
 * it is carried out, so an access the board never answers is the last thing on the console. Stage 2 maps all
 * XNU's memory 1:1 and nothing else; every other access traps and is done here. */
#define HCR_VM (1ULL << 0)
#define S2_BLOCK 0x7fdULL /* AF, inner shareable, read/write, stage 1's memory type, block */
#define S2_TABLES 6U      /* two concatenated level 1 tables (40-bit IPA), level 2 and 3 for both ends of the memory */
#define GIC_TRACE_LINES 600U

static uint8_t g_s2_space[(S2_TABLES + 2U) * 4096U];
static uint64_t g_trace_addr, g_trace_value;
static uint32_t g_trace_write, g_trace_lines, g_trace_dots;

/* Entry of `table` at `index` for the 1:1 range [lo, hi): a block or page if the range covers it, the table
 * `next` if it covers a part, otherwise invalid. */
static uint64_t s2_entry(uint64_t va, uint64_t size, uint64_t lo, uint64_t hi, uint64_t next) {
    if (va >= hi || va + size <= lo) return 0;
    if (va >= lo && va + size <= hi) return va | (size == 0x1000ULL ? S2_BLOCK | 2ULL : S2_BLOCK);
    return next | 3ULL;
}

/* XNU reaches only its own memory: a speculative access of the CPU cannot leave it either. Everything else
 * traps, is logged and done here. Returns the HCR_EL2 bit to add. */
static uint64_t gic_trace_init(void) {
    const uint64_t lo = g_handoff.phys_base, hi = lo + g_handoff.mem_size;
    const uint64_t base = ((uint64_t)(uintptr_t)g_s2_space + 0x1fffULL) & ~0x1fffULL;
    for (uint64_t a = base; a < base + S2_TABLES * 4096ULL; a += 64ULL)
        __asm__ volatile("dc civac, %0" ::"r"(a) : "memory");
    __asm__ volatile("dsb sy");
    volatile uint64_t *l1 = (volatile uint64_t *)(uintptr_t)base;
    /* pages 2 and 3: level 2 and 3 for the start of the range, 4 and 5: for its end */
    for (uint64_t i = 0; i < 1024ULL; ++i)
        l1[i] = s2_entry(i << 30, 1ULL << 30, lo, hi, base + (i == lo >> 30 ? 0x2000ULL : 0x4000ULL));
    for (uint64_t e = 0; e < 2ULL; ++e) {
        const uint64_t at = e ? hi - 1ULL : lo, l2 = base + 0x2000ULL + e * 0x2000ULL;
        const uint64_t gib = at & ~0x3fffffffULL, mib2 = at & ~0x1fffffULL;
        for (uint64_t i = 0; i < 512ULL; ++i) {
            const uint64_t va = gib + (i << 21);
            const uint64_t l3 = base + (va == (lo & ~0x1fffffULL) ? 0x3000ULL : 0x5000ULL);
            ((volatile uint64_t *)l2)[i] = s2_entry(va, 1ULL << 21, lo, hi, l3);
            ((volatile uint64_t *)(l2 + 0x1000ULL))[i] = s2_entry(mib2 + (i << 12), 0x1000ULL, lo, hi, 0);
        }
    }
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
    if ((iss & (1ULL << 7)) || (pa >= g_handoff.phys_base && pa < g_handoff.phys_base + g_handoff.mem_size)) return 0;
    if (!(iss & (1ULL << 24)) && (iss = gic_trace_decode(tf, iss)) == 0) return 0;
    const uint32_t bytes = 1u << ((iss >> 22) & 3u), rt = (uint32_t)(iss >> 16) & 31u, write = (iss >> 6) & 1u;
    uint64_t v = write && rt < 31u ? tf->x[rt] : 0ULL;
    if (bytes < 8u) v &= (1ULL << (8u * bytes)) - 1ULL;
    con_lock();
    if ((pa >> 21) != (g_handoff.gicr_base >> 21)) {
        /* Not the GIC: the kernel has no other device, so this address is meant for Apple's virtual machine. It is
         * a Qualcomm register here: name the code, do not touch it, answer as QEMU does. */
        uart_puts(write ? "\n!stray W" : "\n!stray R");
        uart_putc((char)('0' + bytes));
        uart_puts(" ");
        uart_hex(pa);
        step_hex(v);
        step_hex(tf->elr);
        step_hex(tf->x[30]);
        uint64_t next, lr, fp = tf->x[29];
        for (uint32_t i = 0; i < 6u && sample_read64(fp, &next) && sample_read64(fp + 8ULL, &lr) && next > fp; ++i) {
            step_hex(lr);
            fp = next;
        }
        uart_puts("\n");
        con_unlock();
        /* as in QEMU, where XNU is known to boot: 0 from the string registers at 0x400000, all ones elsewhere */
        if (!write && rt < 31u) tf->x[rt] = pa < 0x8000000ULL ? 0ULL : bytes < 8u ? (1ULL << (8u * bytes)) - 1ULL : ~0ULL;
        tf->elr += 4ULL;
        return 1;
    }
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
