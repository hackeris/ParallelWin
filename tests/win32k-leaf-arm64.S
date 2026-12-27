// unsigned check_leaf_registers(entry, hwnd, atom, expected);
// Call the win32u export directly so a user32 wrapper cannot alter the sample.
    .text
    .globl check_leaf_registers
    .p2align 2
check_leaf_registers:
    stp     x29, x30, [sp, #-96]!
    stp     x19, x20, [sp, #16]
    stp     x21, x22, [sp, #32]
    stp     x23, x24, [sp, #48]
    str     q8, [sp, #64]
    mov     x29, sp
    mov     x19, x0
    mov     x20, x18
    mov     x21, sp
    mov     x22, x3
    mrs     x23, fpcr
    mrs     x24, fpsr
    mov     x0, x1
    mov     x1, x2
    movi    v8.16b, #0xa5
    movi    v31.16b, #0x5a
    movz    x10, #0xa000, lsl #16
    msr     nzcv, x10
    blr     x19
    mrs     x9, nzcv

    mov     w8, #1
    cmp     x0, x22
    b.ne    .Lfinish
    mov     w8, #2
    cmp     x18, x20
    b.ne    .Lfinish
    mov     w8, #3
    cmp     sp, x21
    b.ne    .Lfinish
    mov     w8, #4
    movz    x10, #0xa000, lsl #16
    cmp     x9, x10
    b.ne    .Lfinish
    mov     w8, #5
    mrs     x10, fpcr
    cmp     x10, x23
    b.ne    .Lfinish
    mov     w8, #6
    mrs     x10, fpsr
    cmp     x10, x24
    b.ne    .Lfinish
    mov     w8, #7
    movi    v0.16b, #0xa5
    cmeq    v0.16b, v0.16b, v8.16b
    uminv   b0, v0.16b
    umov    w10, v0.b[0]
    cmp     w10, #255
    b.ne    .Lfinish
    mov     w8, #8
    movi    v0.16b, #0x5a
    cmeq    v0.16b, v0.16b, v31.16b
    uminv   b0, v0.16b
    umov    w10, v0.b[0]
    cmp     w10, #255
    b.ne    .Lfinish
    mov     w8, #0
.Lfinish:
    mov     w0, w8
    mov     sp, x21
    mov     x18, x20
    msr     fpcr, x23
    msr     fpsr, x24
    ldr     q8, [sp, #64]
    ldp     x23, x24, [sp, #48]
    ldp     x21, x22, [sp, #32]
    ldp     x19, x20, [sp, #16]
    ldp     x29, x30, [sp], #96
    ret
