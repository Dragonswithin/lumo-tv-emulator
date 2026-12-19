/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Exercise the observed startup drawing operations with synthetic colors.
 * All storage belongs to this test. No vendor pixels or hardware are used. */
#include <assert.h>
#include <stdlib.h>

#define LUMO_SX7B_DRAW 1
#include "../hardware/lumo-2d.h"

#define FIRST (SURFACE_BASE >> 4)
#define SECOND (0x1fce9000u >> 4)
#define BACKUP (SECOND + SX7B_PAGE_BYTES / 16u)
#define TILE (BACKUP + 48u * 40u / 4u)
#define LAST ((1919u << 16) | 1079u)
#define CENTER ((960u << 16) | 540u)
#define SMALL ((39u << 16) | 39u)

static void replay(uint8_t *pool, bool transparent)
{
    const uint32_t background = transparent ? 0 : 0xff040506;
    uint32_t r[64] = {0};
    r[0x24/4] = 0x80000002;
    r[0x2c/4] = 0x5000;
    r[0x40/4] = r[0x64/4] = LAST;
    r[0x6c/4] = 1920;
    r[0x70/4] = 0x80000000;
    r[0x68/4] = FIRST;
    r[0xe4/4] = 0xff010203;
    assert(blit(pool, r));
    r[0x68/4] = SECOND;
    r[0xe4/4] = background;
    assert(blit(pool, r));
    uint32_t *a = (uint32_t *)pool;
    uint32_t *b = (uint32_t *)(pool + SX7B_PAGE_BYTES);
    const unsigned pixels = 1920u * 1080u;
    for (unsigned i = 0; i < pixels; i++) {
        assert(a[i] == 0xff010203 && b[i] == background);
    }
    r[0x24/4] = 0xa0000051;
    r[0x28/4] = 0xcc000000;
    r[0x2c/4] = 0x80800000;
    r[0x68/4] = r[0xd8/4] = FIRST;
    r[0x70/4] = 0x84e4e400;
    r[0xa8/4] = SECOND;
    r[0xac/4] = r[0xdc/4] = 1920;
    r[0xb0/4] = r[0xe0/4] = 0x80e4e400;
    assert(blit(pool, r));
    assert(blit(pool, r));
    assert(memcmp(a, b, SX7B_PAGE_BYTES) == 0);
    r[0x3c/4] = CENTER;
    r[0x40/4] = r[0x64/4] = SMALL;
    r[0x68/4] = r[0xd8/4] = BACKUP;
    r[0x6c/4] = r[0xdc/4] = 48;
    r[0xa8/4] = FIRST;
    assert(blit(pool, r));
    uint32_t *saved = rectangle(pool, BACKUP, 48, 0, 40, 40);
    uint32_t *tile = rectangle(pool, TILE, 48, 0, 40, 40);
    assert(saved && tile);
    for (unsigned row = 0; row < 40; row++) {
        for (unsigned x = 0; x < 48; x++) {
            unsigned i = 48 * row + x;
            assert(saved[i] == (x < 40 ? background : 0));
            /* Use every alpha value on a transparent page. Bright padding must stay outside the image. */
            uint32_t alpha = (40 * row + x) % 256;
            uint32_t source = transparent ? alpha * 0x01010101u : (i == 0 ? 0xffaabbcc : 0);
            tile[i] = x < 40 ? source : 0xffffffff;
        }
    }
    r[0x24/4] = 0xa8000071;
    r[0x2c/4] = 0x89890400;
    r[0x34/4] = r[0x38/4] = r[0x60/4] = CENTER;
    r[0x3c/4] = 0;
    r[0x64/4] = CENTER + SMALL;
    r[0x68/4] = r[0xd8/4] = FIRST;
    r[0x6c/4] = r[0xdc/4] = 1920;
    r[0xa8/4] = TILE;
    r[0xac/4] = 48;
    assert(blit(pool, r));
    r[0x24/4] = 0xa0000051;
    r[0x2c/4] = 0x80800000;
    r[0x3c/4] = CENTER;
    r[0x60/4] = 0;
    r[0x64/4] = LAST;
    r[0x68/4] = r[0xd8/4] = SECOND;
    r[0xa8/4] = FIRST;
    r[0xac/4] = 1920;
    assert(blit(pool, r));
    for (unsigned i = 0; i < pixels; i++) {
        assert(a[i] == b[i]);
        unsigned x = i % 1920, y = i / 1920;
        uint32_t expected = background;
        if (x >= 960 && x < 1000 && y >= 540 && y < 580) {
            unsigned j = (y - 540) * 40 + x - 960;
            if (transparent) {
                expected = (j & 255u) * 0x01010101u;
            } else if (j == 0) {
                expected = 0xffaabbcc;
            }
        }
        assert(a[i] == expected);
    }
    r[0xa8/4] = SECOND;
    assert(!blit(pool, r));
    assert(saved[0] == background);
}

/* Model the full-size work surfaces separately from scanout. The two work pages
 * have unrelated addresses and may sit anywhere within the remaining 2D allocation. */
static void composite(uint8_t *pool)
{
    const uint32_t words = SX7B_PAGE_BYTES / 16;
    const uint32_t back = BACKUP + 2 * words + 1;
    const uint32_t front = (SURFACE_END >> 4) - words;
    const unsigned count = SX7B_PAGE_BYTES / 4;
    uint32_t *dst = rectangle(pool, FIRST, 1920, 0, 1920, 1080);
    uint32_t *src = rectangle(pool, back, 1920, 0, 1920, 1080);
    uint32_t *out = rectangle(pool, front, 1920, 0, 1920, 1080);
    assert(dst && src && out && src + count < out);
    src[-1] = src[count] = out[-1] = 0x71423628;
    uint32_t r[64] = {0};
    r[0x24/4] = 0x80000002;
    r[0x2c/4] = 0x5000;
    r[0x40/4] = r[0x64/4] = LAST;
    r[0x68/4] = front;
    r[0x6c/4] = 1920;
    r[0x70/4] = 0x80000000;
    r[0xe4/4] = 0xff555555;
    assert(blit(pool, r));
    for (unsigned i = 0; i < count; i++) {
        assert(out[i] == 0xff555555);
        src[i] = (i & 255) * 0x01010101u;
        dst[i] = 0xff000000;
    }
    r[0x24/4] = 0xa0000051;
    r[0x28/4] = 0xcc000000;
    r[0x2c/4] = 0x80800000;
    r[0x70/4] = 0x84e4e400;
    r[0xa8/4] = back;
    r[0xac/4] = 1920;
    r[0xb0/4] = 0x80e4e400;
    assert(blit(pool, r));
    assert(memcmp(out, src, SX7B_PAGE_BYTES) == 0);
    r[0x68/4] = back + 1;
    assert(!blit(pool, r));
    r[0x68/4] = front + 1;
    assert(!blit(pool, r));
    r[0x24/4] = 0xa8000071;
    r[0x2c/4] = 0x89890400;
    r[0x68/4] = r[0xd8/4] = FIRST;
    r[0xa8/4] = front;
    r[0xdc/4] = 1920;
    r[0xe0/4] = 0x80e4e400;
    assert(blit(pool, r));
    for (unsigned i = 0; i < count; i++) {
        assert(src[i] == (i & 255) * 0x01010101u && out[i] == src[i]);
        assert(dst[i] == (0xff000000u | ((i & 255) * 0x010101u)));
    }
    assert(src[-1] == 0x71423628 && src[count] == 0x71423628 && out[-1] == 0x71423628);
    assert(!rectangle(pool, back, 1920, 1, 1920, 1080));
    assert(!rectangle(pool, back, 1920, 0, 1919, 1080));
    assert(!rectangle(pool, back, 1920, 0, 1920, 1081));
    assert(!rectangle(pool, back, 1921, 0, 1920, 1080));
    assert(!rectangle(pool, BACKUP - 1, 1920, 0, 1920, 1080));
    assert(!rectangle(pool, front + 1, 1920, 0, 1920, 1080));
}

int main(void)
{
    assert(SURFACE_END == 0x2d4ff000u);
    const size_t count = (SURFACE_END - SURFACE_BASE) / 4;
    uint32_t *guarded = calloc(count + 1025, sizeof(*guarded));
    assert(guarded && SECOND - FIRST == SX7B_PAGE_BYTES / 16);
    guarded[0] = 0x12345678;
    for (unsigned i = 1; i <= 1024; i++) {
        guarded[count + i] = 0x12345678u + i;
    }
    uint8_t *pool = (uint8_t *)(guarded + 1);
    replay(pool, false);
    replay(pool, true);
    composite(pool);
    assert(rectangle(pool, SECOND, 1920, LAST, 1, 1));
    assert(!rectangle(pool, SECOND, 1920, LAST, 2, 1));
    assert(!rectangle(pool, FIRST, 1920, LAST, 1, 2));
    assert(!rectangle(pool, FIRST, 48, 0, 40, 40));
    assert(!rectangle(pool, FIRST + 1, 1920, 0, 1, 1));
    assert(!rectangle(pool, FIRST - 1, 48, 0, 40, 40));
    assert(!rectangle(pool, BACKUP, 48, 1, 40, 40));
    assert(!rectangle(pool, TILE, 40, 0, 40, 40));
    assert(!rectangle(pool, TILE, 48, 0, 39, 40));
    assert(!rectangle(pool, TILE, 48, 0, 40, 41));
    assert(!rectangle(pool, (SURFACE_END >> 4) - 1, 48, 0, 40, 40));
    assert(!rectangle(pool, 0xa670000, 48, 0, 40, 40));
    assert(guarded[0] == 0x12345678);
    for (unsigned i = 1; i <= 1024; i++) {
        assert(guarded[count + i] == 0x12345678u + i);
    }
    free(guarded);
}
