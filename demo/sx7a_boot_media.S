/* SPDX-License-Identifier: GPL-2.0-or-later
 * Original MIPS test program. Each media CPU signs in from its entry point
 * in the shared low RAM, then sleeps. No device firmware is used.
 */
.set noreorder
.set mips32
.text
    lui     $8, 0xa001             /* uncached address of RAM at 0x10000 */
#ifdef DISPLAY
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
