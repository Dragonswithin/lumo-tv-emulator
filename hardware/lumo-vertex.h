/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Interpreter for the straight-line Mali-400 vertex programs of the SX7A's
 * compositor and apps. The instruction layout follows Mesa Lima's
 * ir/gp/codegen.h. Inputs are decoded GPU attributes and constants. No ARM
 * code runs here.
 *
 * Arithmetic follows IEEE single precision. A result may be infinite or not
 * a number, because an app's own data can contain such values and the
 * hardware does not check them. The rasterizers decide what they mean:
 * lumo-draw.h leaves out a triangle with such a corner. The interpreter
 * refuses a program with an unknown field, a branch, an address out of range
 * or a constant that neither the job nor the program itself has written. */
#ifndef LUMO_VERTEX_H
#define LUMO_VERTEX_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    float c[4];
} SX7Vec;

#define SX7_VS_LIMIT 128u
#define SX7_GP_UNIFORMS 256u

typedef struct {
    uint32_t code[SX7_VS_LIMIT][4];
    SX7Vec uniforms[SX7_GP_UNIFORMS];
    unsigned length, rows;
} SX7VertexProgram;

/* Little-endian fields in an array of decoded command words. */
static inline unsigned sx7_field(const uint32_t *words, unsigned start, unsigned size)
{
    unsigned i = start / 32, shift = start & 31;
    uint32_t value = words[i] >> shift;
    if (shift + size > 32) {
        value |= words[i + 1] << (32 - shift);
    }
    return value & (UINT32_MAX >> (32 - size));
}

static inline float sx7_float(uint32_t bits)
{
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

static float sx7_half(uint16_t bits)
{
    unsigned sign = (bits & 0x8000u) << 16;
    int e = (bits >> 10) & 31;
    unsigned f = bits & 1023;
    if (e == 31) {
        return sx7_float(sign | 0x7f800000 | (f << 13));
    }
    if (!e) {
        return (sign ? -1.0f : 1.0f) * (float)f * 0x1p-24f;
    }
    return sx7_float(sign | ((e + 112u) << 23) | (f << 13));
}

/* A value that is not a number yields the lower bound, so the result can
 * always become an integer. The pixel processor's minimum and maximum, which
 * keep the numeric operand, give the same. */
static float sx7_clampf(float x, float lo, float hi)
{
    return x > lo ? x < hi ? x : hi : lo;
}

/* One bit for each operand selector that a unit of the bundle reads.
 * Selector 21 turns a unit off. The pass unit's clamp takes its bounds from
 * the first two components of the constant row, selectors 12 and 13. */
static uint32_t sx7_vertex_operands(const uint32_t *code)
{
    static const uint8_t pairs[4] = {0, 10, 22, 32};    /* multipliers, adders */
    unsigned pass = sx7_field(code, 111, 5);
    uint32_t used = 1u << pass | 1u << sx7_field(code, 106, 5);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned a = sx7_field(code, pairs[i], 5);
        if (a != 21) {
            used |= 1u << a | 1u << sx7_field(code, pairs[i] + 5, 5);
        }
    }
    return pass != 21 && sx7_field(code, 103, 3) == 6 ? used | 3u << 12 : used;
}

/* The two multipliers, two accumulators, pass and complex units read the
 * previous cycles' results in parallel. Commit register stores only after
 * evaluating the entire bundle, including both address register reads. */
static bool sx7_vertex(const SX7VertexProgram *shader, const SX7Vec *attributes, SX7Vec *varyings)
{
    SX7Vec regs[16] = {0};
    SX7Vec local[SX7_GP_UNIFORMS];
    uint8_t written[SX7_GP_UNIFORMS] = {0};
    int offset[3] = {0};
    unsigned store = SX7_GP_UNIFORMS;
    float s[32] = {0};
    if (!shader->length || shader->length > SX7_VS_LIMIT || shader->rows > SX7_GP_UNIFORMS) {
        return false;
    }
    for (unsigned pc = 0; pc < shader->length; pc++) {
        const uint32_t *code = shader->code[pc];
        if (sx7_field(code, 69, 1)) { /* branch */
            return false;
        }
        int row = sx7_field(code, 46, 9);
        unsigned relative = sx7_field(code, 55, 3);
        if (relative >= 1 && relative <= 3) {
            row += offset[relative - 1];
        }
        const SX7Vec *bank = sx7_field(code, 62, 1) ? attributes : regs;
        memcpy(s, bank[sx7_field(code, 58, 4)].c, sizeof(SX7Vec));
        memcpy(s + 4, regs[sx7_field(code, 63, 4)].c, sizeof(SX7Vec));
        uint32_t missing = 0;
        for (unsigned n = 0; n < 4; n++) {
            if ((unsigned)row < SX7_GP_UNIFORMS && (written[row] & (1u << n))) {
                s[12 + n] = local[row].c[n];
            } else if ((unsigned)row < shader->rows) {
                s[12 + n] = shader->uniforms[row].c[n];
            } else {
                missing |= 1u << (12 + n);
            }
        }
        if (missing && (missing & sx7_vertex_operands(code))) {
            return false;
        }

        float result[8] = {0};
        unsigned acc = sx7_field(code, 83, 3), mul = sx7_field(code, 100, 3);
        for (unsigned lane = 0; lane < 2; lane++) {
            unsigned a = sx7_field(code, 22 + lane * 10, 5);
            unsigned b = sx7_field(code, 27 + lane * 10, 5);
            if (a != 21) {
                float x = s[a], y = b == 22 ? 0.0f : s[b];
                if (sx7_field(code, 42 + 2 * lane, 1)) {
                    x = -x;
                }
                if (sx7_field(code, 43 + 2 * lane, 1)) {
                    y = -y;
                }
                switch (acc) {
                case 0: result[lane] = x + y; break;
                case 1: result[lane] = floorf(x); break;
                case 2: result[lane] = (x > 0) - (x < 0); break;
                case 4: result[lane] = x >= y; break;
                case 5: result[lane] = x < y; break;
                case 6: result[lane] = x < y ? x : y; break;
                case 7: result[lane] = x > y ? x : y; break;
                default: return false;
                }
            }
            a = sx7_field(code, 10 * lane, 5);
            b = sx7_field(code, 10 * lane + 5, 5);
            if (a != 21) {
                float product = s[a] * (b == 22 ? 1.0f : s[b]);
                result[2 + lane] = sx7_field(code, 20 + lane, 1) ? -product : product;
            }
        }
        switch (mul) {
        case 0: break;
        case 1:
            /* Use the full precision result of the preceding reciprocal
             * instead of approximating its hardware refinement steps. */
            result[2] = result[3] = s[22];
            break;
        case 3: result[2] = s[sx7_field(code, 0, 5)]; break;
        case 4:
            result[2] = s[sx7_field(code, 5, 5)] != 0.0f
                      ? s[sx7_field(code, 0, 5)] : s[sx7_field(code, 10, 5)];
            break;
        default: return false;
        }
        unsigned pass = sx7_field(code, 111, 5);
        if (pass != 21) {
            switch (sx7_field(code, 103, 3)) {
            case 2: result[4] = s[pass]; break;
            case 6: result[4] = sx7_clampf(s[pass], s[12], s[13]); break;
            default: return false;
            }
        }
        unsigned arg = sx7_field(code, 106, 5), op = sx7_field(code, 86, 4);
        if (arg != 21) {
            float x = s[arg];
            switch (op) {
            case 5: result[6] = 1.0f / x; break;
            case 9: result[6] = x; break;
            case 12:
                if (!(x >= 0 && x < SX7_GP_UNIFORMS)) {
                    return false;
                }
                store = (unsigned)x;
                result[6] = x;
                break;
            case 13: case 14: case 15:
                if (!(x >= -512 && x <= 512)) {
                    return false;
                }
                offset[op - 13] = (int)x;
                result[6] = x;
                break;
            default: return false;
            }
        }
        for (unsigned i = 0; i < 4; i++) {
            unsigned unit = sx7_field(code, 71 + 3 * i, 3);
            if (unit == 7) {
                continue;
            }
            if (unit == 5) {
                return false;
            }
            if (sx7_field(code, 67 + i / 2, 1)) {
                if (store >= SX7_GP_UNIFORMS) {
                    return false;
                }
                local[store].c[i] = result[unit];
                written[store] |= 1u << i;
                continue;
            }
            unsigned at = 90 + 5 * (i / 2);
            SX7Vec *dest = sx7_field(code, at + 4, 1) ? varyings : regs;
            dest[sx7_field(code, at, 4)].c[i] = result[unit];
        }
        memcpy(s + 28, s, sizeof(SX7Vec));
        memcpy(s + 24, s + 16, sizeof(SX7Vec));
        s[23] = s[20];
        memcpy(s + 16, result, 5 * sizeof(float));
        s[22] = result[6];
    }
    return true;
}
#endif
