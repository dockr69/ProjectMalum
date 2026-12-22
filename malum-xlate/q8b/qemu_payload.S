/* Stand-in kernel for qemu_smoke.py: entered at EL1 with the MMU off and x0 = boot_args PA, exactly
 * as the EL2 stub enters XNU. It reports what it was given and powers the machine off through the
 * stub's PSCI relay, so the smoke test sees the whole loader -> stub -> EL1 -> stub -> firmware path.
 * QEMU virt only (PL011 at 0x09000000).
 */
    .text
    .globl _start
_start:
    mov     x19, x0
    ldr     x20, =0x09000000
    adr     x0, msg_entry
    bl      puts
    mrs     x0, CurrentEL
    lsr     x0, x0, #2
    add     x0, x0, #'0'
    bl      putc
    mov     x0, #'\n'
    bl      putc

    /* The stub prints each breadcrumb as "[BREADCRUMB] id=<x1> a0=<x2> a1=<x3>". */
    mov     x1, #0x51               /* physBase, memSize */
    ldr     x2, [x19, #16]
    ldr     x3, [x19, #24]
    bl      crumb
    mov     x1, #0x52               /* topOfKernelData, boot_args PA */
    ldr     x2, [x19, #32]
    mov     x3, x19
    bl      crumb
    mov     x1, #0x53               /* Video.v_baseAddr, v_display */
    ldr     x2, [x19, #40]
    ldr     x3, [x19, #48]
    bl      crumb
    mov     x1, #0x54               /* Video.v_width, v_height */
    ldr     x2, [x19, #64]
    ldr     x3, [x19, #72]
    bl      crumb

    ldr     x0, =0x84000008         /* PSCI SYSTEM_OFF, relayed by the stub */
    hvc     #0
1:  wfe
    b       1b

crumb:
    ldr     x0, =0x77770003         /* MALUM_HVC_BREADCRUMB */
    hvc     #0
    ret

putc:
    ldr     w9, [x20, #0x18]
    tbnz    w9, #5, putc
    str     w0, [x20]
    ret

puts:
    mov     x10, x30
    mov     x11, x0
2:  ldrb    w0, [x11], #1
    cbz     w0, 3f
    bl      putc
    b       2b
3:  mov     x30, x10
    ret

msg_entry:
    .asciz  "[Q8B-PAYLOAD] EL1 entry, CurrentEL="
