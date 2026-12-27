/* SPDX-License-Identifier: GPL-2.0-or-later
 * A synthetic Utgard job, submitted by the ARM boot check. Use the
 * one-instruction programs from draw_pass() in sx7a_raster.c. The GP
 * transforms four points and the PP draws the indexed triangles across
 * 64 tiles. The target is a subrectangle in the 480-wide startup plane.
 * The GPU works beside the ARM, which polls each job for its completion.
 */
.equ GPU,        0xf6020000
.equ DIRECTORY,  0x20000
.equ TABLE,      0x21000
.equ COMMANDS,   0x22000
.equ TARGET,     0x4000 + 16 + (72 * 480 + 172) * 4
.equ BLOCKING,   0x00030003

/* Read a raw interrupt word until these bits are set, about a second at
 * most. The last value goes to r1. Changes r3 and r4. */
.macro wait_job reg, bits
    mov     r3, #0x100000
1:  ldr     r1, [r0, #\reg]
    and     r4, r1, #\bits
    cmp     r4, #\bits
    subsne  r3, r3, #1
    bne     1b
.endm

.macro draw_diamond
    copy_program gpu_data, gpu_end, COMMANDS
    /* Map GPU VA 0x3000 to the job page and 0x4000 onwards to the
     * startup image. The page tables live in the first DRAM bank. */
    ldr     r0, =DIRECTORY
    set 0, (TABLE | 1)
    ldr     r0, =TABLE
    set 12, (COMMANDS | 7)
    add     r0, r0, #16
    ldr     r1, =((SMALL & ~4095) | 7)
    mov     r2, #128
1:  str     r1, [r0], #4
    add     r1, r1, #4096
    subs    r2, r2, #1
    bne     1b
    dsb sy

    /* GP and PP0 share the page directory. */
    ldr     r0, =(GPU + 0x3000)
    set 0, DIRECTORY
    set 8, 0
    ldr     r0, =(GPU + 0x4000)
    set 0, DIRECTORY
    set 8, 0

    /* Submit VS and polygon-list jobs. Record both completion bits. */
    ldr     r0, =GPU
    set 0x28, 0xffffffff
    set 0x00, 0x3000
    set 0x04, (0x3000 + (vs_end - gpu_data))
    set 0x08, 0x3080
    set 0x0c, (0x3000 + (plbu_end - gpu_data))
    set 0x10, 0x3800
    set 0x14, 0x3a00
    set 0x20, 3
    ldr     r2, =RESULTS
    wait_job 0x24, 3
    str     r1, [r2, #24]
    str     r1, [r0, #0x28]

    /* PP0 renders a 128 x 128 viewport with linear 480-pixel stride.
     * Keep the clear color different from both the triangle and GE2D. */
    ldr     r0, =(GPU + 0x8000)
    set 0, 0x32a0
    set 0x18, 0xff2e2010        /* PP red first for the #10202e background */
    str     r1, [r0, #0x1c]
    str     r1, [r0, #0x20]
    str     r1, [r0, #0x24]
    set 0x28, 127
    set 0x2c, 127
    set 0x50, BLOCKING
    set 0x100, 2
    set 0x104, TARGET
    set 0x108, 3
    set 0x114, 240
    ldr     r0, =(GPU + 0x9000)
    set 0x24, 0xffffffff
    set 0x0c, 64
    wait_job 0x20, 1
    str     r1, [r2, #28]
    str     r1, [r0, #0x24]
    dsb sy
.endm

/* Data offsets are relative to the single job page at GPU VA 0x3000. */
.macro diamond_commands
    /* VS uniforms, instructions, attributes, varying destination, four vertices. */
    .word 0x3280, 0x30010000, 0x31e0, 0x40010000, 0, 0x10000040, 0, 0x10000042
    .word 3, 0x10000041, 0x3110, 0x20020000, 0x3120, 0x20020008, 0x04000001, 0
    .word 0, 0x60000000, 0x18000, 0x50000000
vs_end:

    /* One 8 x 8 tile block. Two triangles share the top-to-bottom edge. */
    .space 0x80 - (. - gpu_data)
    .word 512, 0x1000010b, BLOCKING, 0x1000010c, 0x07000700, 0x10000109
    .word 1, 0x30000000, 0x3100, 0x28000001
    .word 0, 0x10000107, 0x43000000, 0x10000108, 0, 0x10000105, 0x43000000, 0x10000106
    .word 0x2600, 0x1000010b, 0x3200, 0x80000314, 0x3140, 0x10000100
    .word 0x31c0, 0x10000101, 0x06000000, 0x00240000, 0, 0x50000000
plbu_end:

    .space 0x100 - (. - gpu_data)
    .word 0x3800, 0, 0, 0
    .word 0x3180, 0x8003, 0, 0
    .word 0x3140, 0x8020
    .space 0x180 - (. - gpu_data)
    .float 64, 0, 0, 1, 128, 64, 0, 1, 64, 128, 0, 1, 0, 64, 0, 1
    .short 0, 1, 2, 0, 2, 3
    .space 0x1e0 - (. - gpu_data)
    .word 0xb00b0ec2, 0x400002c1, 0x40034400, 0x000ad408  /* Copy XYZW */
    .space 0x200 - (. - gpu_data)
    .word 0, 0, 0xfc3b1ad2, 0x3e, 0, 7, 7, 0, 0xf807, 0x3244, 0, 0x3260
    .space 0x240 - (. - gpu_data)
    .word 0x00001224, 0x00000800, 0x001c9e00, 0x000f9e00  /* Move uniform to output */
    .space 0x260 - (. - gpu_data)
    .word 0x3280
    .space 0x280 - (. - gpu_data)
    .word 0x38003c00, 0x3c000000  /* RGBA half floats (1, 0.5, 0, 1) */

    .space 0x2a0 - (. - gpu_data)
    .set tile, 0
    .rept 64
        .word 0, (0xb8000000 | ((tile / 8) << 8) | (tile & 7)), 0xe0000702, 0xb0000000
        .set tile, tile + 1
    .endr
    .word 0, 0xbc000000
.endm
