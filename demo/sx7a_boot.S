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
.equ GIC_CPU,   0xf2100100
.equ GIC_DIST,  0xf2101000
.equ MIX_CTRL,  0xf954180c
.equ MIX_IRQ,   116
.equ MIX_LINE,  (1 << (MIX_IRQ - 96))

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

/* A local branch with an explicit return address keeps the ROM free
 * of ARM call relocations, even with an assembler that emits veneers. */
.macro wait_frame
    adr     lr, 9f
    b       frame_irq
9:
.endm

boot:
    /* Mask exception entry. WFI still wakes for an IRQ asserted by
     * the CPU interface. Acknowledge it here without a vector table. */
    cpsid   if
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
    /* Route just the rising edge of the frame interrupt to CPU 0.
     * The two mixer sources share a single interrupt at the GIC. */
    ldr     r0, =GIC_DIST
    ldr     r1, [r0, #0xc1c]
    orr     r1, r1, #0x200
    str     r1, [r0, #0xc1c]
    mov     r1, #1
    strb    r1, [r0, #0x874]
    mov     r1, #0x40
    strb    r1, [r0, #0x474]
    set 0x10c, MIX_LINE
    set 0, 1
    ldr     r0, =GIC_CPU
    set 4, 0xf0
    set 0, 1
    ldr     r0, =MIX_CTRL
    set 0, 0xc00
    page STARTUP, SMALL, 0x03c006a0, 0x021c0336, 0x00780078, 0x01e0010e

    /* The C52 sets mailbox byte 1 only after decoding an OK frame. */
1:  wait_frame
    ldr     r0, =MCU
    ldrb    r1, [r0, #0x31]
    cmp     r1, #0x49
    bne     1b
    ldr     r0, =GE
    set 0x68, (PAGE1 >> 4)
    set 0x6c, 1920
    paint 0, 0, 1920, 1080, 0xff163159
    /* Exercise the first primary switch with IRQ 116 masked. Clear
     * earlier pending edges, let the mixer complete the flip and sample
     * the GIC before unmasking. Read back the result inside the guest. */
    ldr     r0, =GIC_DIST
    set 0x18c, MIX_LINE
    set 0x28c, MIX_LINE
    dsb sy
    page DIRECT, PAGE1, 0x0f000000, 0x08700000, 0x01e001e0, 0x07800438
    ldr     r0, =GIC_DIST
    ldr     r2, [r0, #0x20c]
    and     r2, r2, #MIX_LINE
    ldr     r3, =RESULTS
    str     r2, [r3, #36]
    ldr     r1, =GIC_CPU
    ldr     r2, [r1, #0x18]    /* Highest pending ID visible at CPU 0 */
    str     r2, [r3, #40]
    set 0x10c, MIX_LINE
    dsb sy
    wait_frame
    ldr     r3, =RESULTS
    str     r2, [r3, #44]

    /* A rear Input press is measured by the C52 on ADC channel 2. */
1:  wait_frame
    ldr     r0, =MCU
    ldrb    r1, [r0, #0x32]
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
    ldr     r0, =GIC_DIST
    set 0x18c, MIX_LINE
    ldr     r0, =MIX_CTRL
    set 0, 0xc0000
    set 0, 0
    b       finished

/* Return the interrupt ID in r2. Poll once before sleeping so an edge
 * already pending on entry can be acknowledged immediately. */
frame_irq:
    ldr     r0, =GIC_CPU
1:  ldr     r2, [r0, #0x0c]
    cmp     r2, #MIX_IRQ
    beq     2f
    dsb sy
    wfi
    b       1b
2:  ldr     r3, =MIX_CTRL
    ldr     r4, [r3, #0x14]
    ldr     r1, =0xc0c00
    str     r1, [r3]
    mov     r1, #0xc00
    str     r1, [r3]
    dsb sy
    str     r2, [r0, #0x10]
    ldr     r3, =RESULTS
    ldr     r1, [r3, #32]
    add     r1, r1, #1
    str     r1, [r3, #32]
    str     r4, [r3, #48]
    bx      lr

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

/* The virtual receiver drives P3.2 low for each mark. Time each high
 * space with Timer 0 in 16-bit mode. At 12 clocks per timer count
 * one NEC unit is 6912 counts, or 27 in TH0. */
.macro measure_space
    .byte 0x75,0x8a,0x00       /* MOV TL0,#0 */
    .byte 0x75,0x8c,0x00       /* MOV TH0,#0 */
    .byte 0x30,0xb2,0xfd       /* JNB P3.2,$ */
    .byte 0xd2,0x8c            /* SETB TR0 */
    .byte 0x20,0xb2,0xfd       /* JB P3.2,$ */
    .byte 0xc2,0x8c            /* CLR TR0 */
    .byte 0xe5,0x8c            /* MOV A,TH0 */
.endm

controller:
    .byte 0xd2,0xb7            /* SETB P3.7 (main supply) */
    .byte 0x75,0xcf,0x40       /* Release reset */
    /* Present a synthetic sink on the four main inputs. Keep the
     * hot-plug pins low while copying code ROM to XRAM fc00..ffff. */
    .byte 0x53,0x80,0xf8       /* ANL P0,#0xf8 */
    .byte 0xc2,0x93            /* CLR P1.3 */
    .byte 0x90,0xfb,0x04,0xe4,0xf0
    .byte 0x78,0x00            /* MOV R0,#0 */
load_ddc:
    .byte 0xe8,0x90            /* MOV A,R0 / MOV DPTR,#sink */
    .byte (sink-controller) >> 8, (sink-controller) & 255
    .byte 0x93                 /* MOVC A,@A+DPTR */
    .byte 0x88,0x82            /* MOV DPL,R0 */
    .byte 0x75,0x83,0xfc,0xf0  /* MOV DPH,#0xfc / MOVX @DPTR,A */
    .rept 3
    .byte 0x05,0x83,0xf0       /* INC DPH / MOVX @DPTR,A */
    .endr
    .byte 0x08,0xe8,0x70       /* INC R0 / MOV A,R0 / JNZ load_ddc */
    .byte (load_ddc - . - 1) & 255
    .byte 0x90,0xfb,0x04,0x74,0x0f,0xf0
    .byte 0x43,0x80,0x07       /* ORL P0,#7 */
    .byte 0xd2,0x93            /* SETB P1.3 */
    .byte 0x90,0xf8,0x00       /* MOV DPTR,#0xf800 */
    .byte 0x74,0x52,0xf0       /* MOV A,#'R' / MOVX @DPTR,A */
    .byte 0x75,0x89,0x01       /* MOV TMOD,#1 */
ir_wait:
    .byte 0x20,0xb2,0xfd       /* JB P3.2,$ */
    measure_space
    .byte 0x24,0x5e            /* ADD A,#-162 (leader space >= 6 units) */
    .byte 0x50                 /* JNC ir_wait */
    .byte (ir_wait - . - 1) & 0xff
    .byte 0x90,0xf8,0x04       /* MOV DPTR,#0xf804 (frame readback) */
    .byte 0x78,0x30,0x7e,0x04  /* MOV R0,#0x30 / MOV R6,#4 */
ir_byte:
    .byte 0x7f,0x08            /* MOV R7,#8 */
ir_bit:
    measure_space
    .byte 0x24,0xca            /* Carry set for a long space (>= 2 units) */
    .byte 0xe6,0x13,0xf6       /* MOV A,@R0 / RRC A / MOV @R0,A */
    .byte 0xdf                 /* DJNZ R7,ir_bit */
    .byte (ir_bit - . - 1) & 0xff
    .byte 0xf0,0xa3,0x08       /* MOVX @DPTR,A / INC DPTR / INC R0 */
    .byte 0xde                 /* DJNZ R6,ir_byte */
    .byte (ir_byte - . - 1) & 0xff
    .byte 0x30,0xb2,0xfd       /* JNB P3.2,$ (stop mark) */
    /* Match the address, command and both complements. A different
     * button remains visible in the mailbox but cannot advance the test. */
    .byte 0xe5,0x30,0xb4,0x04
    .byte (ir_wait - . - 1) & 0xff
    .byte 0xe5,0x31,0xb4,0xfb
    .byte (ir_wait - . - 1) & 0xff
    .byte 0xe5,0x32,0xb4,0x44
    .byte (ir_wait - . - 1) & 0xff
    .byte 0xe5,0x33,0xb4,0xbb
    .byte (ir_wait - . - 1) & 0xff
    .byte 0x90,0xf8,0x00       /* MOV DPTR,#0xf800 */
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
    .byte 0x02,0x00,0x00       /* LJMP 0 (controller) */
#include "../hardware/lumo-demo-sink.h"
sink:
    .byte 0
    .fill 6,1,255
    .space 119
    .byte 1,5                  /* Extension count and base checksum */
    .set checksum,0
    .irp octet, SX7A_DEMO_CTA
    .byte \octet
    .set checksum,checksum - \octet
    .endr
    .space 255 - (. - sink)
    .byte checksum & 255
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
