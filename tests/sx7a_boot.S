/* SPDX-License-Identifier: GPL-2.0-or-later
 * Lumo TV Emulator boot check. A complete self-contained test for the
 * virtual SX7A mask ROM handoff, independent of any manufacturer image.
 * The test only uses volatile memory. It never issues a storage command.
 */
.syntax unified
.arm
.cpu cortex-a9
.text

.equ BOOT,      0xfffe0100
.equ RESULTS,   0x00010000
.equ MCU,       0xf5000000
.equ GE,        0xf6001000
.equ STARTUP,   0xf9540800
.equ DIRECT,    0xf9540000
.equ OSD,       0xf9500000
.equ SMALL,     0x33000010
.equ PAGE1,     0x25700000
.equ PAGE2,     0x25ee9000

.macro set offset, value
    ldr     r1, =\value
    str     r1, [r0, #\offset]
.endm

.macro copy_program label, end, address
    ldr     r0, =BOOT + (\label - boot)
    ldr     r1, =\address
    ldr     r2, =(\end - \label) / 4
1:  ldr     r3, [r0], #4
    str     r3, [r1], #4
    subs    r2, r2, #1
    bne     1b
.endm

/* GE2D solid ARGB rectangles. Coordinates and extents use inclusive ends. */
.macro paint x, y, width, height, argb
    set 0x38, ((\x << 16) | \y)
    set 0x40, (((\width - 1) << 16) | (\height - 1))
    set 0xe4, \argb
    set 0x24, 0x80000002
.endm

.macro page at, address, x, y, pitch, size
    ldr     r0, =\at
    set 0, \x
    set 4, \y
    set 8, (0xc0000000 | (\address >> 4))
    set 0x10, \pitch
    set 0x30, \size
    set 0x48, \pitch
    set 0x50, \x
    set 0x54, \y
    set 0x58, (\address >> 4)
    dsb sy
    set 0x20, 0x800117
1:  ldr     r1, [r0, #0x20]
    tst     r1, #0x100
    bne     1b
.endm

#include "sx7a_boot_gpu.S"

boot:
    /* Each secondary independently identifies itself and parks. */
    ldr     r0, =0xf502415c
    set 0, (BOOT + (secondary - boot))
    ldr     r0, =RESULTS
    set 0, 1

    /* The C52 outlives a main-board power cycle. Check the run bit
     * through the bridge before loading its input monitor on cold start. */
    ldr     r0, =MCU
    ldrb    r1, [r0, #0x20]
    tst     r1, #1
    bne     controller_running
    mov     r1, #2
    strb    r1, [r0]
    ldr     r1, =BOOT + (controller - boot)
    ldr     r2, =(controller_end - controller)
1:  ldrb    r3, [r1], #1
    strb    r3, [r0, #3]
    subs    r2, r2, #1
    bne     1b
    mov     r1, #1
    strb    r1, [r0]

controller_running:
    copy_program display, display_end, 0x0bc00000
    copy_program audio, audio_end, 0x0cc00000
    dsb sy
    ldr     r0, =0xf94c00d8
    set 0, 0xabc00000
    ldr     r0, =0xf500ee80
    set 0, 0x60

    /* Wait for both MIPS cores before the first switch. */
    ldr     r0, =RESULTS
1:  ldr     r1, [r0, #16]
    cmp     r1, #0x44
    ldreq   r2, [r0, #20]
    cmpeq   r2, #0x41
    bne     1b

    /* Use GE2D for the background and Utgard for a two-triangle diamond. */
    ldr     r0, =GE
    set 0x2c, 0x5000
    set 0x70, 0x80000000
    set 0x60, 0
    set 0x64, 0x077f0437
    set 0x68, (SMALL >> 4)
    set 0x6c, 480
    paint 0, 0, 480, 270, 0xff54e3ba
    draw_diamond
    page STARTUP, SMALL, 0x03c006a0, 0x021c0336, 0x00780078, 0x01e0010e

    /* A virtual IR frame reaches the C52, which sets mailbox byte 1. */
    ldr     r0, =MCU
1:  ldrb    r1, [r0, #0x31]
    cmp     r1, #0x49
    bne     1b
    ldr     r0, =GE
    set 0x68, (PAGE1 >> 4)
    set 0x6c, 1920
    paint 0, 0, 1920, 1080, 0xff163159
    page DIRECT, PAGE1, 0x0f000000, 0x08700000, 0x01e001e0, 0x07800438

    /* A rear Input press is measured by the C52 on ADC channel 2. */
    ldr     r0, =MCU
1:  ldrb    r1, [r0, #0x32]
    cmp     r1, #0x4b
    bne     1b
    ldr     r0, =GE
    set 0x68, (PAGE2 >> 4)
    paint 0, 0, 1920, 1080, 0xff10202e
    paint 192, 216, 384, 648, 0xff54e3ba
    paint 768, 216, 384, 648, 0xff65adff
    paint 1344, 216, 384, 648, 0xffffbc59
    page OSD, PAGE2, 0x07800000, 0x04380000, 0x01e001e0, 0x07800438
    ldr     r0, =STARTUP
    set 0x20, 0
    b       finished

.balign 16
secondary:
    mrc     p15, 0, r1, c0, c0, 5
    and     r1, r1, #3
    mov     r2, #1
    ldr     r0, =RESULTS
    str     r2, [r0, r1, lsl #2]
finished:
    dsb sy
1:  wfi
    b       1b
.ltorg

/* 8052 instructions. Channel 2 reads 1023 at rest, 250 for Input and
 * zero for Power. The high byte contains the reading shifted right by 2. */
.macro sample_key
    .byte 0x75,0xf1,0x0b       /* MOV ADC,#11 */
    .byte 0x75,0xf1,0x0a       /* MOV ADC,#10 */
    .byte 0xe5,0xb1            /* MOV A,ADC_HI */
.endm

controller:
    .byte 0xd2,0xb7            /* SETB P3.7 (main supply) */
    .byte 0x75,0xcf,0x40       /* Release reset */
    .byte 0x90,0xf8,0x00       /* MOV DPTR,#0xf800 */
    .byte 0x74,0x52,0xf0       /* MOV A,#'R' / MOVX @DPTR,A */
    .byte 0x20,0xb2,0xfd       /* JB P3.2,$ */
    .byte 0xa3,0x74,0x49,0xf0  /* INC DPTR / MOV A,#'I' / MOVX @DPTR,A */
    sample_key
    .byte 0xb4,0x3e,0xf5       /* CJNE A,#62,repeat sample until Input */
    .byte 0xa3,0x74,0x4b,0xf0  /* INC DPTR / MOV A,#'K' / MOVX @DPTR,A */
    sample_key
    .byte 0x70,0xf6            /* JNZ, wait for Power */
    .byte 0xc2,0xb7            /* CLR P3.7 (standby) */
    sample_key
    .byte 0x60,0xf6            /* JZ, wait for release */
    sample_key
    .byte 0x70,0xf6            /* JNZ, wait for a second press */
    .byte 0x90,0xf8,0x01       /* Clear the two events before wake */
    .byte 0xe4,0xf0,0xa3,0xf0  /* CLR A / MOVX @DPTR,A / INC DPTR / MOVX @DPTR,A */
    .byte 0x80                 /* SJMP controller */
    .byte (controller - . - 1) & 0xff
controller_end:
.balign 4
display:
.incbin "display.text"
display_end:
audio:
.incbin "audio.text"
audio_end:

.balign 16
gpu_data:
    diamond_commands
gpu_end:
