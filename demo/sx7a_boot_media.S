/* SPDX-License-Identifier: GPL-2.0-or-later
 * Independent MIPS display and AV tests. Each reports its startup
 * through shared low RAM. No device firmware is used.
 *
 * The host can stop either core between any two instructions. The timer
 * tests therefore check that a new Compare value still lies ahead and that
 * two clocks were read at the same moment, and repeat the step if not.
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

    /* Set Compare 0x30000 counts ahead, from Count in $10. A value that
     * Count has already passed would match only after a full wrap, about
     * 15 seconds later. Uses $11 and $12. */
.macro arm_compare
9:  mfc0    $10, $9
    lui     $11, 3
    addu    $11, $10, $11
    mtc0    $11, $11
    ehb
    mfc0    $12, $9
    subu    $12, $12, $11
    bgez    $12, 9b
    nop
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
#ifdef DEMO_MIXER
    addiu   $9, $zero, -1
    sw      $9, 0x100($17)
    sw      $9, 0x104($17)
    bal     compare_test
    nop
    addiu   $9, $zero, 1
    mtc0    $9, $12
    ehb
    lui     $25, 0x8bc0
    ori     $25, $25, 0x500        /* cached alias of wait_ready */
    jalr    $25
    sw      $9, 0x24c($8)          /* request work from ARM */
    sw      $23, 0x250($8)
#endif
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
#ifdef DEMO_MIXER
    addiu   $9, $zero, 1
    sw      $9, 0x6c($17)          /* processor A input 27 */
    lui     $9, 0xf7fb
#else
    lui     $9, 0xfffb
#endif
    ori     $9, $9, 0xffff
    sw      $9, 0x104($17)

    /* Even with a shared 60 Hz clock, the converter needs a valid
     * main link. Start at 1080p60 with the 148.5 MHz panel PLL. */
    lui     $12, 0xb500
    ori     $12, $12, 0xe800
    addiu   $9, $zero, 98
    sb      $9, 0x7b($12)
    addiu   $9, $zero, 16
    sb      $9, 0x92($12)
#ifdef DEMO_MIXER
    /* The capture handler uses the AVI code or measured PC totals. */
    lui     $12, 0xb930
    sw      $zero, 4($12)
    addiu   $9, $zero, 0x900
    sw      $9, 0x7f8($12)
    move    $24, $zero             /* last programmed timing */
#endif
    lui     $9, 1120               /* 1121 lines, 2208 pixels, minus one */
    ori     $9, $9, 2207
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
#ifdef DEMO_MIXER
    jalr    $25                    /* timer interrupts while waiting */
    nop
    sw      $23, 0x254($8)
    mtc0    $9, $12
    ehb
#endif
    addiu   $9, $zero, 0x44
    sw      $9, 16($8)
#else
    /* Read Count and the free-running timer at one moment. Two reads of
     * Count around the timer must be less than 47 us apart. Uses $13. */
.macro read_clocks count, timer
8:  mfc0    \count, $9
    lw      \timer, 0x1004($17)
    mfc0    $13, $9
    subu    $13, $13, \count
    srl     $13, $13, 14
    bnez    $13, 8b
    nop
.endm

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

    bal     clock_test
    nop

    /* Leave a word in RAM above 1 GiB and in the second bank, through the
     * two fixed windows, and read both back. */
    lui     $10, 0x3000            /* bus 0x70000000, RAM at 1 GiB */
    lui     $11, 0x4000            /* bus 0x80000000 */
    ori     $12, $zero, 0x5231
    ori     $13, $zero, 0x5232
    sw      $12, 0x3c0($10)
    sw      $13, 0x3c0($11)
    sync
    lw      $12, 0x3c0($10)
    lw      $13, 0x3c0($11)
    sw      $12, 0x2ac($8)
    sw      $13, 0x2b0($8)

    lui     $9, 0xefff
    ori     $9, $9, 0xffef
    sw      $9, 0x104($17)         /* unmask timer 28 and mailbox 4 */
    addiu   $9, $zero, 1
    sw      $9, 0x70($17)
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
#ifdef DEMO_MIXER
    /* Input 18 is bit 2 in byte 2. Verify a narrow acknowledgment
     * against the full pending word before falling back to status. */
    lbu     $11, 0x126($17)
    andi    $11, $11, 4
    sb      $11, 0x126($17)
    lw      $12, 0x124($17)
    srl     $12, $12, 16
    andi    $12, $12, 4
    bnez    $12, 1f
    nop
    sw      $11, 0x244($8)
    b       2f
    nop
1:
#endif
    sw      $10, 0x18($20)
2:
    lw      $11, 0x22c($8)
    addiu   $11, $11, 1
    sw      $11, 0x22c($8)
#ifdef DEMO_MIXER
    addiu   $12, $zero, 3
    bne     $11, $12, panel
    addiu   $12, $zero, 0x4952
    sw      $12, 0x248($8)         /* third interrupt publishes work */
#endif
panel:
#ifdef DEMO_MIXER
    lw      $10, 0x124($17)
    srl     $10, $10, 27
    andi    $10, $10, 1
    beqz    $10, 1f
    lui     $12, 0xb930
    lw      $11, 0x68($12)        /* processor A output, panel input */
    sw      $11, 0x234($8)
    lw      $11, 0x864($16)
    sw      $11, 0x238($8)
    lw      $11, 0x70($12)
    sw      $11, 0x23c($8)
    lw      $11, 0x870($16)
    sw      $11, 0x240($8)
    addiu   $11, $zero, 9
    sw      $11, 0x7f4($12)
1:
#endif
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
    lw      $11, 0x868($16)
    sw      $11, 68($8)            /* 400 MHz panel timestamp */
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
    lui     $11, 0xb930
    lw      $11, 0x64($11)
    sw      $11, 0x230($8)        /* PROC A capture timestamp */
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
#ifdef DEMO_MIXER
    lbu     $11, 107($8)           /* VIC */
    lw      $12, 92($8)            /* no VIC on DMT, use both totals */
    movz    $11, $12, $11
    bne     $11, $24, raster
    move    $24, $11
raster_done:
#endif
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
#ifdef DEMO_MIXER
    .org 0x500
wait_ready:
    mfc0    $22, $12
    addiu   $22, $22, -1           /* current Status with IE clear */
    lui     $21, 0x8001
    addiu   $21, $21, 0x248
1:  lw      $23, 0($21)
    nop
    beqz    $23, 1b
    nop
    mtc0    $22, $12
    ehb
    sw      $zero, 0($21)
    sync
    jr      $31
    nop

compare_test:
    /* Hold timer 18 pending at priority 2. Keep CPU interrupts off so
     * we can inspect the external controller directly in Cause.RIPL. */
    addiu   $9, $zero, 2
    sw      $9, 0x48($17)
    addiu   $9, $zero, 7
    sw      $9, 0($17)             /* CP0 Compare on input 0 */
    lui     $9, 0xfffb
    ori     $9, $9, 0xfffe
    sw      $9, 0x104($17)
    addiu   $9, $zero, 10000
    sw      $9, 0($20)
    addiu   $9, $zero, 1
    sw      $9, 8($20)
1:  lw      $10, 0x18($20)
    andi    $10, $10, 1
    beqz    $10, 1b
    nop
    sw      $zero, 8($20)
    mfc0    $11, $13
    sw      $11, 0x270($8)

    /* Check the next Compare expiry, then rearm it well in the
     * future. No device read or polling delay between writing Compare
     * and checking that RIPL immediately returned to priority 2. */
    arm_compare
2:  mfc0    $10, $9
    mfc0    $11, $13
    ext     $12, $11, 10, 6
    xori    $12, $12, 7
    bnez    $12, 2b
    nop
    sw      $11, 0x274($8)
    lui     $12, 0x4000
    addu    $10, $10, $12
    mtc0    $10, $11
    ehb
    mfc0    $11, $13
    sw      $11, 0x278($8)

    /* A priority change affects the outstanding request as well. */
    addiu   $10, $zero, 5
    sw      $10, 0x48($17)
    mfc0    $11, $13
    sw      $11, 0x27c($8)
    sw      $9, 0x18($20)
    mfc0    $11, $13
    sw      $11, 0x280($8)

    /* Poll Cause without a Count read so the timer fires asynchronously.
     * Sample the first nonzero priority. Both software interrupts must
     * stay pending while RIPL changes between zero and all six bits. */
    addiu   $9, $zero, 0x300
    mtc0    $9, $13
    ehb
    addiu   $10, $zero, 63
    sw      $10, 0($17)
    addiu   $14, $zero, 16
    move    $15, $zero
3:  arm_compare
4:  mfc0    $11, $13
    andi    $12, $11, 0xfc00
    beqz    $12, 4b
    nop
    andi    $12, $11, 0xff00
    xori    $12, $12, 0xff00
    lui     $11, 0x4000
    addu    $10, $11, $10
    mtc0    $10, $11
    ehb
    mfc0    $11, $13
    andi    $11, $11, 0xff00
    xori    $11, $11, 0x0300
    or      $12, $12, $11
    sltiu   $12, $12, 1
    addu    $15, $15, $12
    addiu   $14, $14, -1
    bnez    $14, 3b
    nop
    sw      $15, 0x284($8)
    mtc0    $zero, $13
    ehb
    addiu   $9, $zero, -1
    sw      $9, 0x104($17)
    sw      $zero, 0($17)
    sync
    jr      $31
    nop

    /* The processor has 2200 columns at 309 MHz. The panel has 2208 at
     * 148.5 MHz, or at 297 MHz for 1080p120, and 4400 at 594 MHz for
     * 2160p60. The two raster totals use lines minus one. Only film doubles
     * the frame rate. The handler is done with $26 and $27 here. */
raster:
    lui     $12, 0xb930
    sw      $zero, 4($12)
    addiu   $26, $zero, 2207
    addiu   $27, $zero, 16
    addiu   $11, $24, -32
    beqz    $11, film
    move    $15, $zero
    addiu   $11, $24, -63
    beqz    $11, fast
    addiu   $11, $24, -97
    beqz    $11, uhd
    /* The four captured bytes are H then V, high byte first. */
    lui     $11, 0x7402
    ori     $11, $11, 0x2004       /* 1056 x 628 */
    beq     $11, $24, svga
    lui     $11, 0x2603
    ori     $11, $11, 0x4005       /* 1344 x 806 */
    beq     $11, $24, xga
    addiu   $11, $24, -1
    sltiu   $11, $11, 3
    bnez    $11, sd480
    addiu   $11, $24, -17
    sltiu   $11, $11, 2
    /* Restore the startup PLL and totals after film, 120 Hz or UHD.
     * Leave processor A disabled on the shared clock. */
    lui     $14, 1120
    beqz    $11, panel_only
    move    $13, $zero
    lui     $13, 2808              /* 576p50 */
    b       totals
    lui     $14, 1344
svga:
    lui     $13, 2328              /* 800 x 600, DMT 09 */
    b       totals
    lui     $14, 1114
xga:
    lui     $13, 2340              /* 1024 x 768, DMT 10 */
    b       totals
    lui     $14, 1120
sd480:
    lui     $13, 2343              /* 640 or 720 x 480 at 59.94 */
    b       totals
    lui     $14, 1121
fast:
    addiu   $27, $zero, 8
    lui     $13, 1170              /* 1080p120 */
    b       totals
    lui     $14, 1120
uhd:
    move    $27, $zero
    addiu   $26, $zero, 4399
    lui     $13, 2340              /* 2160p60 */
    b       totals
    lui     $14, 2249
film:
    lui     $15, 1
    lui     $13, 5851              /* 1080p24 */
    lui     $14, 1400
totals:
    ori     $13, $13, 2199
    sw      $13, 8($12)
panel_only:
    or      $14, $14, $26
    lui     $11, 0xb500
    ori     $11, $11, 0xe800
    sb      $27, 0x92($11)
    sw      $15, 0x814($16)
    sw      $14, 0x808($16)
    sltu    $11, $zero, $13        /* only a separate processor raster */
    b       raster_done
    sw      $11, 4($12)
#endif
#else
    .org 0x180
    /* The AV core synthesizes a diagnostic. It does not record HDMI.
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

clock_test:
    /* CP0 Compare is input 1. Time one expiry with Count and with the
     * free-running 200 MHz timer, then rearm it. Interrupts are still
     * off, so Cause.RIPL shows the controller's output. */
    addiu   $9, $zero, 6
    sw      $9, 4($17)
    addiu   $9, $zero, -3
    sw      $9, 0x104($17)
7:  read_clocks $10, $14
    lui     $11, 0x30
    addu    $11, $10, $11
    mtc0    $11, $11
    ehb
    mfc0    $12, $9
    subu    $12, $12, $11
    bgez    $12, 7b                /* already passed, as in arm_compare */
    nop
1:  mfc0    $11, $13
    andi    $12, $11, 0xfc00
    beqz    $12, 1b
    nop
    read_clocks $12, $15
    sw      $11, 0x288($8)
    lui     $11, 0x4000
    addu    $11, $12, $11
    mtc0    $11, $11
    ehb
    mfc0    $11, $13
    sw      $11, 0x28c($8)
    subu    $12, $12, $10
    sw      $12, 0x290($8)
    subu    $14, $14, $15          /* this timer counts down */
    sw      $14, 0x294($8)
    jr      $31
    nop
    .org 0x400
    .incbin "pcm.table"
#endif
