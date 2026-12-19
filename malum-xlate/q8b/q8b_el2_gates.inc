/* Q8B EL2 stub: the gate reports and fixes it runs once after ExitBootServices, before XNU (G7 watchdog,
 * G9 PCIe SMMUv3, USB gadget stream in apps_smmu, G11 GPU power). Included by malum_el2.c inside its
 * TARGET_Q8B block, so it shares the stub's console, MMIO helpers and g_handoff; never built on its own. */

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

/* Gate G11 after ExitBootServices: only the two gpucc GDSC words (CX gds_hw_ctrl, GX GDSCR), read-only, as
 * Linux gdsc.c reads them. The prefix goes out before each read, so a protected gpucc that stalls the bus
 * still shows which access it was. */
static void q8b_gpu_power(void) {
    const uint64_t cc = g_handoff.gpucc_base;
    if (cc == 0u) {
        uart_puts("[Q8B-EL2] G11 not checked: no gpucc in the firmware DTB\n");
        return;
    }
    uart_puts("[Q8B-EL2] G11 gpucc ");
    uart_hex(cc);
    uart_puts(" CX GDSC=");
    const uint32_t cx = mmio_read32(cc + MQ8B_GPUCC_CX_GDS_HW_CTRL);
    uart_hex(cx);
    uart_puts(mq8b_gdsc_on(cx) ? " on GX GDSC=" : " off GX GDSC=");
    const uint32_t gx = mmio_read32(cc + MQ8B_GPUCC_GX_GDSCR);
    uart_hex(gx);
    uart_puts(mq8b_gdsc_on(gx) ? " on\n" : " off\n");
}
