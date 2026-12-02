.global _start
.text
// Placed at 0x26740 in ld-linux-aarch64.so.1
// Inputs on entry:
// x0 = addr
// x1 = len
// x2 = prot (w2)
// x3 = flags (w3)
// x4 = fd (w4)
// x5 = offset
// sp has x29, x30

hook_entry:
    // Sign-extend args as original code did
    sxtw    x2, w2
    sxtw    x3, w3
    sxtw    x4, w4

    // Save inputs in temporary registers
    // x15 = addr, x11 = len, x9 = prot, x13 = flags, x12 = fd, x10 = offset
    mov     x15, x0
    mov     x11, x1
    mov     x9,  x2
    mov     x13, x3
    mov     x12, x4
    mov     x10, x5

    // First attempt: standard mmap syscall
    mov     x8, #222            // __NR_mmap
    svc     #0

    // Check if syscall succeeded
    cmn     x0, #1, lsl #12
    b.ls    success

    // Check if error is -EACCES (-13)
    cmn     x0, #13
    b.ne    error

    // Check if fd >= 0
    tbnz    w12, #31, error     // negative fd -> error

    // Check if prot has PROT_EXEC (bit 2 = 4)
    tbz     w9, #2, error       // not executable -> error

    // Fallback: anonymous allocation
    // flags: preserve MAP_FIXED (0x10), add MAP_PRIVATE (0x02) | MAP_ANONYMOUS (0x20) = 0x22
    and     w8, w13, #0x10
    mov     w3, #0x22
    orr     w3, w3, w8
    mov     x0, x15             // addr
    mov     x1, x11             // len
    mov     x2, #3              // PROT_READ | PROT_WRITE
    mov     x4, #-1             // fd = -1
    mov     x5, #0              // offset = 0
    mov     x8, #222            // __NR_mmap
    svc     #0

    cmn     x0, #1, lsl #12
    b.hi    error

    // Save allocated pointer in x14
    mov     x14, x0

    // pread64(fd, p, len, offset)
    mov     x0, x12             // fd
    mov     x1, x14             // buf
    mov     x2, x11             // count
    mov     x3, x10             // offset
    mov     x8, #67             // __NR_pread64
    svc     #0

    // mprotect(p, len, original_prot)
    mov     x0, x14             // addr
    mov     x1, x11             // len
    mov     x2, x9              // prot
    mov     x8, #226            // __NR_mprotect
    svc     #0

    // Return allocated pointer in x0
    mov     x0, x14

success:
    // Jump to original success return at 0x1b53c
    // Return path in ld.so: ldp x29, x30, [sp], #16; ret
    ldp     x29, x30, [sp], #16
    ret

error:
    // Jump to original error path at 0x1b55c
    // Let assembler calculate branch to 0x1b55c
    // Distance from 0x26740 + offset to 0x1b55c is negative (~ -0xb100)
    // We can do: b 0x1b55c
    b       0x1b55c
