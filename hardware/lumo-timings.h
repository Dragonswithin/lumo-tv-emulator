/* SPDX-License-Identifier: GPL-2.0-or-later */
/* M60-D1 virtual source timings, shared with sim/sx7a_signals.py.
 * CTA VIC, 128 + DMT ID, or 240/241 for the two GTF standard timings.
 * The CTA codes also cover the duplicate DTDs and DMT 04 / 52.
 * Values cross-checked with edid-decode -L on the six factory EDIDs.
 * Pixel clock (kHz), transmitted width, frame height, H front/sync/back,
 * V front/sync/back per field, then flags (1 interlaced, 2 +H, 4 +V).
 * Interlaced fields have a further half-line. SD interlace repeats pixels.
 * This lists input waveforms, independently of any receiver's abilities. */
SX7A_TIMING(  1,  25175,  640,  480,   16,  96,  48, 10,  2, 33, 0)
SX7A_TIMING(  2,  27000,  720,  480,   16,  62,  60,  9,  6, 30, 0)
SX7A_TIMING(  3,  27000,  720,  480,   16,  62,  60,  9,  6, 30, 0)
SX7A_TIMING(  4,  74250, 1280,  720,  110,  40, 220,  5,  5, 20, 6)
SX7A_TIMING(  5,  74250, 1920, 1080,   88,  44, 148,  2,  5, 15, 7)
SX7A_TIMING(  6,  27000, 1440,  480,   38, 124, 114,  4,  3, 15, 1)
SX7A_TIMING(  7,  27000, 1440,  480,   38, 124, 114,  4,  3, 15, 1)
SX7A_TIMING( 16, 148500, 1920, 1080,   88,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 17,  27000,  720,  576,   12,  64,  68,  5,  5, 39, 0)
SX7A_TIMING( 18,  27000,  720,  576,   12,  64,  68,  5,  5, 39, 0)
SX7A_TIMING( 19,  74250, 1280,  720,  440,  40, 220,  5,  5, 20, 6)
SX7A_TIMING( 21,  27000, 1440,  576,   24, 126, 138,  2,  3, 19, 1)
SX7A_TIMING( 22,  27000, 1440,  576,   24, 126, 138,  2,  3, 19, 1)
SX7A_TIMING( 31, 148500, 1920, 1080,  528,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 32,  74250, 1920, 1080,  638,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 33,  74250, 1920, 1080,  528,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 34,  74250, 1920, 1080,   88,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 63, 297000, 1920, 1080,   88,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 64, 297000, 1920, 1080,  528,  44, 148,  4,  5, 36, 6)
SX7A_TIMING( 93, 297000, 3840, 2160, 1276,  88, 296,  8, 10, 72, 6)
SX7A_TIMING( 94, 297000, 3840, 2160, 1056,  88, 296,  8, 10, 72, 6)
SX7A_TIMING( 95, 297000, 3840, 2160,  176,  88, 296,  8, 10, 72, 6)
SX7A_TIMING( 96, 594000, 3840, 2160, 1056,  88, 296,  8, 10, 72, 6)
SX7A_TIMING( 97, 594000, 3840, 2160,  176,  88, 296,  8, 10, 72, 6)
SX7A_TIMING( 98, 297000, 4096, 2160, 1020,  88, 296,  8, 10, 72, 6)
SX7A_TIMING( 99, 297000, 4096, 2160,  968,  88, 128,  8, 10, 72, 6)
SX7A_TIMING(100, 297000, 4096, 2160,   88,  88, 128,  8, 10, 72, 6)
SX7A_TIMING(101, 594000, 4096, 2160,  968,  88, 128,  8, 10, 72, 6)
SX7A_TIMING(102, 594000, 4096, 2160,   88,  88, 128,  8, 10, 72, 6)
SX7A_TIMING(134,  31500,  640,  480,   16,  64, 120,  1,  3, 16, 0)
SX7A_TIMING(137,  40000,  800,  600,   40, 128,  88,  1,  4, 23, 6)
SX7A_TIMING(138,  50000,  800,  600,   56, 120,  64, 37,  6, 23, 6)
SX7A_TIMING(139,  49500,  800,  600,   16,  80, 160,  1,  3, 21, 6)
SX7A_TIMING(144,  65000, 1024,  768,   24, 136, 160,  3,  6, 29, 0)
SX7A_TIMING(145,  75000, 1024,  768,   24, 136, 144,  3,  6, 29, 0)
SX7A_TIMING(146,  78750, 1024,  768,   16,  96, 176,  1,  3, 28, 6)
SX7A_TIMING(240, 302016, 1920, 1080,  152, 208, 360,  1,  3, 60, 4)
SX7A_TIMING(241, 368759, 1920, 1080,  152, 216, 368,  1,  3, 73, 4)
