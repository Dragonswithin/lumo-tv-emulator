/* SPDX-License-Identifier: GPL-2.0-or-later
 * First twelve sectors of the synthetic card. Use the 488 SDHCI port
 * for everything else. No host loader, external kernel or TV code.
 */
.syntax unified
.arm
.cpu cortex-a9
.text

.equ SDHCI,    0xfb00a000
.equ REPORT,   0x00010100
.equ BUFFER,   0x00011000
.equ SECTORS,  DEMO_BYTES / 512

/* r8 = SDHCI base, r9 = boot report. Pass the command number, its
 * response and data flags, argument and optional transfer mode.
 * Use a local branch to keep the reset image free of relocations. */
.macro request cmd, flags, arg=0, mode=0
    ldr     r0, =((\cmd << 24) | (\flags << 16) | \mode)
    ldr     r1, =\arg
    adr     lr, 9f
    b       command
9:
.endm

.macro one_block
    ldr     r0, =BUFFER
    str     r0, [r8]
    ldr     r0, =0x10200        /* one 512-byte sector */
    str     r0, [r8, #4]
.endm

    cpsid   if
    ldr     r8, =SDHCI
    ldr     r9, =REPORT
    mov     r0, #1
    str     r0, [r9]
    mov     r0, #15             /* 3.3 V, power on */
    strb    r0, [r8, #0x29]
    mov     r0, #5              /* internal and card clocks */
    strh    r0, [r8, #0x2c]
    mvn     r0, #0
    str     r0, [r8, #0x34]     /* capture status, poll without IRQs */
    request 0, 0
    mov     r4, #65536
power_up:
    request 1, 2, 0x40ff8000
    str     r0, [r9, #4]
    tst     r0, #0x80000000
    bne     ready
    subs    r4, r4, #1
    bne     power_up
    b       failed
ready:
    tst     r0, #0x40000000     /* sector addressing required */
    beq     failed
    request 2, 9                /* identify and assign address 1 */
    request 3, 0x1a, 0x10000
    request 9, 9, 0x10000
    request 7, 0x1b, 0x10000

    mov     r0, #2
    str     r0, [r9]
    request 6, 0x1b, 0x03b30900 /* EXT_CSD[179] = 9, access boot0 */
    ldr     r0, =DEMO_ADDRESS
    str     r0, [r8]
    ldr     r0, =((SECTORS << 16) | 512)
    str     r0, [r8, #4]
    request 18, 0x3a, 12, 0x37  /* multi-block SDMA read, auto CMD12 */

    /* Check all the loaded words, including the tail past the last
     * SDMA boundary, before executing code or touching the user area. */
    mov     r0, #3
    str     r0, [r9]
    ldr     r1, =DEMO_ADDRESS
    ldr     r2, =(DEMO_ADDRESS + DEMO_BYTES)
    mov     r3, #0
1:  ldr     r4, [r1], #4
    add     r3, r3, r4
    cmp     r1, r2
    blo     1b
    ldr     r4, =DEMO_SUM
    cmp     r3, r4
    bne     failed

    /* Only the original demo owns this record. Require both labels
     * and a matching count/complement before updating its single block. */
    mov     r0, #4
    str     r0, [r9]
    request 6, 0x1b, 0x03b30800 /* restore user access */
    one_block
    request 17, 0x3a, DEMO_COUNTER, 0x13
    ldr     r4, =BUFFER
    ldm     r4, {r0-r3}
    ldr     r5, =0x4f4d554c     /* LUMO */
    cmp     r0, r5
    ldreq   r5, =0x544f4f42     /* BOOT */
    cmpeq   r1, r5
    mvneq   r5, r3
    cmpeq   r2, r5
    bne     failed
    add     r6, r2, #1
    mvn     r3, r6
    str     r6, [r4, #8]
    str     r3, [r4, #12]
    mov     r0, #5
    str     r0, [r9]
    dsb     sy
    one_block
    request 24, 0x3a, DEMO_COUNTER, 3
    /* Clear the DMA destination, then verify the new count on the card. */
    mov     r0, #0
    str     r0, [r4, #8]
    str     r0, [r4, #12]
    dsb     sy
    one_block
    request 17, 0x3a, DEMO_COUNTER, 0x13
    ldr     r0, [r4, #8]
    ldr     r1, [r4, #12]
    cmp     r0, r6
    mvneq   r1, r1
    cmpeq   r1, r6
    bne     failed
#if DEMO_STORAGE
    /* The storage test owns three scratch ranges on its generated card.
     * Copy 17 sectors across two SDMA boundaries, then make the same
     * transfer in half-sector FIFO chunks. Keep all three RAM copies. */
.macro transfer ram, size, cmd, sector, mode
    ldr     r0, =\ram
    str     r0, [r8]
    ldr     r0, =(((17 * 512 / \size) << 16) | \size)
    str     r0, [r8, #4]
    request \cmd, 0x3a, \sector, \mode
.endm
    transfer 0x40000, 512, 18, 32, 0x37
    transfer 0x40000, 512, 25, 64, 0x27
    transfer 0x50000, 256, 18, 64, 0x37
    transfer 0x50000, 256, 25, 96, 0x27
    transfer 0x60000, 512, 18, 96, 0x37
#endif
    str     r6, [r9, #12]
    mov     r0, #6
    str     r0, [r9]
    dsb     sy
    isb
    ldr     pc, =DEMO_ADDRESS

command:
    str     r0, [r9, #20]
    mvn     r2, #0
    str     r2, [r8, #0x30]     /* clear preceding status */
    str     r1, [r8, #8]
    str     r0, [r8, #12]
    mov     r3, #65536
poll:
    ldr     r2, [r8, #0x30]
    tst     r2, #0x8000
    bne     failed
    tst     r2, #1              /* command complete */
    beq     retry
    tst     r0, #(1 << 21)      /* data present */
    beq     done
    tst     r2, #2              /* transfer complete beats final DMA IRQ */
    bne     done
    tst     r2, #8
    beq     retry
    mov     r1, #8
    str     r1, [r8, #0x30]
    ldr     r1, [r8]            /* SDMA paused at a 4 KiB boundary */
    str     r1, [r8]
    ldr     r1, [r9, #8]
    add     r1, r1, #1
    str     r1, [r9, #8]
retry:
    subs    r3, r3, #1
    bne     poll
failed:
    ldr     r0, [r8, #0x30]
    str     r0, [r9, #16]
    ldr     r0, [r9]
    orr     r0, r0, #0x80000000
    str     r0, [r9]
    dsb     sy
1:  wfi
    b       1b
done:
    dsb     sy
    ldr     r0, [r8, #0x10]
    bx      lr
.ltorg
