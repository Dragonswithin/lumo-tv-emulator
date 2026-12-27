/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Utgard texture descriptors and two-dimensional sampling. The format
 * numbers and sampler fields follow Mesa Lima's genxml/common.xml. The faces
 * of a cube map and depth images are read by lumo-sampling.h. */
#ifndef LUMO_TEXTURE_H
#define LUMO_TEXTURE_H

#include "lumo-tiles.h"
#include "lumo-vertex.h"

#define SX7_TEXTURE_SIDE 4096u
#define SX7_TEXTURE_PAGES (SX7_TEXTURE_SIDE * SX7_TEXTURE_SIDE / 1024 + 1)
#define SX7_LEVELS 13u
#define SX7_LEVEL_ADDRESSES 11u         /* in one descriptor */
/* A square pyramid uses at most 4/3 of the first level. Allow an extra
 * partial page at each end of every level, including sub-tile images. */
#define SX7_MIP_PAGES (SX7_TEXTURE_PAGES * 4 / 3 + 2 * SX7_LEVELS)

enum {
    SX7_TEX_L8 = 0x09,
    SX7_TEX_A8 = 0x0a,
    SX7_TEX_I8 = 0x0b,
    SX7_TEX_BGR565 = 0x0e,
    SX7_TEX_BGRA5551 = 0x0f,
    SX7_TEX_BGRA4444 = 0x10,
    SX7_TEX_L8A8 = 0x11,
    SX7_TEX_L16 = 0x12,
    SX7_TEX_A16 = 0x13,
    SX7_TEX_I16 = 0x14,
    SX7_TEX_RGBA8888 = 0x16,
    SX7_TEX_RGBX8888 = 0x17,
    SX7_TEX_Z24X8 = 0x2c,             /* depth for a shader, low 24 bits */
    SX7_TEX_Z24S8 = 0x32,             /* unchanged words, for a reload only */
};

typedef struct {
    unsigned width, height, pitch;
    uint32_t address, border;
    uint8_t format, texel_bytes, wrap[2];
    bool unnormalized, min_nearest;
    bool tiled, nearest, reverse, swap, opaque;
    bool mip_linear, cube;            /* a cube has six faces per level */
    uint8_t min_lod, max_lod;
    int16_t lod_bias;
    uint32_t mip[SX7_LEVELS - 1];
} SX7Texture;

typedef struct {
    SX7Texture level[2];
    unsigned page[2], weight;
    /* A register-sourced level or bias varies per fragment. In that
     * case level[0] still describes the base image until the fetch. */
    const unsigned *offsets;
    double implicit_lod;
} SX7Sampler;

static inline unsigned sx7_last_level(const SX7Texture *t)
{
    return (t->max_lod + 15u) >> 4;
}

static bool sx7_texture_descriptor(SX7Memory *mem, uint32_t root, uint32_t address, SX7Texture *tex)
{
    uint32_t d[16];
    if (!gpu_words(mem, root, address, d, 8)) {
        return false;
    }
    *tex = (SX7Texture){0};
    unsigned format = d[0] & 63, layout = (d[6] >> 13) & 3;
    tex->width = sx7_field(d, 86, 13);
    tex->height = sx7_field(d, 99, 13);
    tex->address = sx7_field(d, 222, 26) << 6;
    tex->tiled = layout == 3;
    tex->cube = d[1] & 0x200;
    tex->reverse = d[0] & 64;
    tex->swap = d[0] & 128;
    tex->format = format;
    tex->opaque = format == SX7_TEX_RGBX8888;
    switch (format) {
    case SX7_TEX_L8:
    case SX7_TEX_A8:
    case SX7_TEX_I8:
        tex->texel_bytes = 1;
        break;
    case SX7_TEX_BGR565:
    case SX7_TEX_BGRA5551:
    case SX7_TEX_BGRA4444:
    case SX7_TEX_L8A8:
    case SX7_TEX_L16:
    case SX7_TEX_A16:
    case SX7_TEX_I16:
        tex->texel_bytes = 2;
        break;
    case SX7_TEX_RGBA8888:
    case SX7_TEX_RGBX8888:
    case SX7_TEX_Z24S8:
    case SX7_TEX_Z24X8:
        tex->texel_bytes = 4;
        break;
    default:
        return false;
    }
    /* Only 2D UNORM sampling and cubes. Reject volumes, signed formats and
     * anisotropic requests before interpreting any level addresses. */
    if ((tex->reverse && tex->texel_bytes < 4 && format != SX7_TEX_BGRA4444) ||
        ((tex->reverse || tex->swap) && format == SX7_TEX_Z24X8) || (tex->cube && (!tex->tiled || tex->width != tex->height)) ||
        (d[0] & 0x700) || (d[1] & 0x800) || (d[2] & 0xe0) ||
        sx7_field(d, 112, 13) > 1) {
        return false;
    }
    tex->unnormalized = d[1] & 128;
    tex->min_lod = (d[1] >> 12) & 255;
    tex->max_lod = (d[1] >> 20) & 255;
    tex->lod_bias = (int)(sx7_field(d, 60, 9) ^ 256u) - 256;
    tex->mip_linear = (d[2] & 0x600) == 0x600;
    unsigned last = sx7_last_level(tex);
    if (tex->min_lod > tex->max_lod || last >= SX7_LEVELS ||
        (last && (tex->unnormalized || ((d[2] & 0x600) && !tex->mip_linear) ||
                  !((tex->width | tex->height) >> last)))) {
        return false;
    }
    if (last) {
        /* The first eight bits of mip 1 share the last word of mip 0.
         * A single-level descriptor need not map the extra words. */
        unsigned stored = last < SX7_LEVEL_ADDRESSES ? last : SX7_LEVEL_ADDRESSES - 1;
        unsigned words = (248 + stored * 26 + 31) / 32;
        if (!gpu_words(mem, root, (uint64_t)address + 32, d + 8, words - 8)) {
            return false;
        }
        for (unsigned i = 0; i < stored; ++i) {
            tex->mip[i] = sx7_field(d, 248 + i * 26, 26) << 6;
            if (!tex->mip[i]) {
                return false;
            }
        }
        /* The stock driver puts mips 11 and 12 right behind mip 10. Each
         * takes 1 KiB in every format. */
        for (unsigned i = stored; i < last; ++i) {
            tex->mip[i] = tex->mip[i - 1] + 1024;
        }
    }
    tex->nearest = d[2] & 4096;
    tex->min_nearest = d[2] & 2048;
    tex->wrap[0] = (d[2] >> 13) & 7;
    tex->wrap[1] = (d[2] >> 16) & 7;
    tex->border = 0;
    for (unsigned i = 0; i < 4; ++i) {
        unsigned c = (sx7_field(d, 125 + 16 * i, 16) + 128) / 257;
        tex->border |= c << (i == 3 ? 24 : (2 - i) * 8);
    }
    tex->pitch = tex->tiled ? (tex->width + 15) & ~15u : tex->width;
    if (d[2] & 256) {
        unsigned bytes = (d[0] >> 16) & 32767;
        if (bytes % tex->texel_bytes) {
            return false;
        }
        tex->pitch = bytes / tex->texel_bytes;
    }
    return (!layout || layout == 3) && tex->address &&
           tex->width && tex->height && tex->width <= tex->pitch && tex->pitch <= SX7_TEXTURE_SIDE &&
           tex->height <= SX7_TEXTURE_SIDE && (!tex->tiled || !(tex->pitch & 15));
}

static bool sx7_texture(SX7Memory *mem, uint32_t root, uint32_t table, SX7Texture *tex)
{
    uint32_t address;
    return virtual_word(mem, root, table, &address) && sx7_texture_descriptor(mem, root, address, tex);
}

/* Return the number of translated pages, zero on failure. */
static unsigned sx7_map_level(SX7Memory *mem, const SX7Texture *t, uint32_t root,
                              uint32_t *mapping, unsigned capacity)
{
    if (!t->width || !t->height || t->width > t->pitch || t->pitch > SX7_TEXTURE_SIDE ||
        t->height > SX7_TEXTURE_SIDE || (t->tiled && (t->pitch & 15)) ||
        (t->address & (t->texel_bytes - 1u)) ||
        (t->texel_bytes != 1 && t->texel_bytes != 2 && t->texel_bytes != 4)) {
        return 0;
    }
    unsigned h = t->tiled || t->cube ? (t->height + 15) & ~15u : t->height;
    h *= t->cube ? 6 : 1;
    uint64_t end = (uint64_t)t->address + (uint64_t)h * t->pitch * t->texel_bytes;
    uint32_t start = t->address & ~4095u;
    if (end > (1ULL << 32) || end - start > 4096ULL * SX7_TEXTURE_PAGES) {
        return 0;
    }
    unsigned pages = (end - start + 4095) / 4096;
    if (pages > capacity) {
        return 0;
    }
    for (unsigned i = 0; i < pages; i++) {
        if (!virtual_page(mem, root, start + 4096 * i, 3, &mapping[i])) {
            return 0;
        }
    }
    return pages;
}

static inline unsigned sx7_map_texture(SX7Memory *mem, const SX7Texture *t, uint32_t root,
                                       uint32_t *mapping)
{
    return sx7_map_level(mem, t, root, mapping, SX7_TEXTURE_PAGES);
}

/* Lima's 2D allocation rounds level strides to 16 texels. Level zero
 * can instead use the explicit byte stride supplied by the descriptor. */
static inline void sx7_mip_view(const SX7Texture *t, unsigned index, SX7Texture *view)
{
    *view = *t;
    if (index) {
        view->address = t->mip[index - 1];
        view->width = (t->width >> index) ? t->width >> index : 1;
        view->height = (t->height >> index) ? t->height >> index : 1;
        view->pitch = (view->width + 15) & ~15u;
    }
}

static unsigned sx7_map_mips(SX7Memory *mem, const SX7Texture *t, uint32_t root,
                             uint32_t *mapping, unsigned offsets[SX7_LEVELS])
{
    unsigned last = sx7_last_level(t);
    if (last >= SX7_LEVELS) {
        return 0;
    }
    offsets[0] = 0;
    unsigned total = sx7_map_texture(mem, t, root, mapping);
    for (unsigned i = 1; total && i <= last; ++i) {
        SX7Texture image;
        sx7_mip_view(t, i, &image);
        offsets[i] = total;
        unsigned pages = sx7_map_level(mem, &image, root, mapping + total, SX7_MIP_PAGES - total);
        if (!pages) {
            return 0;
        }
        total += pages;
    }
    return total;
}

/* Apply descriptor bias once, after any shader override, then clamp
 * against the 4.4 bounds. A constant coordinate has lambda = -infinity. */
static bool sx7_select_level(const SX7Texture *t, double level, const unsigned *offsets,
                             SX7Sampler *out)
{
    if (isnan(level) || t->min_lod > t->max_lod || sx7_last_level(t) >= SX7_LEVELS ||
        (t->max_lod && !offsets)) {
        return false;
    }
    double lambda = level + t->lod_bias / 16.0;
    if (!t->max_lod) {
        out->level[0] = *t;
        out->page[0] = out->weight = 0;
        out->level[0].nearest = lambda > 0 ? t->min_nearest : t->nearest;
        return true;
    }
    lambda = fmax(t->min_lod / 16.0, fmin(t->max_lod / 16.0, lambda));
    unsigned index = (unsigned)(lambda + (t->mip_linear ? 0.0 : 0.5));
    unsigned weight = t->mip_linear ? (unsigned)((lambda - index) * 256 + 0.5) : 0;
    if (weight == 256) {
        index++;
        weight = 0;
    }
    out->weight = weight;
    for (unsigned i = 0; i <= (weight != 0); ++i) {
        sx7_mip_view(t, index + i, &out->level[i]);
        out->level[i].nearest = lambda > 0 ? t->min_nearest : t->nearest;
        out->page[i] = offsets[index + i];
    }
    return true;
}

/* Shaders can compute a coordinate or a level of detail that is infinite or
 * not a number. The sampler needs a number that can still be scaled by the
 * size of an image. Zero for the latter is an assumption, not measured. */
static inline double sx7_finite(double value)
{
    return value > -1e30 ? value < 1e30 ? value : 1e30 : value <= -1e30 ? -1e30 : 0;
}

static inline double sx7_implicit_lod(double footprint2)
{
    return footprint2 > 0 ? 0.5 * log2(footprint2) : -INFINITY;
}

static bool sx7_select_lod(const SX7Texture *t, double footprint2, const unsigned *offsets,
                           SX7Sampler *out)
{
    if (!isfinite(footprint2) || footprint2 < 0) {
        return false;
    }
    /* Without mipmaps or bias only the sign matters for min vs mag. */
    double level = !t->max_lod && !t->lod_bias ? footprint2 - 1 : sx7_implicit_lod(footprint2);
    return sx7_select_level(t, level, offsets, out);
}

/* Expand normalized components before filtering. Luminance affects only
 * RGB. Intensity also supplies alpha. Byte addressing stays little-endian. */
static inline uint32_t sx7_unpack(unsigned format, uint32_t p)
{
    switch (format) {
    case SX7_TEX_L8: return 0xff000000 | (p & 255) * 0x010101;
    case SX7_TEX_A8: return p << 24;
    case SX7_TEX_I8: return (p & 255) * 0x01010101;
    case SX7_TEX_L8A8: return ((p & 0xff00) << 16) | (p & 255) * 0x010101;
    case SX7_TEX_L16: return 0xff000000 | (((p & 65535) + 128) / 257) * 0x010101;
    case SX7_TEX_A16: return (((p & 65535) + 128) / 257) << 24;
    case SX7_TEX_I16: return (((p & 65535) + 128) / 257) * 0x01010101;
    case SX7_TEX_BGR565:
    case SX7_TEX_BGRA5551: {
        bool rgb = format == SX7_TEX_BGR565;
        unsigned max_g = rgb ? 63 : 31;
        unsigned b = ((p & 31) * 255 + 15) / 31;
        unsigned g = (((p >> 5) & max_g) * 255 + max_g / 2) / max_g;
        unsigned r = (((p >> (rgb ? 11 : 10)) & 31) * 255 + 15) / 31;
        return ((rgb || (p & 0x8000)) ? 0xff000000 : 0) | (r << 16) | (g << 8) | b;
    }
    case SX7_TEX_BGRA4444: {
        uint32_t lanes = ((p & 0xf000) << 12) | ((p & 0x0f00) << 8) |
                         ((p & 0x00f0) << 4) | (p & 0x000f);
        return lanes * 17u;
    }
    default: return p;
    }
}

/* Precompute the column at row zero. Within a tile, XOR with the
 * row's first texel to get the element offset on that row. */
static inline unsigned sx7_column(const SX7Texture *t, unsigned col)
{
    return t->tiled ? (col >> 4) * 256 + sx7_texel(col, 0) : col;
}

/* The bytes of one texel in the low bits of a word, with others above them. */
static inline bool sx7_texel_word(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                                  unsigned x, unsigned y, uint32_t *word)
{
    unsigned index = t->tiled ? ((y >> 4) * (t->pitch >> 4) + (x >> 4)) * 256 + sx7_texel(x, y)
                              : t->pitch * y + x;
    unsigned at = (t->address & 4095) + index * t->texel_bytes;
    if (x >= t->width || y >= t->height ||
        !mem->word(mem->opaque, mapping[at >> 12] + (at & 4092), word)) {
        return false;
    }
    *word >>= 8 * (at & 3);
    return true;
}

static bool sx7_fetch(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                      unsigned x, unsigned y, uint32_t *color)
{
    if (!sx7_texel_word(mem, t, mapping, x, y, color)) {
        return false;
    }
    if (t->texel_bytes != 4) {
        *color = sx7_unpack(t->format, *color);
    }
    /* The two component order flags are independent. GL's packed RGBA
     * uploads put alpha in the low nibble and request both operations. */
    if (t->reverse) {
        *color = __builtin_bswap32(*color);
    }
    if (t->swap) {
        *color = sx7_swap_rb(*color);
    }
    if (t->opaque) {
        *color |= 0xff000000;
    }
    return true;
}

static uint32_t sx7_mix(uint32_t a, uint32_t b, unsigned weight)
{
    uint32_t mask = 0x00ff00ff;
    unsigned inv = 256 - weight;
    uint32_t rb = ((a & mask) * inv + (b & mask) * weight + 0x00800080) >> 8;
    uint32_t ag = ((a >> 8 & mask) * inv + (b >> 8 & mask) * weight + 0x00800080);
    return (rb & mask) | (ag & ~mask);
}

/* Store a pair of integer sample positions per axis. A negative
 * coordinate is the border color and never an address in guest RAM. */
typedef struct {
    int16_t lo, hi;
    uint16_t weight;
} SX7Axis;

enum {
    SX7_REPEAT = 0, SX7_EDGE = 1, SX7_CLAMP = 2, SX7_BORDER = 3, SX7_MIRROR = 4
};

static inline int sx7_wrap(int p, int n, unsigned mode)
{
    if (p >= 0 && p < n) {
        return p;
    }
    switch (mode) {
    case SX7_REPEAT: return p < 0 ? n - 1 : 0;
    case SX7_EDGE: return p < 0 ? 0 : n - 1;
    default: return -1;
    }
}

static inline SX7Axis sx7_axis(float value, unsigned n, unsigned mode, bool nearest)
{
    /* Value is in texels, measured from the outside edge. Mirrored
     * repeat folds each second period onto the first and clamps the
     * filter footprint at the fold. Mirror-clamp reflects only once. */
    if (mode == SX7_MIRROR) {
        value = fmodf(fabsf(value), 2 * n);
        if (value > n) {
            value = 2 * n - value;
        }
        mode = SX7_EDGE;
    } else if (mode & SX7_MIRROR) {
        value = fabsf(value);
        mode &= 3;
    }
    if (mode == SX7_REPEAT) {
        if (value < 0 || value >= n) {
            value = fmodf(value, n);
            value = value < 0 ? value + n : value;
        }
    } else if (mode == SX7_BORDER) {
        value = sx7_clampf(value, -1, n + 1);
    } else {
        value = sx7_clampf(value, 0, n);
        if (nearest) {
            mode = SX7_EDGE;
        }
    }
    float center = nearest ? value : value - 0.5f;
    int i = (int)floorf(center);
    unsigned weight = nearest ? 0 : (unsigned)((center - i) * 256 + 0.5f);
    int lo = sx7_wrap(i, n, mode);
    int hi = weight ? sx7_wrap(i + 1, n, mode) : lo;
    if (weight == 256 || hi == lo) {
        lo = hi;
        weight = 0;
    }
    return (SX7Axis){lo, hi, weight};
}

static inline bool sx7_tap(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                            int x, int y, uint32_t *color)
{
    if (x < 0 || y < 0) {
        *color = t->border;
        return true;
    }
    return sx7_fetch(mem, t, mapping, x, y, color);
}

static inline bool sx7_filter(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                               SX7Axis x, SX7Axis y, uint32_t *color)
{
    uint32_t b, c, d;
    if (!sx7_tap(mem, t, mapping, x.lo, y.lo, color)) {
        return false;
    }
    if (x.weight) {
        if (!sx7_tap(mem, t, mapping, x.hi, y.lo, &b)) {
            return false;
        }
        *color = sx7_mix(*color, b, x.weight);
    }
    if (y.weight) {
        if (!sx7_tap(mem, t, mapping, x.lo, y.hi, &c)) {
            return false;
        }
        if (x.weight) {
            if (!sx7_tap(mem, t, mapping, x.hi, y.hi, &d)) {
                return false;
            }
            c = sx7_mix(c, d, x.weight);
        }
        *color = sx7_mix(*color, c, y.weight);
    }
    return true;
}

static bool sx7_sample(SX7Memory *mem, const SX7Texture *t, const uint32_t *mapping,
                       float u, float v, uint32_t *color)
{
    if (!t->unnormalized) {
        u *= t->width;
        v *= t->height;
    }
    if (!isfinite(u) || !isfinite(v)) {
        return false;
    }
    SX7Axis x = sx7_axis(u, t->width, t->wrap[0], t->nearest);
    SX7Axis y = sx7_axis(v, t->height, t->wrap[1], t->nearest);
    return sx7_filter(mem, t, mapping, x, y, color);
}

static inline bool sx7_sample_lod(SX7Memory *mem, const SX7Sampler *s, const uint32_t *mapping,
                                  float u, float v, uint32_t *color)
{
    if (!sx7_sample(mem, &s->level[0], mapping + s->page[0], u, v, color)) {
        return false;
    }
    if (s->weight) {
        uint32_t next;
        if (!sx7_sample(mem, &s->level[1], mapping + s->page[1], u, v, &next)) {
            return false;
        }
        *color = sx7_mix(*color, next, s->weight);
    }
    return true;
}
#endif
