/* SPDX-License-Identifier: GPL-2.0-or-later
 * Independent MIPS display and AV tests. Each reports its startup
 * through shared low RAM. No device firmware is used.
 */
.set noreorder
.set mips32r2
.text
    lui     $8, 0xa001             /* uncached address of RAM at 0x10000 */
#ifdef DISPLAY
    /* General exception vector in this program, in the cached alias
     * of the display CPU entry page. Keep Cause.IV clear. */
    lui     $9, 0x8bc0
    mtc0    $9, $15, 1
    mtc0    $zero, $13
    ehb
    lui     $16, 0xb9a0            /* panel registers */
    lui     $17, 0xb9e8            /* interrupt controller */
    addiu   $9, $zero, 1
    sw      $9, 0x8c($17)          /* external input 35, priority 1 */
    addiu   $9, $zero, -9
    sw      $9, 0x100($17)         /* unmask input 35 only */
    addiu   $9, $zero, -1
    sw      $9, 0x104($17)

    lui     $9, 0x0780
    ori     $9, $9, 1080
    sw      $9, 0x808($16)
    lui     $9, 1
    sw      $9, 0x130($16)         /* enable panel boundary flag 0 */
    addiu   $9, $zero, 1
    sw      $9, 0x134($16)
    sync
    mtc0    $9, $12                /* exit reset, use EBase and enable interrupts */
    ehb
    addiu   $9, $zero, 0x44
    sw      $9, 16($8)
#else
    addiu   $9, $zero, 0x41
    sw      $9, 20($8)
#endif
    sync
1:  wait
    b       1b
    nop

#ifdef DISPLAY
    .org 0x180
    /* Only the interrupt handler uses $10 through $15 and $26/$27. */
    mfc0    $26, $13
    sw      $26, 72($8)
    lw      $27, 0x120($17)
    andi    $27, $27, 8
    beqz    $27, done
    nop
    lw      $10, 0x358($16)
    andi    $10, $10, 0x100
    beqz    $10, done
    nop
    lw      $11, 0x864($16)
    sw      $11, 68($8)            /* 100 MHz panel timestamp */
    lui     $12, 0x0100
    ori     $12, $12, 1
    sw      $12, 0x134($16)        /* clear the sampled flag, preserve enable */
    lw      $13, 64($8)
    addiu   $13, $13, 1
    sw      $13, 64($8)
done:
    sync
    eret
#endif
