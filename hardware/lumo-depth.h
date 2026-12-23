/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Single-sample Mali-400 Z24/S8. Layout and operations follow the
 * Render State and Stencil fields in Mesa Lima's genxml/common.xml. The
 * draw that reloads a saved depth image follows its lima_job.c. */
#ifndef LUMO_DEPTH_H
#define LUMO_DEPTH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t compare, fail, zfail, pass, ref, mask, write;
} SX7Stencil;

typedef struct {
    SX7Stencil face[2];
    uint8_t compare;
    bool write, front_ccw, active;
    bool reload, reload_stencil;      /* the shader returns saved Z24/S8 */
    uint32_t nearest, farthest;       /* window depth outside is clipped */
} SX7Depth;

static bool sx7_depth_state(const uint32_t *state, SX7Depth *depth)
{
    /* Bit 10 makes the shader return a packed Z24/S8 word in place of a
     * color. Bit 11 takes the depth from it and bit 12 the stencil
     * reference. Other shader-written depth and polygon offsets are not
     * modeled. The driver sets a clip disable bit for a side it need not
     * test, and the range applies only to the other sides. */
    unsigned output = (state[3] >> 10) & 7;
    if ((state[3] & ~0x1c3fu) || (output && (!(output & 1) || output == 1))) {
        return false;
    }
    depth->reload = output;
    depth->reload_stencil = output & 4;
    unsigned nearest = state[4] & 0xffff, farthest = state[4] >> 16;
    depth->nearest = state[3] & 0x10 ? 0 : (nearest << 8) | (nearest >> 8);
    depth->farthest = state[3] & 0x20 ? 0xffffff : (farthest << 8) | (farthest >> 8);
    depth->compare = (state[3] >> 1) & 7;
    depth->write = state[3] & 1;
    depth->front_ccw = state[14] & (1u << 12);
    depth->active = depth->write || depth->compare != 7 || depth->nearest || depth->farthest != 0xffffff;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t bits = state[5 + i];
        depth->face[i] = (SX7Stencil){
            .compare = bits & 7, .fail = (bits >> 3) & 7, .zfail = (bits >> 6) & 7,
            .pass = (bits >> 9) & 7, .ref = (bits >> 16) & 255, .mask = bits >> 24,
            .write = (state[7] >> (8 * i)) & 255,
        };
        depth->active |= (bits & 0xfff) != 7;
    }
    return true;
}

/* Each compare function is a mask of less, equal and greater outcomes. */
static inline bool sx7_compare(unsigned func, unsigned a, unsigned b)
{
    return (func & (a < b ? 1 : a == b ? 2 : 4)) != 0;
}

static inline uint8_t sx7_stencil(unsigned op, uint8_t ref, uint8_t old)
{
    switch (op) {
    case 1: return ref;
    case 2: return 0;
    case 3: return ~old;
    case 4: return old + 1;
    case 5: return old - 1;
    case 6: return old < 255 ? old + 1 : 255;
    case 7: return old ? old - 1 : 0;
    default: return old;
    }
}

/* Test after fragment discard and alpha test. Failed tests can still
 * update stencil. Only a passing fragment can change depth and color. */
static inline bool sx7_depth_test(const SX7Depth *depth, bool ccw, uint32_t z, uint32_t *stored)
{
    if (z < depth->nearest || z > depth->farthest) {
        return false;
    }
    const SX7Stencil *s = &depth->face[depth->front_ccw != ccw];
    unsigned old = *stored >> 24;
    uint32_t prior = *stored & 0xffffff;
    bool match = sx7_compare(s->compare, s->ref & s->mask, old & s->mask);
    bool pass = match && sx7_compare(depth->compare, z, prior);
    unsigned op = !match ? s->fail : pass ? s->pass : s->zfail;
    unsigned value = sx7_stencil(op, s->ref, old);
    uint32_t stencil = (old & ~s->write) | (value & s->write);
    *stored = (stencil << 24) | (pass && depth->write ? z : prior);
    return pass;
}

/* The same test with depth and stencil from a saved word. A draw that
 * reloads only the stencil has its depth write off. */
static inline bool sx7_depth_reload(const SX7Depth *depth, bool ccw, uint32_t word, uint32_t *stored)
{
    SX7Depth saved = *depth;
    if (depth->reload_stencil) {
        saved.face[0].ref = saved.face[1].ref = word >> 24;
    }
    return sx7_depth_test(&saved, ccw, word & 0xffffff, stored);
}

#endif
