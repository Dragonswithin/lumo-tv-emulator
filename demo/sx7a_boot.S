/* SPDX-License-Identifier: GPL-2.0-or-later
 * Second stage of the Lumo TV Emulator boot check. Loaded by
 * sx7a_loader.S from the synthetic card into the first DRAM bank.
 *
 * CPU 0 starts the controller, waits for both media cores
 * (sx7a_boot_media.S), draws the first page with the 2D engine and the GPU
 * and sets up the amplifier and the light sensor. Then it serves remote
 * keys, volume and the HDMI inputs, one step per frame. The other CPUs report
 * and park. CPU 0 polls for its interrupts after WFI. Only
 * sx7a_boot_events.S takes them through a vector table.
 *
 * Reports go to low RAM from RESULTS on, where tests/boot_check.py reads
 * them. sim/demo.py sets the options: DEMO_MIXER adds the HDMI checks,
 * DEMO_USB_READ a read from a USB drive, and DEMO_ETHERNET runs only the
 * network adapter test.
 */
.syntax unified
.arm
.cpu cortex-a9
.text

.equ BOOT,      DEMO_ADDRESS
.equ RESULTS,   0x00010000
/* Shared reports through byte 159 cover startup, capture and light. */
.equ TIMING_REPORT, 160                  /* 17 bytes */
.equ STATUS_REPORT, TIMING_REPORT + 20  /* 14 bytes */
.equ AMP_REPORT,    STATUS_REPORT + 16  /* trim, shutdown, mute, master */
.equ CONVERTER_PCM, AMP_REPORT + 4      /* HDMI 5 diagnostic, display CPU reads word 200 */
.equ FINE_REPORT,   CONVERTER_PCM + 4   /* ignored write, then reset */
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
.equ OSD_SHOW,  0xf9541800
.equ MIX_IRQ,   116
.equ MIX_LINE,  (1 << (MIX_IRQ - 96))
.equ I2C1,      0xf502d080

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
#include "sx7a_boot_tsp.S"
#include "sx7a_boot_events.S"

/* A local branch with an explicit return address keeps the ROM free
 * of ARM call relocations, even with an assembler that emits veneers. */
.macro wait_frame
    adr     lr, 9f
    b       frame_irq
9:
.endm

.macro send frame
    ldr     r6, =BOOT + (\frame - boot)
    ldr     r5, =(\frame\()_end - \frame)
    adr     r12, 8f
    b       converter_write
8:
.endm

.macro reply length, offset
    mov     r5, #\length
    ldr     r6, =RESULTS + \offset
    adr     r12, 8f
    b       converter_read
8:
.endm

/* Write the subaddress, then issue a repeated START on the same port. */
.macro register_read wire, reg, offset, size=1
    mov     r1, #\wire
    strb    r1, [r9, #4]
    mov     r1, #\reg
    strb    r1, [r9, #8]
    mov     r5, #\size
    ldr     r6, =RESULTS + \offset
    mov     r7, #0x13
    adr     r12, 8f
    b       issue
8:
.endm

.macro write_ready
    mov     r5, #0
    mov     r7, #3
    adr     r12, 8f
    b       issue
8:
.endm

.macro amp_write reg, value
    mov     r1, #0x36
    strb    r1, [r9, #4]
    mov     r1, #\reg
    strb    r1, [r9, #8]
    mov     r1, #\value
    strb    r1, [r9, #8]
    write_ready
.endm

boot:
    /* Mask exception entry. WFI still wakes for an IRQ asserted by
     * the CPU interface. Acknowledge it here without a vector table. */
    cpsid   if
#ifdef DEMO_ETHERNET
    /* Standalone ARM test. The normal demo never enables the MAC. */
#include "sx7a_boot_ethernet.S"
#endif
#ifdef DEMO_MIXER
    event_clear
#endif
    /* Each secondary independently identifies itself and parks. */
    ldr     r0, =0xf502415c
    set 0, (BOOT + (secondary - boot))
    ldr     r0, =RESULTS
    set 0, 1

#ifdef DEMO_MIXER
    lock_check
    event_first
    ldr     r0, =RESULTS
#endif

    /* Read both 488 EHCI controllers from the guest at power-on. Keep
     * CAPLENGTH and PORTSC1 in the synthetic report before any hotplug. */
    ldr     r1, =0xf502f000
    ldr     r2, [r1, #0x100]
    str     r2, [r0, #208]
    ldr     r2, [r1, #0x184]
    str     r2, [r0, #212]
    ldr     r1, =0xfb008000
    ldr     r2, [r1, #0x100]
    str     r2, [r0, #216]
    ldr     r2, [r1, #0x184]
    str     r2, [r0, #220]
#ifdef DEMO_USB_READ
    b       usb_test
usb_done:
#endif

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
#ifdef DEMO_MIXER
    /* The display core waits in RAM with no peripheral interrupts
     * enabled. Publish work after several device polls, with no IRQ. */
1:  ldr     r1, [r0, #0x24c]
    cmp     r1, #1
    bne     1b
    ldr     r1, =0xf5027004
    ldr     r2, [r1]
    ldr     r3, =600000              /* 3 ms at 5 ns per tick */
1:  ldr     r4, [r1]
    sub     r4, r2, r4
    cmp     r4, r3
    blo     1b
    set     0x248, 0x5241
    dsb     sy
#endif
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
#ifdef DEMO_MIXER
    /* A peripheral mask is distinct from an interrupt distributor
     * mask. Stop the 10 ms timer while pending, then expose IRQ 57
     * at CPU 0. Keep its report separate from the mixer results. */
    ldr     r0, =GIC_DIST
    mov     r1, #1
    strb    r1, [r0, #0x839]
    mov     r1, #0x40
    strb    r1, [r0, #0x439]
    set 0x104, (1 << 25)
    ldr     r0, =0xf5027000
    set 0x1c, 2
    set 0x0c, 2000000
    set 0x14, 3
1:  ldr     r2, [r0, #0x18]
    tst     r2, #2
    beq     1b
    set 0x14, 0
    ldr     r3, =0x10140
    str     r2, [r3]
    ldr     r4, =GIC_CPU
    ldr     r2, [r4, #0x18]     /* highest pending ID while masked */
    str     r2, [r3, #4]
    set 0x1c, 0
    dsb sy
    ldr     r2, [r4, #0x0c]     /* CPU acknowledgment after unmask */
    str     r2, [r3, #8]
    set 0x18, 2
    cmp     r2, #57
    streq   r2, [r4, #0x10]     /* EOI */
    dsb sy
    ldr     r2, [r0, #0x18]
    str     r2, [r3, #12]
    ldr     r2, [r4, #0x18]
    str     r2, [r3, #16]
    /* Bracket a high-half counter read with two whole reads. */
    ldr     r2, [r0, #4]
    str     r2, [r3, #20]
    ldrh    r2, [r0, #6]
    str     r2, [r3, #24]
    ldr     r2, [r0, #4]
    str     r2, [r3, #28]
    ldr     r0, =GIC_DIST
    set 0x184, (1 << 25)
    transport_packet
#endif
    ldr     r0, =MIX_CTRL
    set 0, 0xc00
    /* Show plane 1 before the small startup surface is latched. */
    ldr     r0, =STARTUP
    set 0x40, 4
    ldr     r0, =OSD_SHOW
    set 0, (1 << 25)
    page STARTUP, SMALL, 0x03c006a0, 0x021c0336, 0x00780078, 0x01e0010e

    /* Probe the optional sensor once. A NACK skips the rest of the
     * sequence. Its absence cannot stall video or IR processing. */
    ldr     r9, =I2C1
    ldr     r10, =BOOT + (jsa_settings - boot)
    mov     r11, #1
init_light:
    mov     r1, #0x88
    strb    r1, [r9, #4]
    strb    r11, [r9, #8]
    ldrb    r1, [r10], #1
    strb    r1, [r9, #8]
    write_ready
    cmp     r0, #0
    beq     input_ready
    add     r11, r11, #1
    cmp     r11, #6
    blo     init_light
    ldr     r0, =RESULTS
    mov     r1, #1
    str     r1, [r0, #148]
input_ready:
    /* Run oscillator trim once before taking the amplifier out of
     * shutdown. Poll the completion bit for a bounded number of frames. */
    amp_write 0x1b, 0
    mov     r11, #4
trim_poll:
    register_read 0x36, 0x1b, AMP_REPORT
    ldr     r0, =RESULTS
    ldrb    r1, [r0, #AMP_REPORT]
    tst     r1, #0x40
    bne     trim_done
    subs    r11, r11, #1
    bne     trim_poll
    b       amp_ready
trim_done:
    /* Exercise the fine-gain enable bit in shutdown. A disabled write
     * must leave +0.25 dB intact. Restore unity before enabling outputs. */
    amp_write 0x0a, 0x82
    amp_write 0x0a, 0x01
    register_read 0x36, 0x0a, FINE_REPORT
    amp_write 0x0a, 0x80
    register_read 0x36, 0x0a, (FINE_REPORT+1)
amp_ready:
    ldr     r0, =RESULTS
    mov     r1, #0xff
    strb    r1, [r0, #(AMP_REPORT+2)]   /* Force an initial control write. */
    /* A discrete HDMI button selects a socket while the diamond is
     * visible. Only clear the video cover after a fresh capture. */
    mov     r10, #0
    mov     r11, #0
startup_loop:
    wait_frame
    /* C52 mailbox 8..9 carries the requested gates and inverted
     * master level. Compare against actual I²C readback, so adjacent
     * presses can accumulate while the bus serves another device. */
    ldr     r0, =RESULTS
    ldrb    r1, [r0, #AMP_REPORT]
    tst     r1, #0x40
    beq     sample_light
    ldr     r2, =MCU
    ldrb    r3, [r2, #0x38]
    ldrb    r4, [r2, #0x39]
    orr     r2, r3, r4, lsl #8
    ldrh    r1, [r0, #(AMP_REPORT+2)]
    cmp     r1, r2
    beq     sample_light
    mov     r1, #0x36
    strb    r1, [r9, #4]
    mov     r1, #5
    strb    r1, [r9, #8]
    mov     r1, #0
    strb    r1, [r9, #8]         /* exit shutdown */
    strb    r3, [r9, #8]         /* soft mute */
    strb    r4, [r9, #8]         /* master */
    write_ready
    register_read 0x36, 5, (AMP_REPORT+1), 3
sample_light:
    ldr     r0, =RESULTS
    ldr     r1, [r0, #148]
    cmp     r1, #0
    beq     input_key
    ldr     r1, [r0, #32]
    ldr     r2, [r0, #152]
    sub     r2, r1, r2
    cmp     r2, #15
    blo     input_key
    str     r1, [r0, #152]
    /* Read high first so a slider change cannot tear the pair. */
    register_read 0x88, 7, 157
    cmp     r0, #0
    beq     input_key
    register_read 0x88, 6, 156
input_key:
    ldr     r0, =MCU
    ldrb    r1, [r0, #0x33]
    sub     r1, r1, #0x81
    cmp     r1, #4
    bhi     check_ok
    ldr     r0, =BOOT + (channels - boot)
    ldrb    r1, [r0, r1]
    cmp     r1, r10
    beq     check_lock
    mov     r10, r1
    mov     r11, #0
    ldr     r0, =RESULTS
    cmp     r10, #0x84
    beq     converter_input
    str     r11, [r0, #CONVERTER_PCM]  /* main receiver supplies the AV format */
    strb    r10, [r0, #76]
    send    main_video
check_lock:
    cmp     r10, #0x84
    beq     converter_poll
    ldr     r0, =RESULTS
    /* Read the ready channel and its capture generation together. A
     * relock on the same channel needs a fresh reveal even if the ARM
     * did not see the display processor clear the ready byte. */
    ldr     r2, [r0, #76]
    ubfx    r1, r2, #8, #8
    cmp     r1, r10
    movne   r11, #0
    bne     check_ok
    ubfx    r2, r2, #8, #16
    cmp     r11, r2
    beq     check_ok
    mov     r11, r2
    send    reveal
    b       check_ok

    /* HDMI 5 terminates here, outside the four-channel receiver.
     * Program its own EDID, then periodically request both timing
     * and status. Each reply includes a four-byte frame header. */
converter_input:
    mov     r1, #0x400           /* external channel, silent until a status read */
    str     r1, [r0, #CONVERTER_PCM]
    strb    r11, [r0, #76]       /* release the main receiver selection */
    send    converter_video
    send    converter_sink
    send    converter_on
    send    reveal
converter_poll:
    subs    r11, r11, #1
    bgt     check_ok
    send    converter_timing
    reply   17, TIMING_REPORT
    send    converter_status
    reply   14, STATUS_REPORT
    /* The converter gives only whole kHz. Use 16-bit test samples
     * for any of the three generator rates. An absent source, a
     * failed transfer or an unknown reply must stop the old loop. */
    cmp     r0, #0
    ldr     r0, =RESULTS
    mov     r2, #0x400
    beq     converter_publish
    ldr     r1, [r0, #STATUS_REPORT]
    ldr     r3, =0x000a07fe
    cmp     r1, r3
    bne     converter_publish
    ldrh    r1, [r0, #(STATUS_REPORT+4)]
    movw    r3, #0x0101
    cmp     r1, r3
    bne     converter_publish
    ldrb    r1, [r0, #(STATUS_REPORT+6)]
    cmp     r1, #32
    orreq   r2, r2, #5
    cmp     r1, #44
    orreq   r2, r2, #9
    cmp     r1, #48
    orreq   r2, r2, #13
converter_publish:
    str     r2, [r0, #CONVERTER_PCM]
    mov     r11, #8
check_ok:
    /* The C52 sets mailbox byte 1 only after decoding an OK frame. */
    ldr     r0, =MCU
    ldrb    r1, [r0, #0x31]
    cmp     r1, #0x49
#ifdef DEMO_MIXER
    bne     overlay_keys
    b       restore_logo
direct_test:
#else
    bne     startup_loop
#endif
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
#ifdef DEMO_MIXER
    /* Keep IRQ 116 masked across five more mixer boundaries. Clear the
     * source flags each time but leave the first GIC edge pending. */
    ldr     r0, =MIX_CTRL
    mov     r2, #5
2:  set     0, 0xc0c00
    set     0, 0xc00
3:  ldr     r1, [r0, #0x14]
    tst     r1, #0xc
    beq     3b
    subs    r2, r2, #1
    bne     2b
#endif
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

    /* Wait for Input from the C52's ADC ladder or IR decoder. */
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
    ldr     r0, =OSD_SHOW
    set 0, 0
    ldr     r0, =STARTUP
    set 0x40, 0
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

/* Master 2, addresses 0x1b (amp), 0x36 (converter) and 0x44 (light).
 * Sleep on the mixer between FIFO
 * operations. r7 holds a local phase in its high nibble and the
 * controller's command bits in its low nibble. */
converter_read:
    mov     r1, #0x6c
    strb    r1, [r9, #4]
    mov     r1, #0
    strb    r1, [r9, #8]         /* select reply subaddress */
    mov     r7, #0x13
    b       issue
repeated_start:
    ldrb    r1, [r9, #4]
    orr     r1, r1, #1
    strb    r1, [r9, #4]
    strb    r5, [r9, #44]
    mov     r7, #0x23
    b       issue
read_fifo:
    ldrb    r1, [r9, #8]
    strb    r1, [r6], #1
    subs    r5, r5, #1
    bne     read_fifo
    b       stop
converter_write:
    mov     r1, #0x6c
    strb    r1, [r9, #4]
    mov     r7, #3               /* enable + START */
fifo:
    mov     r0, #32
1:  ldrb    r1, [r6], #1
    strb    r1, [r9, #8]
    subs    r5, r5, #1
    beq     issue
    subs    r0, r0, #1
    bne     1b
issue:
    and     r1, r7, #15
    strb    r1, [r9]
    mov     r8, #4
transfer:
    wait_frame
    ldrb    r1, [r9, #12]
    tst     r1, #7
    bne     completed
    subs    r8, r8, #1
    bne     transfer
failed:
    ldrb    r2, [r9, #4]
    mov     r1, #0
    strb    r1, [r9]             /* reset the port and record the failure */
    ldr     r0, =RESULTS
    bic     r2, r2, #1
    cmp     r2, #0x36
    strbeq  r1, [r0, #AMP_REPORT]   /* amplifier absent, leave video running */
    beq     no_reply
    cmp     r2, #0x88
    streq   r1, [r0, #148]       /* sensor absent, stop polling */
    movne   r1, #1
    strne   r1, [r0, #144]
no_reply:
    mov     r0, #0
    bx      r12
completed:
    strb    r1, [r9, #12]
    tst     r1, #4
    bne     failed
    cmp     r7, #5
    moveq   r0, #1
    bxeq    r12
    cmp     r7, #0x13
    beq     repeated_start
    cmp     r7, #0x23
    beq     read_fifo
    cmp     r5, #0
    movne   r7, #9               /* NEXT */
    bne     fifo
stop:
    mov     r7, #5               /* STOP commits the message */
    b       issue

jsa_settings:
    .byte 0x42,0x00,0x0a,0xf0,0xff
channels:
    .byte 0x82,0x80,0x81,0x83,0x84  /* main channels, then external input */
/* Command subaddress, FE, sequence, opcode, length, parameters, sum. */
main_video:
    .byte 2,0xfe,1,14,5,6,0, 5,0,0,0,0, 31
main_video_end:
reveal:
    .byte 2,0xfe,2,2,4,5,0, 0,0,0,0, 13
reveal_end:
converter_video:
    .byte 2,0xfe,5,14,5,6,0, 6,0,0,0,0, 36
converter_video_end:
converter_on:
    .byte 2,0xfe,4,29,5,1,0, 39
converter_on_end:
converter_timing:
    .byte 2,0xfe,6,6,5,2,0, 0, 19
converter_timing_end:
converter_status:
    .byte 2,0xfe,7,18,5,1,0, 31
converter_status_end:

.balign 16
secondary:
    mrc     p15, 0, r1, c0, c0, 5
    and     r1, r1, #3
    mov     r2, #1
    ldr     r0, =RESULTS
    str     r2, [r0, r1, lsl #2]
#ifdef DEMO_MIXER
    event_peer
#endif
finished:
    dsb sy
1:  wfi
    b       1b
.ltorg

#ifdef DEMO_MIXER
event_vectors

/* Only the synthetic HDMI check uses these commands. A visible black
 * surface, a cleared surface and an explicitly hidden black surface
 * must give distinct observations without changing the latched address. */
.equ TEST_OVERLAY, 0x2a000000
overlay_keys:
    ldr     r1, [r0, #0x34]     /* complete four-byte IR frame at C52 */
    ldr     r2, =RESULTS
    ldr     r3, [r2, #240]
    cmp     r1, r3
    beq     startup_loop
    str     r1, [r2, #240]
    cmp     r10, #0x84
    bne     raster_keys
    ldr     r0, =OSD
    ldr     r3, [r0, #0x20]
    ldr     r2, =0xb04ffb04     /* Menu */
    cmp     r1, r2
    beq     show_overlay
    cmp     r3, #0
    beq     startup_loop
    ldr     r2, =0xb649fb04     /* Exit */
    cmp     r1, r2
    beq     hide_overlay
    ldr     r2, =0xe41bfb04     /* Info */
    cmp     r1, r2
    bne     startup_loop
    ldr     r0, =GE
    paint   0, 0, 1920, 1080, 0
    b       startup_loop

show_overlay:
    cmp     r3, #0
    bne     paint_overlay
    ldr     r0, =OSD_SHOW
    set     0, 0
    ldr     r0, =STARTUP
    set     0x40, 0
    ldr     r0, =GE
    set     0x68, (PAGE1 >> 4)
    set     0x6c, 1920
    paint   0, 0, 1920, 1080, 0
    page    OSD, PAGE1, 0x07800000, 0x04380000, 0x01e001e0, 0x07800438
    set     0x40, 4
    page    STARTUP, TEST_OVERLAY, 0x07800100, 0x0438000c, 0x01e001e0, 0x07800438
paint_overlay:
    ldr     r0, =GE
    set     0x68, (TEST_OVERLAY >> 4)
    paint   0, 0, 1920, 1080, 0xff000000
    ldr     r0, =STARTUP
    set     0x40, 4
    ldr     r0, =OSD_SHOW
    set     0, (6 << 24)
    b       startup_loop

hide_overlay:
    ldr     r0, =OSD_SHOW
    set     0, (4 << 24)
    ldr     r0, =STARTUP
    set     0x40, 0
    b       startup_loop

/* On the main inputs Info gives the menu block a raster of its own, 1126
 * lines of 2200 pixels at 148.5 MHz, and Exit takes it away again. Its clock
 * bits share a byte with those of the panel. Both ways the two mixer sources
 * keep their single interrupt, and frame_irq clears whatever is pending. */
.equ MENU_CLOCK, 0xf500e892
raster_keys:
    ldr     r0, =OSD_SHOW
    ldr     r3, [r0]
    ldr     r2, =0xe41bfb04     /* Info */
    cmp     r1, r2
    beq     menu_raster
    ldr     r2, =0xb649fb04     /* Exit */
    cmp     r1, r2
    biceq   r3, r3, #0xc00000
    streq   r3, [r0]
    b       startup_loop
menu_raster:
    ldr     r2, =MENU_CLOCK
    ldrb    r1, [r2]
    orr     r1, r1, #6
    strb    r1, [r2]
    set     0x74, 1125          /* last line */
    set     0x78, 2199          /* last pixel */
    orr     r3, r3, #0xc00000
    str     r3, [r0]
    b       startup_loop

restore_logo:
    ldr     r0, =OSD
    ldr     r1, [r0, #0x20]
    cmp     r1, #0
    beq     direct_test
    set     0x20, 0
    set     0x40, 0
    page    STARTUP, SMALL, 0x03c006a0, 0x021c0336, 0x00780078, 0x01e0010e
    set     0x40, 4
    ldr     r0, =OSD_SHOW
    set     0, (1 << 25)
    b       direct_test
.ltorg
#endif

/* 8052 instructions. Channel 2 reads 1023 at rest, 250 for Input and
 * zero for Power. The high byte contains the reading shifted right by 2. */
.macro sample_key
    .byte 0x75,0xf1,0x0b       /* MOV ADC,#11 */
    .byte 0x75,0xf1,0x0a       /* MOV ADC,#10 */
    .byte 0xe5,0xb1            /* MOV A,ADC_HI */
.endm

.macro jump52 target
    .byte 0x02, (\target-controller) >> 8, (\target-controller) & 255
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
#ifdef DEMO_MIXER
    /* Timer 1 overflows first, with its interrupt masked. Timer 0
     * must wake the idle C52 and vector before the next instruction. */
    jump52 idle_test
    .space 8
    .byte 0xc2,0x8c            /* 000b Timer 0 vector, CLR TR0 */
    .byte 0xc2,0x8e            /* CLR TR1 */
    .byte 0x75,0x20,0x55       /* Handler reached */
    .byte 0x32                 /* RETI */
idle_test:
    .byte 0x75,0x20,0x00       /* Clear handler marker */
    .byte 0x75,0x89,0x11       /* Two 16-bit timers */
    .byte 0x75,0x8c,0x00,0x75,0x8a,0x00  /* Timer 0 from 0 */
    .byte 0x75,0x8d,0xff,0x75,0x8b,0x00  /* Timer 1 from 0xff00 */
    .byte 0x75,0xa8,0x82       /* EA and ET0 only */
    .byte 0x75,0x88,0x50       /* TR0 and TR1 */
    .byte 0x43,0x87,0x01       /* ORL PCON,#IDL */
    .byte 0xe5,0x20            /* First resumed instruction reads the marker */
    .byte 0x90,0xf8,0x0a,0xf0  /* Report marker and pending TF1 */
    .byte 0xa3,0xe5,0x88,0xf0
    /* Both low bytes wrapped on the wake edge. One entry cycle
     * precedes CLR TR0 and one more cycle precedes CLR TR1. */
    .byte 0xa3,0xe5,0x8a,0xf0  /* TL0 */
    .byte 0xa3,0xe5,0x8b,0xf0  /* TL1 */
    .byte 0x75,0xa8,0,0x75,0x88,0
#endif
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
    .byte 0x90,0xf8,0x01,0xe4,0xf0   /* Clear OK, Input and HDMI on wake */
    .byte 0xa3,0xf0,0xa3,0xf0
    .byte 0x90,0xf8,0x08,0xf0  /* Unmuted, attenuation 0x30 */
    .byte 0xa3,0x74,0x30,0xf0
    .byte 0x90,0xf8,0x00       /* MOV DPTR,#0xf800 */
    .byte 0x74,0x52,0xf0       /* MOV A,#'R' / MOVX @DPTR,A */
    .byte 0x75,0x89,0x01       /* MOV TMOD,#1 */
    .byte 0x7a,0xff,0x7b,0     /* R2 = last ladder sample, R3 = divider */
    sample_key
    .byte 0xfd,0x7c,0          /* R5 = current power contact, R4 = stage */
ir_wait:
    .byte 0x30,0xb2,0x05       /* JNB P3.2,leader */
    .byte 0xdb, (ir_wait - . - 1) & 0xff
    jump52 rear_keys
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
    .byte 0xe5,0x32,0x65,0x33  /* MOV A,cmd / XRL A,inverse */
    .byte 0xb4,0xff
    .byte (ir_wait - . - 1) & 0xff
    /* Power works in every stage. Only Power can wake this program. */
    .byte 0xe5,0x32,0xb4,0x08,3
    jump52 power_toggle
    .byte 0x30,0xb7, (ir_again - . - 1) & 0xff
    .byte 0xb4,0x44,3
    jump52 ir_ok
    .byte 0xb4,0x2f,3
    jump52 input_press
    .byte 0xec,0x70, (ir_again - . - 1) & 0xff
    .byte 0xe5,0x32
ir_selection:
    /* Only commands 81..85 can change the input selection. */
    .byte 0xc3,0x94,0x81       /* CLR C / SUBB A,#0x81 */
    .byte 0x24,0xfb,0x40       /* ADD A,#-5 / JC ir_audio */
    .byte (ir_audio - . - 1) & 0xff
    .byte 0xe5,0x32,0x90,0xf8,0x03,0xf0
ir_again:
    jump52 ir_wait
rear_keys:
    /* Compare channel 2 against the previous contact. A held Power
     * button must be released before it can toggle the supply again. */
    sample_key
    .byte 0x6d,0x60, (rear_volume - . - 1) & 0xff
    .byte 0x6d,0xfd             /* XRL A,R5 / MOV R5,A */
    .byte 0x70,3               /* JNZ check_input */
    jump52 power_toggle
    .byte 0x30,0xb7, (ir_again - . - 1) & 0xff
    .byte 0xb4,0x3e, (rear_volume - . - 1) & 0xff
    jump52 input_press
rear_volume:
    .byte 0x30,0xb7, (ir_again - . - 1) & 0xff
    .byte 0xec,0x70, (ir_again - . - 1) & 0xff
    /* Sample SAR channel 3 once per 256 idle polls. Only a new
     * contact changes the level. Keep timing the IR frame in full. */
    .byte 0x75,0xf1,10,0x75,0xf1,11
    .byte 0xe5,0xb1,0x6a       /* MOV A,ADC_HI / XRL A,R2 */
    .byte 0x60, (ir_again - . - 1) & 0xff
    .byte 0x6a,0xfa            /* XRL A,R2 / MOV R2,A */
    .byte 0x90,0xf8,0x08
    .byte 0xb4,87,0x04         /* 350 >> 2 */
    .byte 0x74,2,0x80, (ir_volume - . - 1) & 0xff
    .byte 0xb4,152, (ir_again - . - 1) & 0xff  /* 610 >> 2 */
    .byte 0x74,3,0x80, (ir_volume - . - 1) & 0xff
ir_audio:
    .byte 0x90,0xf8,0x08       /* DPTR = mute mask */
    .byte 0xe5,0x32,0xb4,0x09, (ir_volume - . - 1) & 0xff
    .byte 0xe0,0x64,0x03       /* MOVX A,@DPTR / XRL A,#3 */
    .byte 0x80, (ir_level - . - 1) & 0xff
ir_volume:
    .byte 0xa3,0xb4,0x02, (ir_down - . - 1) & 0xff
    .byte 0xe0,0xb4,0xff,4     /* One step up from master mute */
    .byte 0x74,0xce,0x80, (ir_level - . - 1) & 0xff
    .byte 0xc3,0x94,0x02       /* Subtract 2 with saturation */
    .byte 0x50, (ir_level - . - 1) & 0xff
    .byte 0xe4
    .byte 0x80, (ir_level - . - 1) & 0xff
ir_down:
    .byte 0xb4,0x03, (ir_again - . - 1) & 0xff
    .byte 0xe0,0xb4,0xcd,0     /* CJNE sets carry below 0xcd */
    .byte 0x50,4               /* Skip reserved 0xcf..0xfe */
    .byte 0x24,2,0x80, (ir_level - . - 1) & 0xff
    .byte 0x74,0xff
ir_level:
    .byte 0xf0                 /* Publish the new byte */
ir_return:
    jump52 ir_wait
ir_ok:
    .byte 0xec,0x70, (ir_return - . - 1) & 0xff
    .byte 0x0c,0x90,0xf8,0x01   /* Advance to stage 1 and signal OK */
    .byte 0x74,0x49,0xf0
    .byte 0x80, (ir_return - . - 1) & 0xff
input_press:
    .byte 0xec,0xb4,1, (ir_return - . - 1) & 0xff
    .byte 0x0c,0x90,0xf8,0x02   /* Advance to stage 2 and signal Input */
    .byte 0x74,0x4b,0xf0
    .byte 0x80, (ir_return - . - 1) & 0xff
power_toggle:
    .if ir_return - ir_again > 128
    .error "C52 return branch out of range"
    .endif
    .byte 0x20,0xb7,3          /* JB P3.7,power_off */
    jump52 controller
    .byte 0xc2,0xb7            /* CLR P3.7 (standby) */
    jump52 ir_wait
#include "../hardware/lumo-demo-sink.h"
converter_sink:
    .byte 2,0xfe,3,20,5,5,1, 0,1,0,0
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
    .byte 35                   /* Each EDID block sums to zero */
converter_sink_end:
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
#ifdef DEMO_USB_READ
#include "sx7a_boot_usb.S"
#endif
