.text
.p2align 2
.global hd_enter_glibc
.hidden hd_enter_glibc
.type hd_enter_glibc, %function
hd_enter_glibc:
    // The AArch64 Linux ELF entry ABI passes argc through the stack.
    mov sp, x0
    mov x0, xzr
    mov x29, xzr
    mov x30, xzr
    br x1
.size hd_enter_glibc, . - hd_enter_glibc
.section .note.GNU-stack,"",%progbits
