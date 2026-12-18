/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Common packed pixel arithmetic for the M60-D1 GPU and 2D engine. */
#ifndef LUMO_LANES_H
#define LUMO_LANES_H

#ifdef __SSE2__
#include <emmintrin.h>

/* Two independent BGRA pixels in eight unsigned 16-bit lanes. The high
 * byte of (n+128)+((n+128)>>8) rounds n/255 exactly for n <= 255*255.
 * Saturation is deferred to the final byte pack. */
static inline __m128i sx7a_round_unorm8(__m128i product)
{
    product = _mm_add_epi16(product, _mm_set1_epi16(128));
    return _mm_srli_epi16(_mm_add_epi16(product, _mm_srli_epi16(product, 8)), 8);
}

static inline __m128i sx7a_add_over(__m128i src, __m128i dst)
{
    __m128i alpha = _mm_shufflelo_epi16(_mm_shufflehi_epi16(src, 255), 255);
    __m128i inv = _mm_sub_epi16(_mm_set1_epi16(255), alpha);
    return _mm_add_epi16(src, sx7a_round_unorm8(_mm_mullo_epi16(dst, inv)));
}

/* Straight RGB with SRC_ALPHA and ONE_MINUS_SRC_ALPHA. In the alpha
 * channel the source factor can be ONE or SRC_ALPHA. In either case
 * the sum is at most 255*255, so round just once after adding. */
static inline __m128i sx7a_alpha_mix(__m128i src, __m128i dst, __m128i alpha_one)
{
    __m128i alpha = _mm_shufflelo_epi16(_mm_shufflehi_epi16(src, 255), 255);
    __m128i inv = _mm_sub_epi16(_mm_set1_epi16(255), alpha);
    __m128i a = _mm_mullo_epi16(src, _mm_or_si128(alpha, alpha_one));
    return sx7a_round_unorm8(_mm_add_epi16(a, _mm_mullo_epi16(dst, inv)));
}
#endif

#endif
