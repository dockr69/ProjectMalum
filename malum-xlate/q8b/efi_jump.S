/* mq8b_enter_stub(x0 = stub entry PA, x1 = handoff PA): leave UEFI's EL2 translation regime.
 *
 * Preconditions: called at EL2 after ExitBootServices, from identity-mapped code, with the stub,
 * handoff and managed range already cleaned to PoC. Turning SCTLR_EL2.M/C/I off keeps fetching from
 * the same physical addresses because UEFI maps memory 1:1. The stub then runs with the MMU off, as
 * it does on the Pi 5 where the firmware enters it that way.
 */
    .text
    .p2align 2
    .globl mq8b_enter_stub
mq8b_enter_stub:
    msr     daifset, #0xf
    mov     x9, x0
    mrs     x10, sctlr_el2
    bic     x10, x10, #1            /* M */
    bic     x10, x10, #(1 << 2)     /* C */
    bic     x10, x10, #(1 << 12)    /* I */
    dsb     sy
    msr     sctlr_el2, x10
    isb
    ic      iallu
    tlbi    alle2
    dsb     sy
    isb
    mov     x0, x1
    br      x9
