/* SPDX-License-Identifier: GPL-2.0-or-later
 * One transport packet through the stream processor (TSP). CPU 0 runs this
 * once in the generated HDMI check, with its other interrupts masked.
 *
 * The tables, the packet and the channel are made up, and a nonzero word
 * stands in for the microcode. tests/sx7a_tsp.c covers the packet parser.
 * This run covers the board around it: DMA addresses in RAM, the register
 * blocks and interrupt 74.
 *
 * Five report words: the acknowledged interrupt, the DMA events before and
 * after the clear, the ring's write pointer, and the interrupt that is still
 * pending. The host reads the payload from the ring itself.
 */
.equ TSP,        0xf5090000
.equ TSP_REPORT, RESULTS + 0x298
.equ TSP_LIST,   0x24000
.equ TSP_SOURCE, 0x24100
.equ TSP_RING,   0x25000

.macro transport_packet
    ldr     r0, =TSP
    set 0, 1
    /* Each word holds a table's offset, entry size and entry count. */
    set 0x2c, 0x01080180             /* message masks */
    set 0x34, 0x01100100             /* commands */
    set 0x38, 0x01100140             /* messages */
    set 0x3c, 0x010c0200             /* channels */
    set 0x58, 0x01280300             /* stream rings */
    set 0x204, 0                     /* channel 0 fills ring 0 */
    set 0x300, TSP_RING
    set 0x304, TSP_RING
    set 0x308, TSP_RING
    set 0x30c, (TSP_RING + 0x800)
    ldr     r0, =(TSP + 0x8000)
    set 0, 0x40000003
    ldr     r0, =TSP
    set 0x200, 0x00170100            /* enabled, whole PES packets, PID 0x100 */
    ldr     r0, =(TSP + 0x9000)
    set 0x200, 0x40183               /* DMA port 0 takes 188-byte packets */
    set 0x400, 0x50100               /* its PID 0x100 belongs to channel 0 */

    ldr     r0, =TSP_LIST
    set 0, TSP_SOURCE
    set 4, 0
    set 8, 187                       /* one packet, less one byte */
    set 12, 0xb6                     /* memory to port, last entry */
    ldr     r0, =TSP_SOURCE
    set 0, 0x10004147                /* sync byte, PES start, PID 0x100 */
    ldr     r1, =0x54530000
    mov     r2, #46
1:  str     r1, [r0, #4]!
    add     r1, r1, #1
    subs    r2, r2, #1
    bne     1b

    ldr     r0, =GIC_DIST
    mov     r1, #1
    strb    r1, [r0, #0x84a]
    mov     r1, #0x40
    strb    r1, [r0, #0x44a]
    set 0x108, (1 << (74 - 64))
    ldr     r0, =(TSP + 0x9800)
    set 4, TSP_LIST
    set 0xe4, 0x20
    dsb     sy
    set 0, 3                         /* start, then validate slot A */
    set 0, 0x13
    ldr     r4, =GIC_CPU
    mov     r2, #0x100000
1:  ldr     r1, [r4, #0x18]
    cmp     r1, #74
    subsne  r2, r2, #1
    bne     1b
    ldr     r2, [r4, #0x0c]
    ldr     r3, =TSP_REPORT
    str     r2, [r3]
    ldr     r1, [r0, #0xe0]
    str     r1, [r3, #4]
    set 0xe8, 0x20
    cmp     r2, #74
    streq   r2, [r4, #0x10]          /* EOI */
    dsb     sy
    ldr     r1, [r0, #0xe0]
    str     r1, [r3, #8]
    ldr     r0, =TSP
    ldr     r1, [r0, #0x300]
    str     r1, [r3, #12]
    ldr     r1, [r4, #0x18]
    str     r1, [r3, #16]
    ldr     r0, =GIC_DIST
    set 0x188, (1 << (74 - 64))
    ldr     r0, =(TSP + 0x8000)
    set 0, 0x40000000
.endm
