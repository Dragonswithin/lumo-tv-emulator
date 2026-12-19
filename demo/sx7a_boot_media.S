/* SPDX-License-Identifier: GPL-2.0-or-later
 * Independent MIPS display and AV tests. Each reports its startup
 * through shared low RAM. No device firmware is used.
 */
.set noreorder
.set mips32r2
.text
    lui     $8, 0xa001             /* uncached address of RAM at 0x10000 */
#ifdef DISPLAY
    /* Read a receiver register window in byte order. Reading the full
     * packet matters even if the test only checks a few of its fields. */
.macro sample reg, offset, size
    addiu   $12, $18, \reg
    addiu   $13, $8, \offset
    addiu   $14, $12, \size
1:  lbu     $15, 0($12)
    addiu   $12, $12, 1
    sb      $15, 0($13)
    bne     $12, $14, 1b
    addiu   $13, $13, 1
.endm

    /* General exception vector in this program, in the cached alias
     * of the display CPU entry page. Keep Cause.IV clear. */
    lui     $9, 0x8bc0
    mtc0    $9, $15, 1
    mtc0    $zero, $13
    ehb
    lui     $16, 0xb9a0            /* panel registers */
    lui     $17, 0xb9e8            /* interrupt controller */
    lui     $18, 0xb9c0            /* HDMI receiver */
    lui     $19, 0xb990            /* input capture */
    addiu   $9, $zero, 2
    sb      $9, 0x376($18)         /* HDMI 1 at startup */
    ori     $9, $zero, 0x8300
    sw      $9, 0xfc8($19)
    addiu   $9, $zero, 1
    sw      $9, 0x8c($17)          /* external input 35, priority 1 */
    sw      $9, 0x84($17)          /* external input 33, same priority */
    addiu   $9, $zero, -11
    sw      $9, 0x100($17)         /* unmask inputs 33 and 35 */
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
    lw      $27, 0x120($17)
    andi    $10, $27, 8
    beqz    $10, capture
    nop
    lw      $10, 0x358($16)
    andi    $10, $10, 0x100
    beqz    $10, capture
    nop
    sw      $26, 72($8)
    lw      $11, 0x864($16)
    sw      $11, 68($8)            /* 100 MHz panel timestamp */
    lui     $12, 0x0100
    ori     $12, $12, 1
    sw      $12, 0x134($16)        /* clear the sampled flag, preserve enable */
    lw      $13, 64($8)
    addiu   $13, $13, 1
    sw      $13, 64($8)

    /* The main CPU forwards discrete HDMI keys. Stay on that socket
     * even when it is unplugged. Otherwise keep a powered input or
     * pick the first powered socket in physical order 1,2,3,4. */
    lbu     $14, 76($8)
    lbu     $12, 0x376($18)
    beqz    $14, check_power
    andi    $13, $14, 7
    beq     $13, $12, check_power
    nop
    sb      $zero, 77($8)
    sb      $zero, 84($8)
    sb      $13, 0x376($18)
    b       done
    nop
check_power:
    lbu     $10, 1($18)
    andi    $10, $10, 0x60
    bnez    $10, capture
    nop
    sb      $zero, 84($8)         /* discard the old packet flags */
    sb      $zero, 77($8)
    bnez    $14, capture
    nop
    lbu     $11, 0x360($18)
    srlv    $13, $11, $12
    andi    $13, $13, 1
    bnez    $13, capture
    nop
    andi    $10, $11, 8
    addiu   $13, $zero, 3
    movn    $12, $13, $10
    andi    $10, $11, 2
    addiu   $13, $zero, 1
    movn    $12, $13, $10
    andi    $10, $11, 1
    movn    $12, $zero, $10
    andi    $10, $11, 4
    addiu   $13, $zero, 2
    movn    $12, $13, $10
    sb      $12, 0x376($18)

capture:
    andi    $10, $27, 2
    beqz    $10, done
    nop
    lw      $10, 0xfe0($19)
    srl     $10, $10, 24
    andi    $10, $10, 0x83
    beqz    $10, done
    sll     $10, $10, 16
    sw      $10, 0xfcc($19)       /* clear only the flags observed */
    lbu     $10, 0x0f($18)
    andi    $10, $10, 10
    andi    $11, $10, 2
    beqz    $11, done
    nop
    sb      $10, 0x0f($18)        /* acknowledge packet arrivals */
    sb      $zero, 84($8)
    lbu     $11, 0x376($18)
    sb      $11, 85($8)
    sample  0xca, 88, 4           /* reciprocal clock, little endian */
    sample  0xe0, 92, 8           /* totals and active size, MSB first */
    ori     $11, $zero, 0x82
    sb      $11, 0x112($18)
    sample  0x113, 100, 17        /* AVI InfoFrame */
    andi    $11, $10, 8
    beqz    $11, publish
    nop
    ori     $11, $zero, 0x84
    sb      $11, 0x112($18)
    sample  0x113, 120, 14        /* audio InfoFrame */
    sample  0x45, 134, 6          /* 20-bit N and CTS */
    lbu     $11, 0x56($18)
    sb      $11, 140($8)
    lbu     $11, 0x15f($18)
    sb      $11, 141($8)
publish:
    lw      $11, 80($8)
    addiu   $11, $11, 1
    sw      $11, 80($8)
    sync
    sb      $10, 84($8)
    lbu     $11, 85($8)
    ori     $11, $11, 0x80
    sb      $11, 77($8)
done:
    sync
    eret
#endif
