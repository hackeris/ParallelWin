#ifdef __OHOS__
#include "native_call_frame.h"
// Entry from a verified ARM64 Windows export. x16 and x17 are the export's
// scratch registers and x17 carries the address of the existing fault fallback.
// Use only Windows ABI volatile registers until the per-thread stack is found.
    .text
    .p2align 2
    .global pn_win32k_leaf_entry
    .hidden pn_win32k_leaf_entry
    .hidden pn_win32k_leaf_slots
    .hidden pn_win32k_try_leaf
    .type pn_win32k_leaf_entry, %function
pn_win32k_leaf_entry:
    hint    #38  // BTI jc
    mrs     x15, nzcv
    ubfx    x16, x18, #16, #10
    adrp    x9, pn_win32k_leaf_slots
    add     x9, x9, :lo12:pn_win32k_leaf_slots
    add     x16, x9, x16, lsl #5
    ldar    x9, [x16]
    cbz     x9, .Lfallback
    cmp     x9, x18
    b.ne    .Lfallback
    ldr     x9, [x16, #8]
    mrs     x10, tpidr_el0
    cmp     x9, x10
    b.ne    .Lfallback

    ldp     x10, x11, [x16, #16]   // host SP, host x18
    cbz     x10, .Lfallback
    mov     x12, sp
    mov     sp, x10
    sub     sp, sp, #4096
    sub     sp, sp, #(PN_CALL_FRAME_SIZE - 4096)
    // Build the guest context here so the dispatcher can publish it to
    // other threads without copying register state to a second frame.
    add     x13, sp, #PN_CALL_REGS
    stp     x0, x1, [x13, #0]
    stp     x2, x3, [x13, #16]
    stp     x4, x5, [x13, #32]
    stp     x6, x7, [x13, #48]
    // x9 through x17 were scratch at this Windows export boundary.
    stp     x8, xzr, [x13, #64]
    stp     xzr, xzr, [x13, #80]
    stp     xzr, xzr, [x13, #96]
    stp     xzr, xzr, [x13, #112]
    stp     xzr, xzr, [x13, #128]
    stp     x18, x19, [x13, #144]
    stp     x20, x21, [x13, #160]
    stp     x22, x23, [x13, #176]
    stp     x24, x25, [x13, #192]
    stp     x26, x27, [x13, #208]
    stp     x28, x29, [x13, #224]
    str     x30, [x13, #240]
    str     x12, [sp, #PN_CALL_SP]
    add     x9, x17, #4          // Windows resumes at the RET after the fault site
    str     x9, [sp, #PN_CALL_PC]
    str     x15, [sp, #PN_CALL_PSTATE]

    add     x13, sp, #(PN_CALL_FPSIMD + PN_CALL_VREGS)
    mrs     x9, fpsr
    mrs     x10, fpcr
    stp     w9, w10, [x13, #(PN_CALL_FPSR - PN_CALL_VREGS)]
    stp     q0, q1, [x13, #0]
    stp     q2, q3, [x13, #32]
    stp     q4, q5, [x13, #64]
    stp     q6, q7, [x13, #96]
    stp     q8, q9, [x13, #128]
    stp     q10, q11, [x13, #160]
    stp     q12, q13, [x13, #192]
    stp     q14, q15, [x13, #224]
    stp     q16, q17, [x13, #256]
    stp     q18, q19, [x13, #288]
    stp     q20, q21, [x13, #320]
    stp     q22, q23, [x13, #352]
    stp     q24, q25, [x13, #384]
    stp     q26, q27, [x13, #416]
    stp     q28, q29, [x13, #448]
    stp     q30, q31, [x13, #480]
    mov     x18, x11
    mov     x0, sp
    mov     x1, x17
    bl      pn_win32k_try_leaf
    mov     x16, x0

    add     x13, sp, #(PN_CALL_FPSIMD + PN_CALL_VREGS)
    ldp     q0, q1, [x13, #0]
    ldp     q2, q3, [x13, #32]
    ldp     q4, q5, [x13, #64]
    ldp     q6, q7, [x13, #96]
    ldp     q8, q9, [x13, #128]
    ldp     q10, q11, [x13, #160]
    ldp     q12, q13, [x13, #192]
    ldp     q14, q15, [x13, #224]
    ldp     q16, q17, [x13, #256]
    ldp     q18, q19, [x13, #288]
    ldp     q20, q21, [x13, #320]
    ldp     q22, q23, [x13, #352]
    ldp     q24, q25, [x13, #384]
    ldp     q26, q27, [x13, #416]
    ldp     q28, q29, [x13, #448]
    ldp     q30, q31, [x13, #480]
    ldp     w9, w10, [x13, #(PN_CALL_FPSR - PN_CALL_VREGS)]
    msr     fpsr, x9
    msr     fpcr, x10

    ldr     x12, [sp, #PN_CALL_SP]
    ldr     x15, [sp, #PN_CALL_PSTATE]
    ldr     x17, [sp, #PN_CALL_PC]
    sub     x17, x17, #4
    add     x13, sp, #PN_CALL_REGS
    ldr     x18, [x13, #144]
    ldr     x30, [x13, #240]
    ldr     x8, [x13, #64]
    ldp     x6, x7, [x13, #48]
    ldp     x4, x5, [x13, #32]
    ldp     x2, x3, [x13, #16]
    ldp     x0, x1, [x13, #0]
    mov     sp, x12
    cbz     x16, .Lfallback
    tbnz    x16, #1, .Lresume_ec
    msr     nzcv, x15
    ret
.Lresume_ec:
    add     x17, x17, #4  // skip the trap and branch back to the ARM64EC epilogue
.Lfallback:
    msr     nzcv, x15
    br      x17
    .size pn_win32k_leaf_entry, .-pn_win32k_leaf_entry
#endif

    .section .note.GNU-stack,"",%progbits
