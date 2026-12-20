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
    lui     $20, 0xb948            /* display timer */
    addiu   $9, $zero, 2
    sb      $9, 0x376($18)         /* HDMI 1 at startup */
    ori     $9, $zero, 0x8300
    sw      $9, 0xfc8($19)
    addiu   $9, $zero, 1
    sw      $9, 0x8c($17)          /* external input 35, priority 1 */
    sw      $9, 0x84($17)          /* external input 33, same priority */
    sw      $9, 0x48($17)          /* timer input 18 */
    addiu   $9, $zero, -11
    sw      $9, 0x100($17)         /* unmask inputs 33 and 35 */
    lui     $9, 0xfffb
    ori     $9, $9, 0xffff
    sw      $9, 0x104($17)

    lui     $9, 0x0780
    ori     $9, $9, 1080
    sw      $9, 0x808($16)
    lui     $9, 1
    sw      $9, 0x130($16)         /* enable panel boundary flag 0 */
    addiu   $9, $zero, 1
    sw      $9, 0x134($16)
    lui     $10, 0x000f
    ori     $10, $10, 0x4240
    sw      $10, 0($20)            /* 1,000,000 ticks at 10 ns per tick */
    sw      $9, 8($20)
    sync
    mtc0    $9, $12                /* exit reset, use EBase and enable interrupts */
    ehb
    addiu   $9, $zero, 0x44
    sw      $9, 16($8)
#else
    /* Three test registers in the shared indirect bank. Request each
     * through a different port and check the ready bits around reads. */
    lui     $16, 0xb100
    ori     $16, $16, 0x4000
    lui     $10, 0x6000
    lui     $11, 0x6001
    lui     $12, 0x6002
    ori     $13, $10, 0x55aa
    ori     $14, $11, 0xaa55
    ori     $15, $12, 0x0f0f
    sw      $13, 4($16)
    sw      $14, 12($16)
    sw      $15, 20($16)
    sw      $11, 8($16)
    sw      $12, 16($16)
    sw      $10, 24($16)
    lw      $9, 0($16)
    lw      $13, 8($16)
    lw      $14, 16($16)
    lw      $15, 24($16)
    lw      $10, 0($16)
    sw      $9, 0x218($8)
    sw      $13, 0x21c($8)
    sw      $14, 0x220($8)
    sw      $15, 0x224($8)
    sw      $10, 0x228($8)

    lui     $9, 0x8cc0
    mtc0    $9, $15, 1
    mtc0    $zero, $13
    ehb
    lui     $16, 0xb502            /* AV mailbox 0 at +0x4038 */
    lui     $17, 0xb001            /* AV interrupt controller */
    addiu   $9, $zero, -1
    sw      $9, 0x100($17)
    addiu   $9, $zero, -19
    sw      $9, 0x104($17)         /* unmask timer 1 and mailbox 4 */
    addiu   $9, $zero, 1
    sw      $9, 4($17)
    sw      $9, 0x10($17)
    lui     $10, 0x001e
    ori     $10, $10, 0x8480
    sw      $10, 0x100c($17)       /* 2,000,000 ticks at 5 ns per tick */
    sync
    mtc0    $9, $12
    ehb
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
    lw      $10, 0x18($20)
    andi    $10, $10, 1
    beqz    $10, panel
    nop
    sw      $10, 0x18($20)
    lw      $11, 0x22c($8)
    addiu   $11, $11, 1
    sw      $11, 0x22c($8)
panel:
    lw      $27, 0x120($17)
    andi    $10, $27, 10
    beqz    $10, finish            /* timer alone never sends a new packet */
    nop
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
    /* Count the first complete packet after a loss or channel change.
     * The ARM can be busy on I²C for the whole loss interval. Publish
     * the generation before the ready byte, even on a same-mode relock. */
    lbu     $11, 77($8)
    bnez    $11, captured
    nop
    lbu     $11, 78($8)
    addiu   $11, $11, 1
    sb      $11, 78($8)
captured:
    lw      $11, 80($8)
    addiu   $11, $11, 1
    sw      $11, 80($8)
    sync
    sb      $10, 84($8)
    lbu     $11, 85($8)
    ori     $11, $11, 0x80
    sb      $11, 77($8)
done:
    /* Notify the AV core of the selected receiver channel and audio
     * InfoFrame byte 2. Zero means no PCM. Never change a pending
     * request. A later panel boundary retries the current format. */
    lui     $12, 0xb502
    lw      $11, 0x4038($12)
    bltz    $11, finish
    lw      $10, 200($8)          /* ARM publishes HDMI 5 as channel 4 */
    beqz    $10, receiver_pcm
    andi    $11, $10, 0xff
    bnez    $11, notify_av
    nop
    b       no_pcm                /* selected, but no recognized rate */
    move    $10, $zero
receiver_pcm:
    lbu     $10, 84($8)
    andi    $10, $10, 8
    beqz    $10, no_pcm
    nop
    lbu     $10, 85($8)
    lbu     $11, 125($8)
    sll     $10, $10, 8
    or      $10, $10, $11
    b       notify_av
    nop
no_pcm:
    lw      $11, 0x200($8)
    beqz    $11, finish
    nop
notify_av:
    lui     $11, 0x8000
    or      $10, $10, $11
    sw      $10, 0x4038($12)
finish:
    sync
    eret
#else
    .org 0x180
    /* The AV core synthesizes a diagnostic, not the silent HDMI input.
     * Keep a 10 ms loop in shared RAM until the format changes. */
    mfc0    $26, $13
    lw      $11, 0x1018($17)
    andi    $11, $11, 2
    beqz    $11, mailbox
    nop
    sw      $11, 0x1018($17)       /* acknowledge an elapsed 10 ms block */
    lw      $12, 0x208($8)
    lw      $13, 0x214($8)
    addu    $13, $13, $12
    sw      $13, 0x214($8)
    lw      $13, 0x210($8)
    addiu   $13, $13, 1
    sw      $13, 0x210($8)
mailbox:
    lw      $10, 0x4038($16)
    bgez    $10, finish
    andi    $10, $10, 0xffff
    lw      $11, 0x200($8)
    beq     $10, $11, acknowledge
    nop
    sw      $zero, 0x200($8)       /* invalidate before changing samples */
    sync
    sw      $zero, 0x1014($17)     /* stop the timer when PCM stops */
    addiu   $11, $zero, 2
    sw      $11, 0x1018($17)       /* drain an edge that raced the stop */
    sw      $zero, 0x210($8)
    sw      $zero, 0x214($8)
    sw      $zero, 0x208($8)
    andi    $11, $10, 0xff
    andi    $12, $11, 3            /* 1..3 = 16, 20, 24 bits */
    beqz    $12, acknowledge
    srl     $11, $11, 2            /* 1..3 = 32, 44.1, 48 kHz */
    addiu   $11, $11, -1
    sltiu   $13, $11, 3
    beqz    $13, acknowledge
    sll     $12, $12, 2
    addiu   $13, $zero, 20
    subu    $13, $13, $12
    addiu   $12, $zero, -1
    sllv    $12, $12, $13          /* quantize left-aligned samples */
    lui     $14, 0xacc0
    addiu   $14, $14, 0x400        /* one sine cycle per sample rate */
    beqz    $11, synth
    addiu   $15, $zero, 320
    addiu   $14, $14, 320*4
    addiu   $11, $11, -1
    beqz    $11, synth
    addiu   $15, $zero, 441
    addiu   $14, $14, 441*4
    addiu   $15, $zero, 480
synth:
    move    $18, $14
    move    $19, $14
    addiu   $20, $8, 0x2000
    move    $21, $15
    sll     $22, $15, 2
    addu    $23, $14, $22
.macro sample_channel ptr, stride, offset
    lw      $24, 0(\ptr)
    addiu   \ptr, \ptr, \stride*4
    and     $24, $24, $12
    sw      $24, \offset($20)
    sltu    $24, \ptr, $23
    subu    $25, \ptr, $22
    movz    \ptr, $25, $24
.endm
next:
    sample_channel $18, 4, 0      /* left, 400 Hz */
    sample_channel $19, 6, 4      /* right, 600 Hz */
    addiu   $21, $21, -1
    bnez    $21, next
    addiu   $20, $20, 8
    sw      $15, 0x208($8)
    addiu   $11, $zero, 1
    sw      $11, 0x1014($17)       /* pace the diagnostic at the new rate */
acknowledge:
    sw      $26, 0x20c($8)
    lw      $11, 0x204($8)
    addiu   $11, $11, 1
    sw      $11, 0x204($8)
    lw      $12, 0x208($8)
    movz    $10, $zero, $12       /* no loop for an unrecognized format */
    sync
    sw      $10, 0x200($8)        /* publish after samples, Cause and count */
    sync
    sw      $zero, 0x4038($16)
finish:
    sync
    eret
    .org 0x400
    .incbin "pcm.table"
#endif
