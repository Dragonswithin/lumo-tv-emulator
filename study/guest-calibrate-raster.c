// SPDX-License-Identifier: GPL-2.0-or-later
// Build this file twice. The same arithmetic draws one or four adjacent
// pixels per step. No WebKit, canvas API, display or GPU is involved.
#include "guest-calibrate-raster.h"

#ifdef CALIBRATE_NEON
#include <arm_neon.h>
#define PAINT paint_neon
typedef uint32x4_t Pixels;
typedef float32x4_t Values;
enum { LANES = 4 };
static inline Pixels load(const uint32_t *p) { return vld1q_u32(p); }
static inline void store(uint32_t *p, Pixels v) { vst1q_u32(p, v); }
static inline Values unpack(Pixels p) { return vcvtq_f32_u32(p & 255u); }
static inline Pixels quantize(Values v) {
    v = vmaxq_f32(vdupq_n_f32(0.0f), vminq_f32(v, vdupq_n_f32(1.0f)));
    return vcvtq_u32_f32(v * 255.0f + 0.5f);
}
#else
#ifdef __ARM_NEON
#error The scalar object must use -mfpu=vfpv3-d16
#endif
#include <math.h>
#define PAINT paint_scalar
typedef uint32_t Pixels;
typedef float Values;
enum { LANES = 1 };
static inline Pixels load(const uint32_t *p) { return *p; }
static inline void store(uint32_t *p, Pixels v) { *p = v; }
static inline Values unpack(Pixels p) { return (float)(p & 255u); }
static inline Pixels quantize(Values v) {
    v = fmaxf(0.0f, fminf(v, 1.0f));
    return (uint32_t)(v * 255.0f + 0.5f);
}
#endif

// Bilinear sampling at fractional offsets followed by a contrast adjustment
// that exercises both ends of the clamp. All coefficients are exact in
// binary. The largest intermediate numerator fits in 24 significant bits.
static inline Pixels channel(Pixels a, Pixels b, Pixels c, Pixels d, float dx, float dy) {
    Values top = unpack(a) + (unpack(b) - unpack(a)) * dx;
    Values bottom = unpack(c) + (unpack(d) - unpack(c)) * dx;
    Values sample = top + (bottom - top) * dy;
    return quantize(sample * (1.5f / 256.0f) - 0.25f);
}

void PAINT(const SourceRows src, Pictures dst) {
    _Static_assert(TILE_W % LANES == 0, "whole span");
    for (unsigned f = 0; f < TILES; ++f) {
        float dy = (2 * f + 1) * 0.125f, dx = 1.0f - dy;
        for (unsigned y = 0; y < TILE_H; ++y) {
            for (unsigned x = 0; x < TILE_W; x += LANES) {
                Pixels a = load(&src[y][x]), b = load(&src[y][x + 1]);
                Pixels c = load(&src[y + 1][x]), d = load(&src[y + 1][x + 1]);
                Pixels blue = channel(a, b, c, d, dx, dy);
                Pixels green = channel(a >> 8, b >> 8, c >> 8, d >> 8, dx, dy);
                Pixels red = channel(a >> 16, b >> 16, c >> 16, d >> 16, dx, dy);
                // Opaque ARGB to ABGR.
                store(&dst[f][y][x], 0xff000000u | (blue << 16) | (green << 8) | red);
            }
        }
    }
}
