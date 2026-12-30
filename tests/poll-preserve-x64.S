#ifdef __x86_64__
    .text
    .p2align 4
    .globl poll_preserve
    .seh_proc poll_preserve
// Return {nonvolatile-corruption flags, NTSTATUS} as a 64-bit integer.
// Arguments: syscall, handle, BOOLEAN alertable, LARGE_INTEGER* timeout.
poll_preserve:
    .macro SAVE reg
        pushq %\reg
        .seh_pushreg %\reg
    .endm
    SAVE rbx
    SAVE rbp
    SAVE rsi
    SAVE rdi
    SAVE r12
    SAVE r13
    SAVE r14
    SAVE r15
    subq $248,%rsp
    .seh_stackalloc 248
    .macro XSTORE num
        movaps %xmm\num, (32+16*(\num-6))(%rsp)
        .seh_savexmm %xmm\num, (32+16*(\num-6))
    .endm
    .irp i,6,7,8,9,10,11,12,13,14,15
        XSTORE \i
    .endr
    .seh_endprologue
    stmxcsr 192(%rsp)
    fnstcw 196(%rsp)
    movq %rcx,%r10
    movq %rdx,%rcx
    movl %r8d,%edx
    movq %r9,%r8
    movq %rsp,%rbp
    movabsq $0x1122334455667788,%rbx
    movabsq $0x2233445566778899,%rsi
    movabsq $0x33445566778899aa,%rdi
    movabsq $0x445566778899aabb,%r12
    movabsq $0x5566778899aabbcc,%r13
    movabsq $0x66778899aabbccdd,%r14
    movabsq $0x778899aabbccddee,%r15
    movq %r15,224(%rsp)
    .irp i,6,7,8,9,10,11,12,13,14,15
        movaps .Lsentinel+16*(\i-6)(%rip),%xmm\i
    .endr
    callq *%r10
    movl %eax,%eax
    xorl %edx,%edx
    cmpq %rbp,%rsp
    je 1f
    orl $1,%edx
1:
    .macro GPR reg, pattern
        movabsq $\pattern,%r11
        cmpq %r11,%\reg
        je 1f
        orl $2,%edx
1:
    .endm
    GPR rbx,0x1122334455667788
    GPR rsi,0x2233445566778899
    GPR rdi,0x33445566778899aa
    GPR r12,0x445566778899aabb
    GPR r13,0x5566778899aabbcc
    GPR r14,0x66778899aabbccdd
    GPR r15,0x778899aabbccddee
    cmpq %r11,224(%rsp)
    je 1f
    orl $4,%edx
1:
    .irp i,6,7,8,9,10,11,12,13,14,15
        pcmpeqb .Lsentinel+16*(\i-6)(%rip),%xmm\i
        pmovmskb %xmm\i,%r11d
        cmpl $65535,%r11d
        je 1f
        orl $(1<<\i),%edx
1:
        movaps (32+16*(\i-6))(%rsp),%xmm\i
    .endr
    stmxcsr 200(%rsp)
    fnstcw 204(%rsp)
    movl 192(%rsp),%r11d
    xorl 200(%rsp),%r11d
    testl $0xffc0,%r11d
    jz 1f
    orl $8,%edx
1:  movw 196(%rsp),%r11w
    cmpw 204(%rsp),%r11w
    je 1f
    orl $16,%edx
1:  ldmxcsr 192(%rsp)
    fldcw 196(%rsp)
    shlq $32,%rdx
    orq %rdx,%rax
    addq $248,%rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rbx
    retq
    .seh_endproc
    .section .rdata,"dr"
    .p2align 4
.Lsentinel:
    .irp i,6,7,8,9,10,11,12,13,14,15
        .quad 0x123456789abcf000+\i
        .quad 0x709876543211f010-\i
    .endr
#endif
