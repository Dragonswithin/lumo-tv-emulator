/* SPDX-License-Identifier: GPL-2.0-or-later
 * ARM test for the virtual GMAC on the 488 board. The peer is just a pair
 * of shared memory queues in tests.ethernet_check. No network protocols.
 * One enhanced descriptor per ring. Both should wrap back to the base.
 */
.equ LAN_TX,    0x20000
.equ LAN_RX,    0x20020
.equ LAN_DATA,  0x20100
.equ LAN_IRQ,   61

.macro lan_status
    mov     r1, #0x41             /* PHY 0, basic status register */
    str     r1, [r8, #0x10]
1:  ldr     r1, [r8, #0x10]
    tst     r1, #1
    bne     1b
    ldr     r1, [r8, #0x14]
.endm

.macro lan_report stage
    dsb     sy
    mov     r1, #\stage
    str     r1, [r10]
.endm

.macro lan_ack offset
    ldr     r0, =GIC_CPU
    movw    r3, #1023
1:  ldr     r2, [r0, #0x0c]
    cmp     r2, r3
    bne     2f
    dsb     sy
    wfi
    b       1b
2:  str     r2, [r10, #\offset]
    ldr     r1, [r9, #0x14]
    str     r1, [r10, #(\offset + 4)]
    str     r1, [r9, #0x14]      /* clear the level before EOI */
    dsb     sy
    str     r2, [r0, #0x10]
.endm

    ldr     r8, =0xf5030000
    add     r9, r8, #0x1000
    ldr     r10, =0x12000
    mov     r1, #1
    str     r1, [r9]
    ldr     r1, [r8, #0x20]
    str     r1, [r10, #4]
    lan_status
    str     r1, [r10, #8]
    lan_report 1
3:  lan_status
    tst     r1, #4
    beq     3b
    str     r1, [r10, #12]

    ldr     r0, =GIC_DIST
    mov     r1, #1
    strb    r1, [r0, #(0x800 + LAN_IRQ)]
    mov     r1, #0x40
    strb    r1, [r0, #(0x400 + LAN_IRQ)]
    set     0x104, (1 << (LAN_IRQ - 32))
    set     0, 1
    ldr     r0, =GIC_CPU
    set     4, 0xf0
    set     0, 1

    ldr     r0, =LAN_RX
    set     8, LAN_DATA
    set     4, 0x8080             /* end of ring, 128 bytes */
    set     0, 0x80000000
    ldr     r0, =LAN_TX
    adr     r1, lan_frame
    str     r1, [r0, #8]
    set     4, 64
    set     0, 0xf0200000         /* owned, interrupt, first, last, end of ring */
    dsb     sy
    mov     r0, r8
    set     0, 12                 /* enable MAC transmit and receive */
    mov     r0, r9
    set     0x0c, LAN_RX
    set     0x10, LAN_TX
    set     0x1c, 0x10000         /* normal summary only, both sources masked */
    set     0x18, 0x2002
    set     4, 1                  /* transmit poll demand */
    dsb     sy
    ldr     r1, [r9, #0x14]
    str     r1, [r10, #16]
    ldr     r2, =GIC_CPU
    ldr     r1, [r2, #0x18]
    str     r1, [r10, #20]
    set     0x1c, 0x10041
    lan_ack 24
    ldr     r1, [r9, #0x48]
    str     r1, [r10, #32]
    lan_report 2
    lan_ack 36
    ldr     r1, [r9, #0x4c]
    str     r1, [r10, #44]
    ldr     r1, [r9, #0x14]
    str     r1, [r10, #48]
    ldr     r2, =LAN_DATA
    ldr     r1, [r2, #60]
    str     r1, [r10, #52]
    lan_report 3
4:  lan_status
    tst     r1, #4
    bne     4b
    str     r1, [r10, #56]
    lan_report 4
5:  wfi
    b       5b

lan_frame:
    .byte   2,0,0,0,0,2, 2,0,0,0,0,1, 0x88,0xb5
    .fill   50, 1, 0x5a
.ltorg
