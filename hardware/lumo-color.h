/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Utgard per-fragment operations for one UNORM8 color attachment.
 * Fields follow Mesa Lima genxml/common.xml. The dual-source factors
 * require a second shader result and aren't on this path. A draw covers
 * whole pixels, or each of their four samples by itself when the four bits
 * that Mesa calls MSAA hold 13. No source shows another value, so a sixteen
 * sample mode stays unknown. The sample mask counts in both cases, because
 * Mesa restores a multisampled image with four masked draws. */
#ifndef LUMO_COLOR_H
#define LUMO_COLOR_H

#include <stdint.h>
#include <stdbool.h>
#include "lumo-depth.h"
#include "lumo-lanes.h"

typedef enum { SX7_REPLACE, SX7_OVER, SX7_COMBINE } SX7Blend;

typedef struct {
    uint8_t op, src, dst;
} SX7Equation;

typedef struct {
    SX7Equation rgb, alpha;
    uint8_t compare, ref;
    uint32_t constant, mask;
    uint8_t hidden;                   /* one bit for each sample to leave alone */
    bool multisample, alpha_coverage, alpha_one;
    SX7Depth depth;
} SX7Color;

static bool sx7_factor_valid(unsigned factor)
{
    return factor <= 4 || (factor >= 8 && factor <= 11) ||
           (factor >= 16 && factor <= 18) || (factor >= 24 && factor <= 26);
}

static bool sx7_equation_valid(SX7Equation eq)
{
    if (eq.op == 3) {
        return eq.src < 16 && eq.dst == 0;
    }
    return eq.op <= 5 && sx7_factor_valid(eq.src) && sx7_factor_valid(eq.dst);
}

static bool sx7_color_state(const uint32_t *state, SX7Color *c, SX7Blend *mode)
{
    uint32_t ctrl = state[2];
    unsigned kind = (ctrl >> 24) & 15;
    /* Kind 12 is a normal draw and kind 0 a screen reload. The command
     * decoder checks the primitive type in bits 10 and 11 of word 8. */
    unsigned coverage = (state[8] >> 3) & 15;
    c->multisample = coverage == 13;
    c->alpha_coverage = state[8] & 0x80;
    c->alpha_one = state[8] & 0x100;
    c->hidden = ~(state[8] >> 12) & 15;
    /* OpenGL turns alpha into coverage only when it draws samples. Nothing
     * tells whether the hardware or its driver sees to that. */
    if ((kind != 12 && kind) || !sx7_depth_state(state, &c->depth) || (state[8] & 0x200) ||
        (coverage && !c->multisample) || (!c->multisample && (c->alpha_coverage || c->alpha_one))) {
        return false;
    }
    c->compare = state[8] & 7;
    c->ref = state[7] >> 16;
    c->rgb = (SX7Equation){ctrl & 7, (ctrl >> 6) & 31, (ctrl >> 11) & 31};
    c->alpha = (SX7Equation){(ctrl >> 3) & 7, (ctrl >> 16) & 15, (ctrl >> 20) & 15};
    if (!sx7_equation_valid(c->rgb) || !sx7_equation_valid(c->alpha)) {
        return false;
    }
    c->constant = (state[0] & 255) | ((state[0] >> 8) & 0xff00) |
                  ((state[1] & 255) << 16) | ((state[1] << 8) & 0xff000000);
    c->mask = ((ctrl & (1u << 28)) ? 0xff0000 : 0) |
              ((ctrl & (1u << 29)) ? 0x00ff00 : 0) |
              ((ctrl & (1u << 30)) ? 0x0000ff : 0) |
              ((ctrl & (1u << 31)) ? 0xff000000 : 0);
    *mode = SX7_COMBINE;
    if (c->mask == UINT32_MAX && c->compare == 7 && c->rgb.op == 2 &&
        c->alpha.op == 2 && c->rgb.src == 11 && c->alpha.src == 11) {
        if (c->rgb.dst == 3 && c->alpha.dst == 3) {
            *mode = SX7_REPLACE;
        } else if (c->rgb.dst == 24 && c->alpha.dst == 8) {
            *mode = SX7_OVER;
        }
    }
    return true;
}

/* Whether only the general rasterizer can finish the draw's fragments. */
static inline bool sx7_color_general(const SX7Color *c)
{
    return c->multisample || c->depth.written || c->depth.offset_scale != 0 || c->depth.offset_units != 0;
}

static inline unsigned sx7_factor(unsigned factor, unsigned shift, uint32_t src,
                                  uint32_t dst, uint32_t constant)
{
    if (factor == 4) {
        unsigned a = src >> 24, b = 255 - (dst >> 24);
        return shift == 24 ? 255 : a < b ? a : b;
    }
    unsigned index = factor & 3;
    uint32_t word = index == 0 ? src : index == 1 ? dst : index == 2 ? constant : 0;
    unsigned value = (word >> (factor & 16 ? 24 : shift)) & 255;
    return factor & 8 ? 255 - value : value;
}

static inline uint32_t sx7_logic(unsigned table, uint32_t src, uint32_t dst)
{
    return ((table & 1) ? ~src & ~dst : 0) | ((table & 2) ? ~src & dst : 0) |
           ((table & 4) ? src & ~dst : 0) | ((table & 8) ? src & dst : 0);
}

static inline unsigned sx7_channel(SX7Equation eq, unsigned shift, uint32_t src,
                                   uint32_t dst, uint32_t constant)
{
    if (eq.op == 3) {
        return (sx7_logic(eq.src, src, dst) >> shift) & 255;
    }
    int s = (src >> shift) & 255, d = (dst >> shift) & 255;
    int a = s * sx7_factor(eq.src, shift, src, dst, constant);
    int b = d * sx7_factor(eq.dst, shift, src, dst, constant);
    int value = eq.op == 0 ? a - b : eq.op == 1 ? b - a : a + b;
    value = value <= 0 ? 0 : value >= 65025 ? 255 : (value + 127) / 255;
    /* Utgard's min/max compare the weighted sum to the old destination. */
    if ((eq.op == 4 && value > d) || (eq.op == 5 && value < d)) {
        return d;
    }
    return value;
}

static inline uint32_t sx7_combine(const SX7Color *c, uint32_t src, uint32_t dst)
{
    if (!sx7_compare(c->compare, src >> 24, c->ref)) {
        return dst;
    }
    uint32_t color = 0;
    for (unsigned i = 0; i < 32; i += 8) {
        color |= sx7_channel(i == 24 ? c->alpha : c->rgb, i, src, dst, c->constant) << i;
    }
    return (color & c->mask) | (dst & ~c->mask);
}

#ifdef __SSE2__
/* Both equations have to match. More general factors, subtract, min/max
 * and logic operations continue through the per-channel evaluator. */
typedef enum { SPAN_GENERAL, SPAN_COPY, SPAN_PLUS, SPAN_OVER, SPAN_OVER_RGB, SPAN_ALPHA } SX7Span;

static inline SX7Span sx7_span_equation(const SX7Color *c)
{
    if (c->rgb.op == 2 && c->alpha.op == 2) {
        if (c->rgb.src == 11 && c->rgb.dst == 24 && c->alpha.src == 3 && c->alpha.dst == 11) {
            return SPAN_OVER_RGB; /* premultiplied RGB, keep destination alpha */
        }
        if (c->rgb.src == 11 && c->alpha.src == 11) {
            if (c->rgb.dst == 3 && c->alpha.dst == 3) {
                return SPAN_COPY;
            }
            if (c->rgb.dst == 11 && c->alpha.dst == 11) {
                return SPAN_PLUS;
            }
            if (c->rgb.dst == 24 && c->alpha.dst == 8) {
                return SPAN_OVER;
            }
        } else if (c->rgb.src == 16 && c->rgb.dst == 24 && c->alpha.dst == 8 &&
                   (c->alpha.src == 0 || c->alpha.src == 11)) {
            return SPAN_ALPHA;
        }
    }
    return SPAN_GENERAL;
}

static inline __m128i sx7_color_mask(const SX7Color *c, __m128i src)
{
    __m128i mask = _mm_set1_epi32(c->mask);
    if (c->compare == 7) {
        return mask;
    }
    /* The three predicate bits select less, equal and greater. Test the
     * shaded alpha, before applying either equation or the write mask. */
    __m128i ref = _mm_set1_epi32(c->ref);
    __m128i a = _mm_srli_epi32(src, 24);
    __m128i pass = _mm_setzero_si128();
    if (c->compare & 1) {
        pass = _mm_cmpgt_epi32(ref, a);
    }
    if (c->compare & 2) {
        pass = _mm_or_si128(pass, _mm_cmpeq_epi32(a, ref));
    }
    if (c->compare & 4) {
        pass = _mm_or_si128(pass, _mm_cmpgt_epi32(a, ref));
    }
    return _mm_and_si128(pass, mask);
}
#endif

static void sx7_combine_span(const SX7Color *c, uint32_t *dst, const uint32_t *src, unsigned n)
{
    if (!c->mask || !c->compare) {
        return;
    }
    unsigned i = 0;
#ifdef __SSE2__
    SX7Span op = sx7_span_equation(c);
    if (op != SPAN_GENERAL) {
        __m128i zero = _mm_setzero_si128();
        __m128i alpha_one = c->alpha.src == 11 ? _mm_set_epi16(255, 0, 0, 0, 255, 0, 0, 0) : zero;
        for (; i + 4 <= n; i += 4) {
            __m128i s = _mm_loadu_si128((const __m128i *)(src + i));
            __m128i d = _mm_loadu_si128((const __m128i *)(dst + i));
            __m128i mask = sx7_color_mask(c, s);
            if (op == SPAN_OVER_RGB) {
                mask = _mm_and_si128(mask, _mm_set1_epi32(0x00ffffff));
            }
            if (op == SPAN_PLUS) {
                s = _mm_adds_epu8(s, d);
            } else if (op == SPAN_ALPHA || op == SPAN_OVER || op == SPAN_OVER_RGB) {
                __m128i lo = _mm_unpacklo_epi8(s, zero), hi = _mm_unpackhi_epi8(s, zero);
                __m128i dl = _mm_unpacklo_epi8(d, zero), dh = _mm_unpackhi_epi8(d, zero);
                if (op == SPAN_ALPHA) {
                    lo = sx7a_alpha_mix(lo, dl, alpha_one);
                    hi = sx7a_alpha_mix(hi, dh, alpha_one);
                } else {
                    lo = sx7a_add_over(lo, dl);
                    hi = sx7a_add_over(hi, dh);
                }
                s = _mm_packus_epi16(lo, hi);
            }
            __m128i out = _mm_or_si128(_mm_and_si128(s, mask), _mm_andnot_si128(mask, d));
            _mm_storeu_si128((__m128i *)(dst + i), out);
        }
    }
#endif
    for (; i < n; ++i) {
        dst[i] = sx7_combine(c, src[i], dst[i]);
    }
}
#endif
