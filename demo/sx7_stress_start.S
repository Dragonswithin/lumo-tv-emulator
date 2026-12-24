/* SPDX-License-Identifier: GPL-2.0-or-later
 * Entry, exception vectors and call4() of sx7_stress.c. All four cores start
 * here in the secure state. They go on in non-secure SVC mode, as Linux does.
 * TPIDRPRW points to the core's struct, whose first two words are the saved
 * stack pointer and "active".
 */
    .syntax unified
    .cpu    cortex-a9
    .fpu    neon
    .arch_extension sec
    .arm

.equ GIC_CPU,   0xf2100100
.equ GIC,       0xf2101000
.equ USER_VA,   0x20300000

.macro frame                        /* r0 to r12, lr, pc, cpsr on the SVC stack, r4 points to them */
    srsdb   sp!, #0x13
    cps     #0x13
    push    {r0-r12, lr}
    mov     r4, sp
    bic     sp, sp, #7
.endm

.macro resume
    mov     sp, r4
    clrex
    pop     {r0-r12, lr}
    rfeia   sp!
.endm

.macro run_four                     /* r4 to r7 hold the functions, r8 to r11 get the results */
    blx     r4
    mov     r8, r0
    blx     r5
    mov     r9, r0
    blx     r6
    mov     r10, r0
    blx     r7
    mov     r11, r0
.endm

    .text
    .global _start
_start:
    cpsid   if
    mrc     p15, 0, r0, c1, c1, 2   /* let the non-secure state use VFP */
    orr     r0, r0, #0xc00
    mcr     p15, 0, r0, c1, c1, 2
    mrc     p15, 0, r4, c0, c0, 5
    and     r4, r4, #3              /* the number of this core */
    ldr     r1, =(GIC + 0x80)       /* its private interrupts belong to the non-secure state */
    mvn     r0, #0
    str     r0, [r1]
    ldr     r1, =GIC_CPU
    mov     r0, #0xff
    str     r0, [r1, #4]
    mov     r0, #3
    str     r0, [r1]
    cmp     r4, #0
    ldreq   r1, =GIC
    streq   r0, [r1]
    cps     #0x16                   /* monitor mode sets SCR.NS and leaves for SVC mode */
    mrc     p15, 0, r0, c1, c1, 0
    orr     r0, r0, #1
    bic     r0, r0, #0xe
    mcr     p15, 0, r0, c1, c1, 0
    isb
    mov     r0, #0xd3
    msr     spsr_cxsf, r0
    adr     lr, 1f
    movs    pc, lr
1:  ldr     r0, =vectors
    mcr     p15, 0, r0, c12, c0, 0
    mrc     p15, 0, r0, c1, c0, 2   /* coprocessors 10 and 11 */
    orr     r0, r0, #0xf00000
    mcr     p15, 0, r0, c1, c0, 2
    isb
    ldr     sp, =stacks
    add     r0, r4, #1
    add     sp, sp, r0, lsl #14
    mov     r0, r4
    bl      core_main
    b       .
    .ltorg

    .balign 32
vectors:
    b       .
    b       undefined
    b       returned
    b       prefetch_abort
    b       data_abort
    b       .
    b       irq
    b       .

irq:
    sub     lr, lr, #4
    frame
    bl      irq_c
    resume

undefined:
    frame
    mov     r0, r4
    bl      undefined_c
2:  cmp     r0, #0
    bne     fault
    resume

prefetch_abort:
    sub     lr, lr, #4
    frame
    mov     r1, #0
    b       3f
data_abort:
    sub     lr, lr, #8
    frame
    mov     r1, #1
3:  mov     r0, r4
    bl      abort_c
    b       2b

/* u32 call4(const u32 *function, u32 *result, u32 user)
 * Call four functions and return 0, or 1 as soon as one of them faults. */
    .global call4
call4:
    push    {r1, r4-r11, lr}
    mrc     p15, 0, r3, c13, c0, 4
    str     sp, [r3]
    mov     r12, #1
    str     r12, [r3, #4]
    ldmia   r0, {r4-r7}
    cmp     r2, #0
    beq     4f
    mrs     r3, cpsr
    bic     r3, r3, #0x3f           /* user mode, ARM state, interrupts on */
    orr     r3, r3, #0x10
    msr     spsr_cxsf, r3
    ldr     lr, =USER_VA
    movs    pc, lr
4:  run_four
returned:                           /* also the vector of the system call at user_begin */
    mov     r0, #0
5:  mrc     p15, 0, r3, c13, c0, 4
    ldr     sp, [r3]
    mov     r12, #0
    str     r12, [r3, #4]
    cpsie   i
    pop     {r1}
    stmia   r1, {r8-r11}
    pop     {r4-r11, pc}
fault:
    mov     r0, #1
    b       5b
    .ltorg

/* prepare() copies this to USER_VA. */
    .global user_begin
    .global user_end
user_begin:
    run_four
    svc     #0
user_end:

/* The compiler calls these for a division, because a Cortex-A9 cannot divide. */
    .global __aeabi_uidiv
    .global __aeabi_uidivmod
__aeabi_uidiv:
__aeabi_uidivmod:                   /* r0 / r1: quotient in r0, remainder in r1 */
    mov     r2, r1
    mov     r1, #0
    mov     r3, #32
6:  lsls    r0, r0, #1
    adc     r1, r1, r1
    cmp     r1, r2
    subhs   r1, r1, r2
    orrhs   r0, r0, #1
    subs    r3, r3, #1
    bne     6b
    bx      lr

    .bss
    .balign 16
stacks:
    .space  4 << 14
