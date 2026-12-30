/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include "../hardware/lumo-readback.h"

static _Alignas(8) uint8_t video[1 << 20];

int main(void)
{
    assert(!readback_attach(video));
    ((Readback *)(video + READBACK_PAGE))->magic = READBACK_MAGIC;
    Readback *r = readback_attach(video);
    ReadbackLookup cache = {0};
    readback_show(r, 0, 1, 0x1000, 32, 16);
    readback_show(r, 1, 1, 0x1800, 32, 16);
    /* A gap and two pictures in a single page. */
    readback_load(r, &cache, 0, 0, 0x1400, 4);
    readback_load(r, &cache, 0, 0, 0x17fe, 4);
    readback_load(r, &cache, 0, 0, 0x12fe, 8);
    readback_load(r, &cache, 1, 1, 0x1200, 32);
    readback_load(r, &cache, 3, 2, 0x1200, 32);
    readback_load(r, &cache, 2, 3, 0x1800, 64);
    readback_load(r, &cache, 0, 4, 0x1300, 16);
    ReadbackPicture *p = r->frames;
    assert((uint32_t)p[0].bytes[0][0] == 2 && (uint32_t)p[1].bytes[0][0] == 2);
    assert((uint32_t)p[0].bytes[1][1] == 32 && (uint32_t)p[0].bytes[3][2] == 32);
    assert((uint32_t)p[1].bytes[2][3] == 64 && !(uint32_t)p[0].bytes[0][4]);
    readback_release(r, 1, 1, 0x1000);
    assert(p[0].live && p[1].live);
    readback_release(r, 1, 1, 0x1800);
    readback_load(r, &cache, 2, 3, 0x1800, 64);
    assert((uint32_t)p[1].bytes[2][3] == 64 && !p[1].live);
    for (unsigned i = 0; i < READBACK_COUNT; ++i) {
        readback_show(r, 1, 1, 0x1800, 32, 16);
    }
    assert(r->overwritten == 2 && !r->dropped);
    assert(p[0].live == 1 && p[2].live == r->serial);
    readback_load(r, &cache, 0, 4, 0x1800, 16);
    assert((uint32_t)p[2].bytes[0][4] == 16);
    readback_release(r, 0, UINT32_MAX, 0);
    assert(!p[0].live && p[2].live);
    return 0;
}
