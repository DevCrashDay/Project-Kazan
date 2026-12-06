// Generates the ARM32 machine code for the guest setjmp/longjmp thunks.
// Assembled with the NDK for armv7 (softfp, AAPCS), then dumped as words that
// are embedded in tools/arm64/host/src/thunks.c.
    .syntax unified
    .arm
    .text

// int setjmp(jmp_buf env) — env in r0. Our layout (within the 256-byte bionic
// jmp_buf): r4-r11 at 0..28, sp at 32, lr at 36, d8-d15 at 40..103.
    .global thunk_setjmp
    .type thunk_setjmp, %function
thunk_setjmp:
    stmia   r0, {r4-r11}
    str     sp, [r0, #32]
    str     lr, [r0, #36]
    add     ip, r0, #40
    vstmia  ip, {d8-d15}
    mov     r0, #0
    bx      lr
    .size thunk_setjmp, . - thunk_setjmp

// void longjmp(jmp_buf env, int value) — env in r0, value in r1.
    .global thunk_longjmp
    .type thunk_longjmp, %function
thunk_longjmp:
    ldmia   r0, {r4-r11}
    ldr     sp, [r0, #32]
    ldr     ip, [r0, #36]
    add     lr, r0, #40
    vldmia  lr, {d8-d15}
    mov     r0, r1
    cmp     r0, #0
    moveq   r0, #1
    bx      ip
    .size thunk_longjmp, . - thunk_longjmp
