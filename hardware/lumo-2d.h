/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Bounded SX7 2D hardware for the linear ARGB operations of the stock software.
 * blit() checks and runs one command from its registers. A command that the
 * model does not know returns false and draws nothing.
 *
 * The guest reserves the SURFACE range for graphics. On SX7A the engine also
 * reaches the AV processor's frame memory, where the stock photo viewer keeps
 * its pictures. The pool argument maps guest memory from SURFACE_ORIGIN to
 * SURFACE_END. Base addresses use 16-byte units and strides are in pixels.
 * Blend factors are provisional, not a color reference. The memory guard
 * (lumo-pman.h) decides about each surface before its first pixel. A stopped
 * command counts as refused here. The chip would draw what it may. */
#ifndef LUMO_2D_H
#define LUMO_2D_H

#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include "lumo-pman.h"
#ifdef LUMO_SX7A_488
#include "lumo-lanes.h"
#endif

#ifdef LUMO_SX7B_DRAW
/* Both profiles keep the scanout pages and work surfaces in the low bank. */
#ifdef LUMO_SX7A_488
#define SURFACE_BASE 0x25700000u
#define SURFACE_MIB 226u
/* VFB1 in the stock memory map. It holds no scanout page. */
#define SX7A_FRAMES_BASE 0x12300000u
#define SX7A_FRAMES_END 0x1f100000u
#define SURFACE_ORIGIN SX7A_FRAMES_BASE
#else
#define SURFACE_BASE 0x1f500000u
#define SURFACE_MIB 224u
#define SURFACE_ORIGIN SURFACE_BASE
#endif
#define SX7B_PAGE_BYTES (1920u * 1080u * 4u)
/* The last page holds the display CPU and Linux driver's shared startup messages. */
#define SURFACE_END (SURFACE_BASE + SURFACE_MIB * 1024u * 1024u - 4096u)
#define SURFACE_OFFSET SURFACE_ORIGIN
#else
#define SURFACE_BASE 0xa6700000u
#define SURFACE_END  0xb0600000u
#define SURFACE_ORIGIN SURFACE_BASE
#define SURFACE_OFFSET (1536 * MiB + (SURFACE_BASE - 0x80000000u))
#endif
#define BLIT_BASE 0xf6001000u
/* Command bits for the source 1 clamp window and scaler. */
#define SX7A_2D_CLAMP 0x04000000u
#define SX7A_2D_SCALE 0x00100000u

static uint32_t *rectangle(uint8_t *pool, uint32_t address, uint32_t pitch, uint32_t origin,
                           uint32_t width, uint32_t height)
{
    uint32_t x = origin >> 16, y = origin & 0xffff;
    uint64_t base = (uint64_t)address << 4;
    if (!pitch || pitch > 4096 || !width || !height || x + width > pitch || y + height > 4096) {
        return NULL;
    }
    uint64_t start = base + ((uint64_t)y * pitch + x) * 4;
    uint64_t end = start + ((uint64_t)(height - 1) * pitch + width) * 4;
#ifdef LUMO_SX7A_488
    if (base >= SX7A_FRAMES_BASE && base < SX7A_FRAMES_END) {
        return end > SX7A_FRAMES_END || !pman_pass(PMAN_GRAPHICS, PMAN_READ, start, end - start) ?
               NULL : (uint32_t *)(pool + (start - SURFACE_ORIGIN));
    }
#endif
    if (base < SURFACE_BASE || end > SURFACE_END || width > 2048 || height > 1200) {
        return NULL;
    }
#ifdef LUMO_SX7B_DRAW
    uint64_t page = base - SURFACE_BASE;
    if (page < 2u * SX7B_PAGE_BYTES) {
        if ((page && page != SX7B_PAGE_BYTES) || pitch != 1920 || end > base + SX7B_PAGE_BYTES) {
            return NULL;
        }
    } else {
#ifdef LUMO_SX7A_488
        /* Small ARGB images start at the allocation origin and pad each
         * row to 16 pixels, e.g. a 30-wide icon has a 32-pixel stride. */
        bool tile = !origin && pitch == ((width + 15u) & ~15u) && height <= 1080;
        /* The native TV menus first draw into a work surface. The driver
         * saves and restores just the rows touched by a popup, sometimes
         * taking a source rectangle partway down a larger image. */
        bool work = pitch == 1920 && y + height <= 1080;
#else
        bool tile = !origin && pitch == 48 && width == 40 && height == 40;
        bool work = !origin && pitch == 1920 && width == 1920 && height == 1080;
#endif
        if (!tile && !work) {
            return NULL;
        }
    }
#endif
    return pman_pass(PMAN_GRAPHICS, PMAN_READ, start, end - start) ?
           (uint32_t *)(pool + (start - SURFACE_ORIGIN)) : NULL;
}

/* A rectangle that the command draws to. */
static uint32_t *sx7_2d_target(uint8_t *pool, uint32_t address, uint32_t pitch, uint32_t origin,
                               uint32_t width, uint32_t height)
{
    uint32_t *first = rectangle(pool, address, pitch, origin, width, height);
    return first && pman_pass(PMAN_GRAPHICS, PMAN_WRITE, SURFACE_ORIGIN + ((uint8_t *)first - pool),
                              ((uint64_t)(height - 1) * pitch + width) * 4) ? first : NULL;
}

/* Compare two validated rectangles in bytes. Only walk the sorted row
 * spans when the bounding ranges intersect. Padding is never sampled. */
static bool blit_overlap(const void *a, unsigned ap, unsigned aw, unsigned ah,
                         const void *b, unsigned bp, unsigned bw, unsigned bh)
{
    const uint8_t *src = a, *dst = b;
    if (src >= dst + (bh - 1) * bp + bw || dst >= src + (ah - 1) * ap + aw) {
        return false;
    }
    unsigned i = 0, j = 0;
    while (i < ah && j < bh) {
        if (src + i * ap + aw <= dst + j * bp) {
            ++i;
        } else if (dst + j * bp + bw <= src + i * ap) {
            ++j;
        } else {
            return true;
        }
    }
    return false;
}

static uint32_t over(uint32_t src, uint32_t dst, bool premultiplied)
{
    uint32_t alpha = src >> 24;
    if (!alpha) {
        return dst;
    }
    if (alpha == 255) {
        return src;
    }
    uint32_t result = 0;
    for (unsigned bit = 0; bit < 32; bit += 8) {
        uint32_t a = (src >> bit) & 255;
        uint32_t b = (dst >> bit) & 255;
        uint32_t weight = premultiplied || bit == 24 ? 255 : alpha;
        uint32_t c = (a * weight + b * (255 - alpha) + 127) / 255;
        result |= (c < 255 ? c : 255) << bit;
    }
    return result;
}

#ifdef LUMO_SX7A_488
/* The TV menu often covers only a narrow strip of a full-sized ARGB
 * surface. Do not read or dirty the destination of a transparent span.
 * Caller has checked the full spans, pitch, clip and non-overlap. */
static void sx7a_over_row(uint32_t *dst, const uint32_t *src, unsigned width)
{
    unsigned x = 0;
#ifdef __SSE2__
    const __m128i zero = _mm_setzero_si128();
    for (; x + 4 <= width; x += 4) {
        __m128i s = _mm_loadu_si128((const __m128i *)(src + x));
        __m128i alpha = _mm_srli_epi32(s, 24);
        __m128i clear = _mm_cmpeq_epi32(alpha, zero);
        if (_mm_movemask_epi8(clear) == 0xffff) {
            continue;
        }
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(alpha, _mm_set1_epi32(255))) != 0xffff) {
            /* Match over() for zero-alpha pixels with residual RGB. */
            s = _mm_andnot_si128(clear, s);
            __m128i d = _mm_loadu_si128((const __m128i *)(dst + x));
            __m128i lo = sx7a_add_over(_mm_unpacklo_epi8(s, zero), _mm_unpacklo_epi8(d, zero));
            __m128i hi = sx7a_add_over(_mm_unpackhi_epi8(s, zero), _mm_unpackhi_epi8(d, zero));
            s = _mm_packus_epi16(lo, hi);
        }
        _mm_storeu_si128((__m128i *)(dst + x), s);
    }
#endif
    for (; x < width; ++x) {
        dst[x] = over(src[x], dst[x], true);
    }
}

/* When both inputs are multiplied by alpha and the result is divided
 * again, keep straight ARGB in the work surface. Use one division per
 * channel so low coverage edges survive the round trip. */
static uint32_t straight_over(uint32_t src, uint32_t dst)
{
    unsigned sa = src >> 24, da = dst >> 24;
    if (!sa) {
        return dst;
    }
    if (!da || sa == 255) {
        return src;
    }
    unsigned sw = sa * 255, dw = da * (255 - sa), sum = sw + dw;
    uint32_t color = ((sum + 127u) / 255u) << 24;
    for (unsigned bit = 0; bit < 24; bit += 8) {
        unsigned channel = ((src >> bit) & 255u) * sw + ((dst >> bit) & 255u) * dw;
        color |= ((channel + sum / 2) / sum) << bit;
    }
    return color;
}

#ifdef __SSE2__
/* For opaque destinations the output also has full coverage. Each
 * component is (src * alpha + dst * (255 - alpha)) / 255, rounded. */
static inline __m128i sx7a_straight_opaque(__m128i s, __m128i d)
{
    return sx7a_alpha_mix(s, d, _mm_setzero_si128());
}

static inline __m128i sx7a_div255(__m128i x)
{
    x = _mm_add_epi32(x, _mm_set1_epi32(128));
    return _mm_srli_epi32(_mm_add_epi32(x, _mm_srli_epi32(x, 8)), 8);
}

/* Four independent straight-alpha pixels. As in straight_over(), add
 * floor(sum/2) before dividing. The numerator is below 2^24, exactly
 * representable as binary32. A non-integral quotient is at least
 * 1/65025 from a different integer, greater than one float step up
 * through 256. Truncating the packed division gives the integer result. */
static inline __m128i sx7a_straight_mix(__m128i s, __m128i d, __m128i sa, __m128i da)
{
    const __m128i zero = _mm_setzero_si128(), byte = _mm_set1_epi32(255);
    __m128i sw = _mm_mullo_epi16(sa, byte);
    __m128i dw = _mm_mullo_epi16(da, _mm_sub_epi32(byte, sa));
    __m128i sum = _mm_add_epi32(sw, dw);
    __m128i a = sx7a_div255(sum);
    /* Avoid division by zero when both pixels are transparent. The
     * caller preserves the destination RGB in those lanes. */
    sum = _mm_sub_epi32(sum, _mm_cmpeq_epi32(sum, zero));
    __m128 divisor = _mm_cvtepi32_ps(sum);
    __m128 half = _mm_cvtepi32_ps(_mm_srli_epi32(sum, 1));
    __m128i pixel = _mm_slli_epi32(a, 24);
    for (unsigned bit = 0; bit < 24; bit += 8) {
        __m128 sc = _mm_cvtepi32_ps(_mm_and_si128(byte, _mm_srli_epi32(s, bit)));
        __m128 dc = _mm_cvtepi32_ps(_mm_and_si128(byte, _mm_srli_epi32(d, bit)));
        __m128 c = _mm_add_ps(_mm_mul_ps(sc, _mm_cvtepi32_ps(sw)), _mm_mul_ps(dc, _mm_cvtepi32_ps(dw)));
        __m128i channel = _mm_cvttps_epi32(_mm_div_ps(_mm_add_ps(c, half), divisor));
        pixel = _mm_or_si128(pixel, _mm_slli_epi32(channel, bit));
    }
    return pixel;
}
#endif

static void sx7a_straight_row(uint32_t *dst, const uint32_t *src, unsigned width, unsigned opacity)
{
    unsigned x = 0;
#ifdef __SSE2__
    const __m128i zero = _mm_setzero_si128(), byte = _mm_set1_epi32(255);
    for (; x + 4 <= width; x += 4) {
        __m128i s = _mm_loadu_si128((const __m128i *)(src + x));
        __m128i sa = _mm_srli_epi32(s, 24);
        if (opacity != 255) {
            sa = sx7a_div255(_mm_mullo_epi16(sa, _mm_set1_epi32(opacity)));
            s = _mm_or_si128(_mm_and_si128(s, _mm_set1_epi32(0xffffff)), _mm_slli_epi32(sa, 24));
        }
        __m128i clear = _mm_cmpeq_epi32(sa, zero);
        if (_mm_movemask_epi8(clear) == 0xffff) {
            continue;
        }
        if (_mm_movemask_epi8(_mm_cmpeq_epi32(sa, byte)) != 0xffff) {
            __m128i d = _mm_loadu_si128((const __m128i *)(dst + x));
            __m128i da = _mm_srli_epi32(d, 24);
            if (_mm_movemask_epi8(_mm_cmpeq_epi32(da, byte)) == 0xffff) {
                __m128i lo = sx7a_straight_opaque(_mm_unpacklo_epi8(s, zero), _mm_unpacklo_epi8(d, zero));
                __m128i hi = sx7a_straight_opaque(_mm_unpackhi_epi8(s, zero), _mm_unpackhi_epi8(d, zero));
                s = _mm_or_si128(_mm_packus_epi16(lo, hi), _mm_set1_epi32(0xff000000));
            } else if (_mm_movemask_epi8(_mm_cmpeq_epi32(da, zero)) != 0xffff) {
                s = sx7a_straight_mix(s, d, sa, da);
            }
            s = _mm_or_si128(_mm_and_si128(d, clear), _mm_andnot_si128(clear, s));
        }
        _mm_storeu_si128((__m128i *)(dst + x), s);
    }
#endif
    for (; x < width; ++x) {
        uint32_t alpha = ((src[x] >> 24) * opacity + 127u) / 255u;
        dst[x] = straight_over((src[x] & 0xffffff) | (alpha << 24), dst[x]);
    }
}

/* Source 1 scaling. The TGE driver writes 16.16 steps, a pair of initial
 * fractions, and inclusive 12-bit clamp bounds. Use bilinear samples for
 * the corner-aligned mode. The hardware's internal filter precision is
 * unknown, so keep all 16 fractional bits until rounding to ARGB8. */
static inline uint32_t sx7a_filter(const uint32_t *a, const uint32_t *b, unsigned next,
                                   unsigned fx, unsigned fy)
{
    unsigned color = 0;
    for (unsigned bit = 0; bit < 32; bit += 8) {
        unsigned top = ((a[0] >> bit) & 255) * (65536u - fx) + ((a[next] >> bit) & 255) * fx;
        unsigned bottom = ((b[0] >> bit) & 255) * (65536u - fx) + ((b[next] >> bit) & 255) * fx;
        uint64_t sum = (uint64_t)top * (65536u - fy) + (uint64_t)bottom * fy;
        color |= (uint32_t)((sum + 0x80000000u) >> 32) << bit;
    }
    return color;
}

static inline unsigned sx7a_clamp_axis(uint64_t pos, unsigned low, unsigned high)
{
    return pos < (low << 16) ? low << 16 : pos > (high << 16) ? high << 16 : (unsigned)pos;
}

#ifdef __SSE2__
/* Interpolate the four bytes of a column into separate 16.16 lanes.
 * Centering the weight makes a signed 16-bit multiply exact, including
 * a weight of zero. Keep the low bits through the subsequent row filter. */
static inline __m128i sx7a_column(uint32_t top, uint32_t bottom, unsigned fy)
{
    __m128i zero = _mm_setzero_si128();
    __m128i a = _mm_unpacklo_epi8(_mm_cvtsi32_si128(top), zero);
    __m128i b = _mm_unpacklo_epi8(_mm_cvtsi32_si128(bottom), zero);
    __m128i mean = _mm_slli_epi32(_mm_unpacklo_epi16(_mm_add_epi16(a, b), zero), 15);
    __m128i diff = _mm_unpacklo_epi16(_mm_sub_epi16(b, a), zero);
    return _mm_add_epi32(mean, _mm_madd_epi16(diff, _mm_set1_epi32((int)fy - 32768)));
}

/* Return two 32.32 components including the half-unit rounding bias. */
static inline __m128i sx7a_pair(__m128i a, __m128i b, __m128i u, __m128i v)
{
    __m128i c = _mm_add_epi64(_mm_mul_epu32(a, u), _mm_mul_epu32(b, v));
    return _mm_add_epi64(c, _mm_set1_epi64x(0x80000000u));
}

static inline __m128i sx7a_whole_bytes(__m128i bg, __m128i ra)
{
    /* Shuffling the high halves needs no floating point conversion. */
    return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(bg), _mm_castsi128_ps(ra),
                                            _MM_SHUFFLE(3, 1, 3, 1)));
}

static inline uint32_t sx7a_pack_pixel(__m128i c)
{
    c = _mm_packs_epi32(c, c);
    return _mm_cvtsi128_si32(_mm_packus_epi16(c, c));
}
#endif

/* Positive horizontal steps visit a contiguous run between two source
 * columns. Reuse the two filtered columns and add their weighted slope
 * once per destination pixel. Stop before either clamp or the next pair.
 * The unrounded fixed-point result matches an independent bilinear
 * calculation even on steep negative slopes. */
static void sx7a_filter_row(uint32_t *dst, const uint32_t *top, const uint32_t *bottom,
                            unsigned width, unsigned x0, unsigned x1, uint64_t sx,
                            unsigned dx, unsigned fy)
{
#ifdef __SSE2__
    unsigned low = x0 << 16, high = x1 << 16;
    while (width) {
        unsigned x = sx7a_clamp_axis(sx, x0, x1), i = x >> 16;
        unsigned stop = sx < low ? low : (i + 1) << 16;
        unsigned n = width;
        if (sx < high) {
            n = dx >= 65536 ? 1 : (stop - sx + dx - 1) / dx;
        }
        if (n > width) {
            n = width;
        }
        unsigned j = i + (sx >= low && sx < high);
        sx += (uint64_t)n * dx;
        width -= n;
        __m128i a = sx7a_column(top[i], bottom[i], fy);
        if (n == 1 && !(x & 65535)) {
            *dst++ = sx7a_pack_pixel(_mm_srli_epi32(_mm_add_epi32(a, _mm_set1_epi32(32768)), 16));
            continue;
        }
        __m128i b = sx7a_column(top[j], bottom[j], fy);
        __m128i a0 = _mm_unpacklo_epi32(a, a), a1 = _mm_unpackhi_epi32(a, a);
        __m128i b0 = _mm_unpacklo_epi32(b, b), b1 = _mm_unpackhi_epi32(b, b);
        __m128i u = _mm_set1_epi32(65536 - (x & 65535)), v = _mm_set1_epi32(x & 65535);
        __m128i bg = sx7a_pair(a0, b0, u, v), ra = sx7a_pair(a1, b1, u, v);
        if (n == 1) {
            *dst++ = sx7a_pack_pixel(sx7a_whole_bytes(bg, ra));
            continue;
        }
        __m128i d = _mm_set1_epi32(dx);
        __m128i step0 = _mm_sub_epi64(_mm_mul_epu32(b0, d), _mm_mul_epu32(a0, d));
        __m128i step1 = _mm_sub_epi64(_mm_mul_epu32(b1, d), _mm_mul_epu32(a1, d));
        for (; n >= 4; n -= 4) {
            __m128i p[4];
            for (unsigned k = 0; k < 4; ++k) {
                p[k] = sx7a_whole_bytes(bg, ra);
                bg = _mm_add_epi64(bg, step0);
                ra = _mm_add_epi64(ra, step1);
            }
            __m128i lo = _mm_packs_epi32(p[0], p[1]), hi = _mm_packs_epi32(p[2], p[3]);
            _mm_storeu_si128((__m128i *)dst, _mm_packus_epi16(lo, hi));
            dst += 4;
        }
        for (; n; --n) {
            *dst++ = sx7a_pack_pixel(sx7a_whole_bytes(bg, ra));
            bg = _mm_add_epi64(bg, step0);
            ra = _mm_add_epi64(ra, step1);
        }
    }
#else
    for (unsigned col = 0; col < width; ++col, sx += dx) {
        unsigned x = sx7a_clamp_axis(sx, x0, x1), i = x >> 16;
        dst[col] = sx7a_filter(top + i, bottom + i, i < x1, x & 65535u, fy);
    }
#endif
}

/* A padded image can supply an interior crop. Check its full stride through
 * the last sampled row. A scaled draw indexes from the allocation origin,
 * while an unscaled draw needs a pointer to the crop's first pixel. Frame
 * memory below the graphics pool only needs the bounds of the crop. */
static const uint32_t *sx7a_image(uint8_t *pool, const uint32_t *r, unsigned origin,
                                  unsigned w, unsigned h)
{
    unsigned sp = r[0xac / 4], address = r[0xa8 / 4];
    if (sp == 1920 || address < SURFACE_BASE >> 4) {
        return rectangle(pool, address, sp, origin, w, h);
    }
    unsigned sx = origin >> 16, sy = origin & 0xffff;
    if (sx + w > sp || sp > 2048 || (sp & 15) || sy + h > 1080) {
        return NULL;
    }
    const uint32_t *src = rectangle(pool, address, sp, 0, sp, sy + h);
    return src ? src + sy * sp + sx : NULL;
}

/* The driver sets the clamp window to the source rectangle, clamped to its
 * edge. It adds log2 of the source size in bits 31-28 and 15-12 of the
 * second word, which only wrapping needs. The scale word holds the source
 * height less one, the filter enable in bit 14 and log2 of the ratio plus
 * seven from bit 16. The guest also loads four filter taps for each of 128
 * phases. Reductions use the same bilinear samples as enlargements here. */
static bool sx7a_scale(uint8_t *pool, const uint32_t *r, uint32_t *dest, unsigned w, unsigned h,
                       unsigned opacity, bool blend, uint64_t *bytes)
{
    uint32_t lo = r[0xa0 / 4], hi = r[0xa4 / 4], flags = r[0xc0 / 4];
    unsigned x0 = (lo >> 16) & 4095u, y0 = lo & 4095u;
    unsigned x1 = (hi >> 16) & 4095u, y1 = hi & 4095u;
    unsigned dx = r[0xc4 / 4], dy = r[0xc8 / 4], phase = r[0xcc / 4];
    unsigned origin = r[0x3c / 4], sp = r[0xac / 4], dp = r[0x6c / 4];
    if ((lo & 0xf000f000u) != 0x40000000u ||
        x0 > x1 || y0 > y1 || (flags & 0xfff0f000u) != 0x4000u ||
        !(flags >> 16) || (flags >> 16) > 11 || !dx || !dy || ((dx | dy) >> 24) ||
        (phase & 0x000f000fu) || (origin & 0xf000f000u) ||
        (r[0xb0 / 4] & 0xffffff00u) != 0x80e4e400u) {
        return false;
    }
    const uint32_t *src = sx7a_image(pool, r, 0, x1 + 1, y1 + 1);
    if (!src || blit_overlap(src + y0 * sp + x0, sp * 4, (x1 - x0 + 1) * 4, y1 - y0 + 1,
                             dest, dp * 4, w * 4, h)) {
        return false;
    }
    /* Estimate one read of the clamped source window, independent of
     * filter taps or how the host vectorizes a row. */
    *bytes = 4ULL * (x1 - x0 + 1) * (y1 - y0 + 1) + (blend ? 8ULL : 4ULL) * w * h;
    uint64_t sy = (origin << 16) | (phase & 65535u);
    for (unsigned row = 0; row < h; row++, sy += dy) {
        unsigned y = sx7a_clamp_axis(sy, y0, y1);
        const uint32_t *top = src + (y >> 16) * sp;
        const uint32_t *bottom = (y >> 16) < y1 ? top + sp : top;
        uint64_t sx = (origin & 0xffff0000u) | (phase >> 16);
        if (!blend) {
            sx7a_filter_row(dest + row * dp, top, bottom, w, x0, x1, sx, dx, y & 65535u);
            continue;
        }
        uint32_t filtered[256];
        for (unsigned col = 0; col < w;) {
            unsigned n = w - col < 256 ? w - col : 256;
            sx7a_filter_row(filtered, top, bottom, n, x0, x1, sx, dx, y & 65535u);
            sx7a_straight_row(dest + row * dp + col, filtered, n, opacity);
            sx += (uint64_t)n * dx;
            col += n;
        }
    }
    return true;
}

/* A8 glyph atlases have a byte stride. Keep them in the work allocation,
 * disjoint from both scanout pages and the current destination. */
static const uint8_t *sx7a_mask(uint8_t *pool, uint32_t address, uint32_t pitch,
                                uint32_t origin, unsigned width, unsigned height)
{
    unsigned x = origin >> 16, y = origin & 65535u;
    uint64_t base = (uint64_t)address << 4;
    if (!pitch || pitch > 4096 || !width || width > 2048 || !height || height > 1200 ||
        x + width > pitch || y + height > 4096 || base < SURFACE_BASE + 2u * SX7B_PAGE_BYTES) {
        return NULL;
    }
    uint64_t start = base + (uint64_t)y * pitch + x;
    uint64_t end = start + (uint64_t)(height - 1) * pitch + width;
    if (end > SURFACE_END || !pman_pass(PMAN_GRAPHICS, PMAN_READ, start, end - start)) {
        return NULL;
    }
    return pool + (start - SURFACE_ORIGIN);
}

/* The sliding menu uses signed 13-bit destinations and inclusive clips.
 * Keep the A8 mask and unscaled straight ARGB source aligned with the
 * visible part of the destination. Validate both surfaces even if hidden. */
static bool sx7a_banner(uint8_t *pool, const uint32_t *r, unsigned w, unsigned h,
                        unsigned opacity, bool glyph, uint64_t *bytes)
{
    unsigned dp = r[0x6c / 4], sp = r[0xac / 4];
    uint32_t pos = r[0x38 / 4], lo = r[0x60 / 4], hi = r[0x64 / 4];
    unsigned left = lo >> 16, top = lo & 65535u, right = hi >> 16, bottom = hi & 65535u;
    uint32_t format = glyph ? 0x18e4e400 : 0x80e4e400;
    if ((pos & 0xe000e000u) || (r[0xb0 / 4] & 0xffffff00) != format ||
        left > right || top > bottom || right >= 1920 || bottom >= 1080 || dp != 1920) {
        return false;
    }
    uint32_t *dest = sx7_2d_target(pool, r[0x68 / 4], dp, lo, right - left + 1, bottom - top + 1);
    const uint8_t *mask = glyph ? sx7a_mask(pool, r[0xa8 / 4], sp, r[0x3c / 4], w, h) : NULL;
    const uint32_t *image = glyph ? NULL : sx7a_image(pool, r, r[0x3c / 4], w, h);
    if (!dest || (!mask && !image)) {
        return false;
    }
    int x = (int)((pos >> 16) ^ 4096u) - 4096;
    int y = (int)((pos & 65535u) ^ 4096u) - 4096;
    int x0 = x < (int)left ? (int)left : x;
    int y0 = y < (int)top ? (int)top : y;
    int x1 = x + (int)w > (int)right ? (int)right + 1 : x + (int)w;
    int y1 = y + (int)h > (int)bottom ? (int)bottom + 1 : y + (int)h;
    if (x0 >= x1 || y0 >= y1) {
        return true;
    }
    w = x1 - x0;
    h = y1 - y0;
    dest += (y0 - top) * dp + (x0 - left);
    unsigned offset = (y0 - y) * sp + (x0 - x);
    if (image) {
        image += offset;
        if (blit_overlap(image, sp * 4, w * 4, h, dest, dp * 4, w * 4, h)) {
            return false;
        }
        for (unsigned row = 0; row < h; row++) {
            sx7a_straight_row(dest + row * dp, image + row * sp, w, opacity);
        }
        *bytes = 12ULL * w * h;
        return true;
    }
    mask += offset;
    if (blit_overlap(mask, sp, w, h, dest, dp * 4, w * 4, h)) {
        return false;
    }
    uint32_t rgb = r[0xb4 / 4] & 0xffffff;
    *bytes = 9ULL * w * h;           /* A8 mask and destination read + write */
    for (unsigned row = 0; row < h; row++) {
        for (unsigned col = 0; col < w; col++) {
            unsigned i = row * dp + col;
            unsigned alpha = (mask[row * sp + col] * opacity + 127u) / 255u;
            dest[i] = over(rgb | (uint32_t)alpha << 24, dest[i], false);
        }
    }
    return true;
}
#endif

/* Logical surface traffic, before any compression or cache reuse.
 * Count only accepted work, including clipped and constant sources. */
static bool sx7_blit(uint8_t *pool, const uint32_t *r, uint64_t *bytes)
{
    *bytes = 0;
    uint32_t cmd = r[0x24 / 4], mode = r[0x2c / 4];
    uint32_t size = r[0x40 / 4], pos = r[0x38 / 4];
    uint32_t w = (size >> 16) + 1, h = (size & 0xffff) + 1;
    uint32_t x = pos >> 16, y = pos & 0xffff;
    uint32_t lo = r[0x60 / 4], hi = r[0x64 / 4];
    uint32_t dp = r[0x6c / 4];
#ifdef LUMO_SX7A_488
    /* A fill samples no image. The driver keeps one command word per
     * context, so a fill can carry the flags of an earlier scaled copy. */
    const uint32_t stretch = SX7A_2D_CLAMP | SX7A_2D_SCALE;
    bool scale = (cmd & 7) != 2 && (cmd & stretch) == stretch;
    if (scale || (cmd & 7) == 2) {
        cmd &= ~stretch;
    }
#endif
    bool simple = cmd == 0x80000002 && mode == 0x5000 && r[0x70 / 4] == 0x80000000;
    if (!simple && (r[0x28 / 4] != 0xcc000000 || r[0x70 / 4] != 0x84e4e400)) {
        return false;
    }
    bool fill = simple || (cmd == 0xa0000052 && mode == 0x80805000);
    bool copy = cmd == 0xa0000051 && mode == 0x80800000;
    bool constant = cmd == 0x88000071 && mode == 0x8989a000;
    bool mix = cmd == 0xa8000071 && (mode == 0x89890400 || mode == 0x89890000);
#ifdef LUMO_SX7A_488
    /* The HDMI banner animates both the ARGB background and A8 glyphs.
     * Bit 7 enables the source plane opacity in the format word. Apply
     * it once to coverage, leaving the original straight RGB alone. */
    unsigned opacity = 255;
    if (mode == 0x89890780 || mode == 0x89192080) {
        opacity = r[0xb0 / 4] & 255u;
        mode &= ~0x80u;
    }
    mix |= cmd == 0xa8000071 && (mode == 0x89890700 || mode == 0x89192000);
    if (scale && !copy && (!mix || mode != 0x89890700)) {
        return false;
    }
#endif
    if (!fill && !copy && !mix && !constant) {
        return false;
    }
    if (!fill && !copy && (r[0xd8 / 4] != r[0x68 / 4] || dp != r[0xdc / 4] ||
                           pos != r[0x34 / 4] || r[0xe0 / 4] != 0x80e4e400)) {
        return false;
    }

    bool clipped = x < (lo >> 16) || y < (lo & 0xffff) ||
                   x + w > (hi >> 16) + 1 || y + h > (hi & 0xffff) + 1;
#ifdef LUMO_SX7A_488
    if (mode == 0x89192000 || (clipped && !scale && mode == 0x89890700)) {
        return sx7a_banner(pool, r, w, h, opacity, mode == 0x89192000, bytes);
    }
#endif
    uint32_t *dest = sx7_2d_target(pool, r[0x68 / 4], dp, pos, w, h);
    if (!dest || clipped) {
        return false;
    }
    if (fill) {
        *bytes = 4ULL * w * h;
        uint32_t color = r[0xe4 / 4];
        for (unsigned row = 0; row < h; row++) {
            for (unsigned col = 0; col < w; col++) {
                dest[row * dp + col] = color;
            }
        }
        return true;
    }
#ifdef LUMO_SX7A_488
    if (scale) {
        return sx7a_scale(pool, r, dest, w, h, opacity, mix, bytes);
    }
#endif
    uint32_t sp = r[0xac / 4];
    const uint32_t *source = NULL;
    if (!constant) {
#ifdef LUMO_SX7A_488
        source = sx7a_image(pool, r, r[0x3c / 4], w, h);
#else
        source = rectangle(pool, r[0xa8 / 4], sp, r[0x3c / 4], w, h);
#endif
        if (!source || (r[0xb0 / 4] & 0xffffff00) != 0x80e4e400 ||
            blit_overlap(source, sp * 4, w * 4, h, dest, dp * 4, w * 4, h)) {
            return false;
        }
    }
    *bytes = (copy || constant ? 8ULL : 12ULL) * w * h;
    for (unsigned row = 0; row < h; row++) {
        if (copy) {
            memcpy(dest + row * dp, source + row * sp, w * 4);
#ifdef LUMO_SX7A_488
        } else if (mode == 0x89890700) {
            sx7a_straight_row(dest + row * dp, source + row * sp, w, opacity);
        } else if (mode == 0x89890400) {
            sx7a_over_row(dest + row * dp, source + row * sp, w);
#endif
        } else {
            for (unsigned col = 0; col < w; col++) {
                unsigned i = row * dp + col;
                uint32_t pixel = constant ? r[0xb4 / 4] : source[row * sp + col];
                dest[i] = over(pixel, dest[i], mode & 1024);
            }
        }
    }
    return true;
}

static inline bool blit(uint8_t *pool, const uint32_t *r)
{
    uint64_t bytes;
    return sx7_blit(pool, r, &bytes);
}

#endif
