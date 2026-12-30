/* SPDX-License-Identifier: GPL-2.0-or-later
 * Only compiled for USB and HCI tests. Read the synthetic FAT32 test
 * sticks through EHCI0 and xHCI. Read the internal radio descriptors
 * and seven HCI replies through EHCI1. The HCI test stays on EHCI1
 * with a command, event and ACL queue instead of reading the sticks.
 */
.equ USB_QH,   0x30000
.equ USB_QTD,  USB_QH + 0x40
.equ USB_CMD,  USB_QH + 0x100
.equ USB_CSW,  USB_QH + 0x140
.equ USB_DATA, 0x31000
.equ X_REPORT, 0x11000
.equ RADIO,    0x12000

.macro usb_packet endpoint, token, address
    ldr     r0, =\endpoint
    ldr     r1, =\token
    ldr     r2, =\address
    adr     lr, 9f
    b       usb_transfer
9:
.endm

.macro usb_read count
    mov     r6, #\count
    adr     r12, 9f
    b       usb_command
9:
.endm

usb_test:
    ldr     r10, =USB_QH
    ldr     r8, =0xfb008140
    ldr     r9, =RADIO
    b       usb_ehci
usb_external:
    ldr     r7, =USB_DATA
    ldr     r8, =0xf502f140
    ldr     r9, =RESULTS + 224
    ldr     r2, [r9, #-12]       /* EHCI0 port status saved at RESULTS + 212 */
    tst     r2, #1
    beq     usb_xtest
usb_ehci:
    mov     r0, #0
    str     r0, [r10, #0x104]     /* no data for SET_ADDRESS or SET_CONFIGURATION */
    mov     r0, #1
    str     r0, [r8]              /* run */
    str     r0, [r8, #0x40]       /* own the root port */
    mov     r0, #0x1100
    str     r0, [r8, #0x44]
    mov     r0, #0x1000
    str     r0, [r8, #0x44]       /* QEMU resets on the falling edge */
    ldr     r0, [r8, #0x44]
    tst     r0, #4
    beq     usb_stop
    ldr     r0, =0x00010500       /* SET_ADDRESS 1 */
    str     r0, [r10, #0x100]
    usb_packet 0x0040e000, 0x00080e80, USB_CMD
    usb_packet 0x0040e000, 0x80000d80, USB_CMD
    ldr     r0, =0x00010900       /* SET_CONFIGURATION 1 */
    str     r0, [r10, #0x100]
    usb_packet 0x0040e001, 0x00080e80, USB_CMD
    usb_packet 0x0040e001, 0x80000d80, USB_CMD
    cmp     r9, #RADIO
    beq     usb_radio

usb_reads:
    mov     r5, #0
    usb_read 0                    /* TEST UNIT READY drains unit attention */
    usb_read 1                    /* MBR */
    add     r1, r7, #256
    ldrh    r0, [r1, #254]
    str     r0, [r9, #4]
    ldrh    r5, [r1, #198]        /* first partition LBA, halfword aligned */
    ldrh    r0, [r1, #200]
    orr     r5, r5, r0, lsl #16
    usb_read 1
    ldrh    r1, [r7, #14]         /* reserved sectors */
    ldr     r2, [r7, #36]         /* sectors per FAT */
    add     r11, r5, r1
    add     r11, r11, r2, lsl #1  /* two FATs, root at cluster 2 */
    mov     r5, r11
    usb_read 8
    ldr     r0, [r7]
    str     r0, [r9, #8]
    add     r5, r11, #8
    usb_read 1
    ldr     r0, [r7]
    str     r0, [r9, #12]
    add     r5, r11, #16
    usb_read 1
    ldr     r0, [r7]
    str     r0, [r9, #16]
    /* Repeat the first sector, then fill the seven-sector gap. For the
     * chart these join two disjoint reads. For the tiny update these
     * seven sectors are padding and must not inflate either file count. */
    add     r5, r11, #8
    usb_read 1
    add     r5, r11, #9
    usb_read 7
usb_pass:
    movw    r0, #0x600d
    str     r0, [r9]
usb_stop:
#ifdef DEMO_HCI
    /* Enumeration failed before the HCI loop. Keep the transfer number
     * in RADIO and publish the failure instead of starting the demo. */
    ldr     r0, [r9]
    ldr     r9, =0x13000
    b       hci_failed
#else
    mov     r0, #0
    str     r0, [r8]
    cmp     r9, #RADIO
    beq     usb_external
    cmp     r9, #X_REPORT
    beq     usb_done
    b       usb_xtest
#endif

/* Read the configuration header before the whole tree. */
usb_radio:
    ldr     r0, =0x01000680       /* GET_DESCRIPTOR, device */
    str     r0, [r10, #0x100]
    mov     r0, #(18 << 16)
    str     r0, [r10, #0x104]
    usb_packet 0x0040e001, 0x00080e80, USB_CMD
    usb_packet 0x0040e001, 0x80120d80, (RADIO + 64)
    usb_packet 0x0040e001, 0x80000c80, USB_CMD
    ldr     r0, =0x02000680       /* GET_DESCRIPTOR, configuration */
    str     r0, [r10, #0x100]
    mov     r0, #(9 << 16)
    str     r0, [r10, #0x104]
    usb_packet 0x0040e001, 0x00080e80, USB_CMD
    usb_packet 0x0040e001, 0x80090d80, (RADIO + 96)
    usb_packet 0x0040e001, 0x80000c80, USB_CMD
    ldrh    r5, [r9, #98]
    cmp     r5, #9
    blo     usb_stop
    cmp     r5, #512
    bhi     usb_stop
    lsl     r5, r5, #16
    str     r5, [r10, #0x104]
    usb_packet 0x0040e001, 0x00080e80, USB_CMD
    ldr     r0, =0x0040e001
    ldr     r1, =0x80000d80
    orr     r1, r1, r5
    add     r2, r9, #128
    adr     lr, 1f
    b       usb_transfer
1:  usb_packet 0x0040e001, 0x80000c80, USB_CMD

    /* Read-only HCI commands on endpoint zero. USB provides the type,
     * so the entire body is the opcode and a zero parameter length.
     * Store each Command Complete in its own 80-byte slot beyond the
     * descriptor tree. No address read, scan, link or HCI reset. */
    adr     r11, radio_reads
    mov     r12, #0               /* next interrupt data toggle */
    add     r5, r9, #640
radio_next:
    ldr     r0, [r11], #4
    cmp     r0, #0
#ifdef DEMO_HCI
    beq     hci_start
#else
    beq     usb_pass
#endif
    lsr     r6, r0, #16           /* expected event size */
    uxth    r0, r0
    str     r0, [r10, #0x108]
    mov     r0, #0x20             /* device-directed class request */
    str     r0, [r10, #0x100]
    mov     r0, #(3 << 16)
    str     r0, [r10, #0x104]
    usb_packet 0x0040e001, 0x00080e80, USB_CMD
    usb_packet 0x0040e001, 0x80030c80, (USB_CMD + 8)
    usb_packet 0x0040e001, 0x80000d80, USB_CMD
    mov     r7, r5
radio_event:
    ldr     r0, =0x0010e101       /* high-speed endpoint 1, 16 bytes */
    cmp     r6, #16
    movhi   r1, #16
    movls   r1, r6
    sub     r6, r6, r1
    mov     r2, r7
    add     r7, r7, r1
    orr     r1, r12, r1, lsl #16
    orr     r1, r1, #0xd80
    eor     r12, r12, #0x80000000
    adr     lr, 1f
    b       usb_transfer
1:  cmp     r6, #0
    bne     radio_event
    add     r5, r5, #80
    b       radio_next
radio_reads:
    .word   0x000e1001, 0x00461002, 0x000e1003, 0x000d1005
    .word   0x00092002, 0x000e2003, 0x000e201c, 0

/* Bulk-only transport. Endpoint 2 out, endpoint 1 in. A zero sector
 * count selects TEST UNIT READY, otherwise issue a READ(10). */
usb_command:
    ldr     r0, =0x43425355
    str     r0, [r10, #0x100]
    ldr     r0, [r9]
    str     r0, [r10, #0x104]
    mov     r0, r6, lsl #9
    str     r0, [r10, #0x108]
    cmp     r6, #0
    moveq   r0, #0x60000
    ldrne   r0, =0x280a0080
    str     r0, [r10, #0x10c]
    rev     r0, r5                /* big-endian LBA at CBW byte 17 */
    lsl     r0, r0, #8
    str     r0, [r10, #0x110]
    strb    r5, [r10, #0x114]
    strb    r6, [r10, #0x117]
    ldr     r0, =0x0200e201
    ldr     r1, =0x001f0c80
    ldr     r2, =USB_CMD
    ldr     r3, [r9, #20]
    orr     r1, r1, r3
    eor     r3, r3, #0x80000000
    str     r3, [r9, #20]
    adr     lr, usb_data_stage
    b       usb_transfer
usb_data_stage:
    cmp     r6, #0
    beq     usb_status
    ldr     r0, =0x0200e101
    mov     r1, r6, lsl #25
    orr     r1, r1, #0xd80
    ldr     r2, =USB_DATA
    ldr     r3, [r9, #24]
    orr     r1, r1, r3
    tst     r6, #1
    eorne   r3, r3, #0x80000000
    str     r3, [r9, #24]
    adr     lr, usb_status
    b       usb_transfer
usb_status:
    ldr     r0, =0x0200e101
    ldr     r1, =0x000d0d80
    ldr     r2, =USB_CSW
    ldr     r3, [r9, #24]
    orr     r1, r1, r3
    eor     r3, r3, #0x80000000
    str     r3, [r9, #24]
    adr     lr, usb_verify
    b       usb_transfer
usb_verify:
    ldr     r0, [r10, #0x140]
    ldr     r1, =0x53425355
    cmp     r0, r1
    bne     usb_stop
    ldr     r0, [r10, #0x144]
    ldr     r1, [r10, #0x104]
    cmp     r0, r1
    bne     usb_stop
    cmp     r6, #0
    bxeq    r12
    ldr     r0, [r10, #0x148]
    ldrb    r1, [r10, #0x14c]
    orrs    r0, r0, r1
    bne     usb_stop
    bx      r12

/* Stop the async schedule before reusing the head and its descriptor.
 * A stalled endpoint or timeout leaves the failed stage for the test. */
usb_transfer:
    ldr     r3, [r9]
    add     r3, r3, #1
    str     r3, [r9]
    cmp     r9, #X_REPORT
    beq     usb_xbulk
    str     r0, [r10, #4]
    ldr     r0, =(USB_QH | 2)
    str     r0, [r10]
    mov     r0, #0x40000000
    str     r0, [r10, #8]
    mov     r0, #0
    str     r0, [r10, #12]
    str     r0, [r10, #24]
    ldr     r0, =USB_QTD
    str     r0, [r10, #16]
    mov     r0, #1
    str     r0, [r10, #20]
    str     r0, [r10, #0x40]
    str     r0, [r10, #0x44]
    str     r1, [r10, #0x48]
    str     r2, [r10, #0x4c]
    dsb     sy
    str     r10, [r8, #0x18]
    mov     r0, #0x21
    str     r0, [r8]
    mov     r4, #0x1000000
1:  ldr     r0, [r10, #0x48]
    tst     r0, #0x80
    beq     2f
    subs    r4, r4, #1
    bne     1b
    b       usb_stop
2:  tst     r0, #0x7c
    bne     usb_stop
    ubfx    r1, r0, #16, #15
    cmp     r1, #0
    bne     usb_stop
    mov     r0, #1
    str     r0, [r8]
    mov     r4, #0x1000000
3:  ldr     r0, [r8, #4]
    tst     r0, #0x8000
    bxeq    lr
    subs    r4, r4, #1
    bne     3b
    b       usb_stop
.ltorg

#ifdef DEMO_HCI
/* The in-memory test host owns one outgoing HCI transfer at a time.
 * 0x13000 holds (H4 type << 16 | byte count), then the lengths of the
 * two incoming fragments and a nonzero error word on failure. Commands,
 * events, ACL IN and ACL OUT use separate buffers without H4 prefixes.
 * All fit in one 4 KiB page, including a 1021-byte classic ACL payload.
 * Each producer publishes length last. Each consumer clears it last.
 *
 * EHCI follows three independent queue heads on the async schedule.
 * An empty IN endpoint stays armed through any number of NAKs while
 * the other queues continue. Each qTD lives beside its queue head and
 * only the ARM re-arms it, after the previous transfer was retired.
 * Nothing else in the demo runs after this point. */
.equ HCI_QH, 0x34000
.equ HCI_RAM, 0x13000
.equ HCI_SETUP, HCI_RAM + 0x40
.equ HCI_CMD, 0x100
.equ HCI_EVENT, 0x300
.equ HCI_ACL_IN, 0x400
.equ HCI_ACL_OUT, 0x800

.macro hci_head offset, next, endpoint
    ldr     r0, =(HCI_QH + \next + 2)
    str     r0, [r10, #\offset]
    ldr     r0, =\endpoint
    str     r0, [r10, #(\offset + 4)]
    mov     r0, #0x40000000
    str     r0, [r10, #(\offset + 8)]
    mov     r0, #1
    str     r0, [r10, #(\offset + 16)]
    str     r0, [r10, #(\offset + 20)]
    str     r0, [r10, #(\offset + 0x40)]
    str     r0, [r10, #(\offset + 0x44)]
.endm

/* Toggle the next qTD explicitly. The preceding seven reads leave r12
 * holding EP1's next data toggle. EP2 starts at DATA0 on both pipes. */
.macro hci_in offset, length, buffer, capacity, toggle
    ldr     r0, [r10, #(\offset + 0x48)]
    tst     r0, #0x80
    bne     9f
    tst     r0, #0x7c
    bne     hci_failed
    cmp     r0, #0
    beq     8f
    ubfx    r0, r0, #16, #15
    rsbs    r0, r0, #\capacity
    ble     hci_failed
    mov     r1, #0
    str     r1, [r10, #(\offset + 0x48)]
    dsb     sy
    str     r0, [r9, #\length]
    b       9f
8:  ldr     r0, [r9, #\length]
    cmp     r0, #0
    bne     9f
    /* EHCI writes the advanced buffer pointer back into the qTD. */
    add     r0, r9, #\buffer
    str     r0, [r10, #(\offset + 0x4c)]
    ldr     r0, =((\capacity << 16) | 0xd80)
    orr     r0, r0, \toggle
    eor     \toggle, \toggle, #0x80000000
    str     r0, [r10, #(\offset + 0x48)]
    ldr     r0, =(HCI_QH + \offset + 0x40)
    dsb     sy
    str     r0, [r10, #(\offset + 16)]
9:
.endm

hci_start:
    ldr     r9, =HCI_RAM
    ldr     r10, =HCI_QH
    hci_head 0, 0x100, 0x0040e001
    hci_head 0x100, 0x200, 0x00106101
    hci_head 0x200, 0, 0x02006201
    /* EP0 has two extra descriptors before the status stage.
     * SETUP -> command data -> status. Bulk OUT only uses the last. */
    mov     r0, #0x20
    str     r0, [r9, #0x40]
    ldr     r0, =(HCI_QH + 0x80)
    str     r0, [r10, #0x60]
    ldr     r0, =(HCI_QH + 0x40)
    str     r0, [r10, #0x80]
    mov     r0, #1
    str     r0, [r10, #0x64]
    str     r0, [r10, #0x84]
    mov     r6, #0                /* next ACL IN toggle */
    mov     r7, #0                /* next ACL OUT toggle */
    mov     r5, #0                /* OUT pending */
    dsb     sy
    str     r10, [r8, #0x18]
    mov     r0, #0x21
    str     r0, [r8]
    movw    r0, #0x600d
    ldr     r1, =RADIO
    str     r0, [r1]
hci_poll:
    hci_in 0x100, 4, HCI_EVENT, 16, r12
    hci_in 0x200, 8, HCI_ACL_IN, 512, r6
    cmp     r5, #0
    beq     hci_tx
    ldr     r0, [r10, #24]        /* halted on SETUP, DATA or STATUS? */
    tst     r0, #0x40
    bne     hci_failed
    ldr     r0, [r10, #0x48]
    tst     r0, #0x80
    bne     hci_poll
    ldr     r1, =0x7fff007c
    tst     r0, r1
    bne     hci_failed
    mov     r5, #0
    dsb     sy
    str     r5, [r9]
hci_tx:
    ldr     r0, [r9]
    cmp     r0, #0
    beq     hci_poll
    dsb     sy
    uxth    r1, r0
    cmp     r1, #3
    blo     hci_failed
    lsr     r2, r0, #16
    cmp     r2, #2
    beq     hci_bulk
    cmp     r2, #1
    bne     hci_failed
    movw    r2, #258
    cmp     r1, r2
    bhi     hci_failed
    lsl     r1, r1, #16
    str     r1, [r9, #0x44]
    ldr     r0, =HCI_SETUP
    str     r0, [r10, #0x6c]
    add     r0, r9, #HCI_CMD
    str     r0, [r10, #0x8c]
    ldr     r0, =0x0040e001
    str     r0, [r10, #4]
    ldr     r0, =0x00080e80
    str     r0, [r10, #0x68]
    ldr     r0, =0x80000c80
    orr     r1, r1, r0
    str     r1, [r10, #0x88]
    ldr     r0, =0x80000d80
    ldr     r1, =(HCI_QH + 0x60)
    add     r2, r9, #HCI_CMD
    b       hci_post
hci_bulk:
    cmp     r1, #4
    blo     hci_failed
    movw    r2, #1025             /* 4-byte header and up to 1021 data */
    cmp     r1, r2
    bhi     hci_failed
    ldr     r0, =0x0200e201
    str     r0, [r10, #4]
    orr     r0, r7, r1, lsl #16
    orr     r0, r0, #0xc80
    /* One qTD covers one complete OUT transfer. Change the next data
     * toggle only for an odd number of 512-byte USB packets. */
    sub     r2, r1, #1
    tst     r2, #512
    eoreq   r7, r7, #0x80000000
    ldr     r1, =(HCI_QH + 0x40)
    add     r2, r9, #HCI_ACL_OUT
hci_post:
    str     r2, [r10, #0x4c]
    str     r0, [r10, #0x48]
    mov     r5, #1
    dsb     sy
    str     r1, [r10, #16]
    b       hci_poll
hci_failed:
    orr     r0, r0, #0x80000000
    str     r0, [r9, #12]
1:  wfi
    b       1b
.ltorg
#endif

/* xHCI uses the USB 2 root of the controller for the high-speed test
 * drive. Each ring gets a fresh zeroed page and runs for less than one
 * turn. All commands and transfers use the first interrupter. */
.equ X_DCBAA,  0x32000
.equ X_SLOT,   0x33000
.equ X_INPUT,  0x34000
.equ X_ERST,   0x35000
.equ X_EVENTS, 0x36000
.equ X_COMMAND,0x37000
.equ X_CTRL,   0x38000
.equ X_OUT,    0x39000
.equ X_IN,     0x3a000

.macro xcommand offset, parameter, type
    ldr     r0, =(X_COMMAND + \offset)
    set     0, \parameter
    set     12, \type
    dsb     sy
    ldr     r0, [r9, #44]
    mov     r1, #0
    str     r1, [r0]
    mov     r3, #33
    adr     lr, 9f
    b       usb_xwait
9:
.endm

usb_xtest:
    ldr     r9, =X_REPORT
    ldr     r0, =0xf5200000
    ldr     r1, [r0]
    and     r1, r1, #255
    add     r8, r0, r1            /* operational registers */
    ldr     r1, [r0, #0x18]
    add     r1, r0, r1
    str     r1, [r9, #40]         /* runtime registers */
    ldr     r1, [r0, #0x14]
    add     r1, r0, r1
    str     r1, [r9, #44]         /* doorbell array */
    ldr     r1, [r0, #0x28]       /* first USB 2 protocol port */
    and     r1, r1, #255
    lsl     r11, r1, #16
    add     r0, r8, #0x3f0
    add     r0, r0, r1, lsl #4
    ldr     r2, [r0]
    str     r2, [r9, #32]
    tst     r2, #1
    beq     usb_done
    mov     r2, #0x210
    str     r2, [r0]              /* port power and reset */
    ldr     r2, [r0]
    tst     r2, #2
    beq     usb_stop

    ldr     r0, =X_DCBAA
    set     8, X_SLOT
    ldr     r0, =X_ERST
    set     0, X_EVENTS
    set     8, 64
    ldr     r0, [r9, #40]
    set     0x28, 1
    set     0x30, X_ERST
    set     0x34, 0
    set     0x38, X_EVENTS
    str     r1, [r9, #36]
    set     0x3c, 0
    mov     r0, r8
    set     0x38, 1               /* one device slot */
    set     0x30, X_DCBAA
    set     0x34, 0
    set     0x18, (X_COMMAND | 1)
    set     0x1c, 0
    dsb     sy
    set     0, 1                  /* start, poll completions */
    xcommand 0, 0, 0x2401         /* enable slot */
    ldr     r0, =X_INPUT
    set     4, 3                  /* slot and control endpoint */
    set     32, 0x08300000        /* high speed, one context */
    str     r11, [r0, #36]
    set     68, 0x00400026        /* control, 64 bytes */
    set     72, (X_CTRL | 1)
    set     80, 8
    xcommand 16, X_INPUT, 0x01002c01  /* address device */
    ldr     r0, =X_INPUT
    set     4, 0x19               /* slot, endpoint 1 in, endpoint 2 out */
    set     32, 0x20300000
    set     132, 0x02000036
    set     136, (X_IN | 1)
    set     144, 512
    set     164, 0x02000016
    set     168, (X_OUT | 1)
    set     176, 512
    xcommand 32, X_INPUT, 0x01003001  /* configure endpoints */
    ldr     r0, =X_CTRL
    set     0, 0x00010900         /* SET_CONFIGURATION 1 */
    set     8, 8
    set     12, 0x841             /* immediate setup */
    set     28, 0x11021           /* status in, interrupt on completion */
    dsb     sy
    ldr     r0, [r9, #44]
    set     4, 1
    mov     r3, #32
    adr     lr, 1f
    b       usb_xwait
1:  mov     r0, r9
    set     48, X_OUT
    set     52, X_IN
    b       usb_reads

/* Share the bulk-only command and reply checks with EHCI. Extract the
 * direction and byte count from the caller's transaction token. */
usb_xbulk:
    tst     r1, #0x100
    moveq   r4, #48
    movne   r4, #52
    ldr     r0, [r9, r4]
    str     r2, [r0]
    ubfx    r1, r1, #16, #15
    str     r1, [r0, #8]
    ldr     r1, =0x421            /* normal TRB, interrupt on completion */
    str     r1, [r0, #12]
    add     r0, r0, #16
    str     r0, [r9, r4]
    dsb     sy
    cmp     r4, #48
    moveq   r1, #4
    movne   r1, #3
    ldr     r0, [r9, #44]
    str     r1, [r0, #4]
    mov     r3, #32

usb_xwait:
    ldr     r0, [r9, #36]
    mov     r4, #0x1000000
1:  ldr     r1, [r0, #12]
    tst     r1, #1
    bne     2f
    subs    r4, r4, #1
    bne     1b
    b       usb_stop
2:  dsb     sy
    ubfx    r1, r1, #10, #6
    ldr     r2, [r0, #8]
    add     r0, r0, #16
    str     r0, [r9, #36]
    ldr     r4, [r9, #40]
    str     r0, [r4, #0x38]
    cmp     r1, #34               /* port status change */
    beq     usb_xwait
    cmp     r1, r3
    bne     usb_stop
    cmp     r2, #0x01000000       /* success with no bytes left */
    bne     usb_stop
    bx      lr
.ltorg
