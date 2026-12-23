/* SPDX-License-Identifier: GPL-2.0-or-later
 * Events and wake-ups between the four ARM cores, and the locks between
 * processors. sx7a_boot.S includes this file for the generated HDMI check
 * only (DEMO_MIXER). Core 0 runs lock_check and event_first with interrupts
 * masked, before it touches a device. The other cores run event_peer with
 * their number in r1, then park. The macros change r0 and r2-r6, lock_check
 * r1 too. event_vectors belongs behind code that never runs into it.
 * tests/boot_check.py reads the reports.
 *
 * Locks. Core 0 frees each of the 28 hardware locks and reads it twice.
 * Only the first read may return a one.
 *
 * Handshakes. Each core owns one word and must follow all EVENT_ROUNDS
 * rounds. The pause before a round grows from nothing to about half a
 * millisecond. A waiting core then finds the event already pending, still
 * watches for it, is just going to sleep or sleeps.
 *
 * Wake-ups. Core 0 sleeps in WFI. Core 1 masks its interrupts, wakes core
 * 0 with one and releases two locks before it unmasks them, as the stock
 * kernel does. Cores 2 and 3 keep releasing locks of their own. Core 0
 * takes the interrupt and counts how far it gets before the second release
 * arrives. The stock software reuses the memory of that lock soon after a
 * wake-up. A late release damages the next lock there. One step is a
 * release and 128 instructions. */
.equ EVENT_ROUND,  RESULTS + 0x260      /* round, then one word for each peer */
.equ EVENT_ROUNDS, 256
.equ WAKE_REPORT,  RESULTS + 0x2c0
.equ WAKE_ASKED,   0
.equ WAKE_DONE,    4
.equ WAKE_LATE,    8                    /* rounds with more than WAKE_STEPS */
.equ WAKE_LONGEST, 12                   /* steps */
.equ WAKE_ROUNDS,  2048
.equ WAKE_STEPS,   40
.equ WAKE_SGI,     7
.equ LOCK_REPORT,  RESULTS + 0x2d0      /* sums of the first and second reads */

.macro release_lock
    dsb     sy
    sev
.endm

/* Two instructions for each count. */
.macro spin register, count
    ldr     \register, =\count
1:  subs    \register, \register, #1
    bne     1b
.endm

/* The IRQ entry of core 0, with r0 at the CPU interface. The interrupt
 * goes to r2: the sender in bits 12:10 and the number in bits 9:0. */
.macro event_vectors
.balign 32
wake_vectors:
    .rept   6
    b       .
    .endr
    ldr     r2, [r0, #0x0c]
    str     r2, [r0, #0x10]
    subs    pc, lr, #4
.endm

.macro event_clear
    ldr     r4, =EVENT_ROUND
    ldr     r5, =WAKE_REPORT
    mov     r2, #0
    .irp    offset, 0, 4, 8, 12
    str     r2, [r4, #\offset]
    str     r2, [r5, #\offset]
    .endr
    dsb     sy
.endm

.macro lock_bank base
    ldr     r4, =\base
    mov     r1, #14
1:  str     r6, [r4]
    ldr     r5, [r4]
    add     r2, r2, r5
    ldr     r5, [r4]
    add     r3, r3, r5
    str     r6, [r4], #4
    subs    r1, r1, #1
    bne     1b
.endm

.macro lock_check
    mov     r2, #0
    mov     r3, #0
    mov     r6, #1
    lock_bank 0xf5024068
    lock_bank 0xf001404c
    ldr     r4, =LOCK_REPORT
    stm     r4, {r2, r3}
.endm

.macro event_first
    ldr     r4, =EVENT_ROUND
    mov     r3, #0
event_round:
    add     r3, r3, #1
    lsl     r2, r3, #10
2:  subs    r2, r2, #1
    bne     2b
    /* Set the event twice, take the local one and wait for every peer. */
    str     r3, [r4]
    release_lock
    sev
    wfe
event_wait:
    ldr     r2, [r4, #4]
    cmp     r2, r3
    ldreq   r2, [r4, #8]
    cmpeq   r2, r3
    ldreq   r2, [r4, #12]
    cmpeq   r2, r3
    wfene
    bne     event_wait
    dmb     sy
    cmp     r3, #EVENT_ROUNDS
    bne     event_round

    ldr     r2, =BOOT + (wake_vectors - boot)
    mcr     p15, 0, r2, c12, c0, 0
    isb     sy
    ldr     r0, =GIC_DIST
    set 0, 1
    ldr     r0, =GIC_CPU
    set 4, 0xf0
    set 0, 1
    ldr     r4, =WAKE_REPORT
    ldr     r6, =(1 << 10) | WAKE_SGI   /* from core 1 */
    mov     r3, #0
wake_round:
    add     r3, r3, #1
    mov     r2, #0
    dmb     sy
    str     r3, [r4, #WAKE_ASKED]
2:  dsb     sy
    wfi
    cpsie   i
    nop
    cpsid   i
    cmp     r2, r6
    bne     2b
    mov     r5, #0
wake_step:
    ldr     r2, [r4, #WAKE_DONE]
    cmp     r2, r3
    beq     wake_seen
    add     r5, r5, #1
    release_lock
    spin    r2, 64
    b       wake_step
wake_seen:
    ldr     r2, [r4, #WAKE_LATE]
    cmp     r5, #WAKE_STEPS
    addhi   r2, r2, #1
    str     r2, [r4, #WAKE_LATE]
    ldr     r2, [r4, #WAKE_LONGEST]
    cmp     r5, r2
    strhi   r5, [r4, #WAKE_LONGEST]
    cmp     r3, #WAKE_ROUNDS
    bne     wake_round
    b       1f
    .ltorg                              /* keep the constants in reach */
1:
.endm

.macro event_peer
    ldr     r4, =EVENT_ROUND
    mov     r3, #0
event_next:
    ldr     r2, [r4]
    cmp     r2, r3
    wfeeq
    beq     event_next
    dmb     sy
    mov     r3, r2
    str     r3, [r4, r1, lsl #2]
    release_lock
    sev
    cmp     r3, #EVENT_ROUNDS
    bne     event_next

    ldr     r0, =GIC_DIST
    ldr     r4, =WAKE_REPORT
    ldr     r5, =(1 << 16) | WAKE_SGI   /* to core 0 */
    mov     r3, #0
    cmp     r1, #1
    bne     wake_others
wake_next:
    ldr     r2, [r4, #WAKE_ASKED]
    cmp     r2, r3
    beq     wake_next
    mov     r3, r2
    spin    r2, 20000                   /* let core 0 fall asleep */
    cpsid   i
    dsb     sy
    str     r5, [r0, #0xf00]
    release_lock
    str     r3, [r4, #WAKE_DONE]
    release_lock
    cpsie   i
    cmp     r3, #WAKE_ROUNDS
    bne     wake_next
    b       wake_end
wake_others:
    release_lock
    spin    r2, 500
    ldr     r2, [r4, #WAKE_DONE]
    cmp     r2, #WAKE_ROUNDS
    bne     wake_others
wake_end:
.endm
