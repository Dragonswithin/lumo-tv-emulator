/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Synthetic Utgard pixel programs for the decoder and interpreter
 * (hardware/lumo-pixel-decode.h, hardware/lumo-pixel.h) and their
 * rasterizer (hardware/lumo-general.h).
 * sx7a_bundles.h writes each program into a paged test RAM.
 * Programs that both evaluators accept must agree bit for bit. No
 * vendor shader, firmware or GPU is involved. */
#include "sx7a_bundles.h"

/* Random straight-line and forward-branching programs that the expression
 * decoder accepts must produce identical colors in the interpreter. */
static void agreement(void)
{
    static const uint8_t mul_ops[] = {0, 16, 17, 31}, add_ops[] = {0, 4, 12, 13, 14, 15, 31};
    unsigned compared = 0, branched = 0;
    float uniform[SX7_PP_ROWS * 4];
    srand(488);
    for (unsigned i = 0; i < SX7_PP_ROWS * 4; ++i) {
        uniform[i] = (rand() % 64 - 32) / 8.0f;
    }
    input = (SX7PixelInput){ .uniform = uniform, .uniforms = SX7_PP_ROWS * 4 };
    for (unsigned round = 0; round < 2000; ++round) {
        begin();
        varying(0, 0, 2, 0, 1, XYZW);
        end(false);
        varying(0, 0, 2, 1, 2, XYZW);
        load(0, 2, 1);
        vector(false, 31, 1, SAME, 0, 0, 0, XYZW);
        end(false);
        /* A narrow load to any components, over a defined register. */
        unsigned align = rand() % 2;
        vector(false, 31, 2, 0x1b, 0, 0, 3, XYZW);
        end(false);
        varying(0, 0, align, align ? 4 : 8 + rand() % 4, 3, 1 + rand() % 15);
        end(false);
        bool forward = rand() & 1;
        if (forward) {
            branch(1 + rand() % 6, rand() % 8, rand() % 8, 4 + 4 + 4);
            end(false);
            assert(previous + 4 == length);
        }
        for (unsigned i = 0; i < 3; ++i) {
            unsigned op = mul_ops[rand() % 4], acc = add_ops[rand() % 7];
            unsigned start = length;
            if (forward && i < 2) {
                /* Two four-word bundles for the branch to skip. */
                unsigned at = vector(rand() & 1, 14 + (rand() & 1), rand() % 4, rand() & 255, rand() % 4,
                                     rand() & 255, rand() % 4, 1 + rand() % 15);
                set(now.words, at + 38, 5, now.pipes & (1u << PIPE_VEC_MUL) ? op : acc);
                if (now.pipes & (1u << PIPE_VEC_MUL)) {
                    at = scalar(false, mul_ops[rand() % 4], rand() % 16, rand() % 16, rand() % 16);
                } else {
                    at = scalar(true, add_ops[rand() % 7], rand() % 16, rand() % 16, rand() % 16);
                }
                end(false);
                assert(length - start == 4);
                continue;
            }
            load(0, rand() % 3, rand() % 4);
            unsigned at = vector(false, op, rand() % 4, rand() & 255, rand() % 4, rand() & 255,
                                 rand() % 4, rand() % 16);
            set(now.words, at + 12, 2, rand() & 3);
            set(now.words, at + 36, 2, rand() % 3);
            at = scalar(false, mul_ops[rand() % 4], rand() % 16, rand() % 16, rand() % 16);
            set(now.words, at + 6, 2, rand() & 3);
            at = vector(true, acc, rand() % 4, rand() & 255, 12, rand() & 255, rand() % 4, 1 + rand() % 15);
            set(now.words, at + 43, 1, rand() & 1);
            set(now.words, at + 36, 2, rand() % 3);
            at = scalar(true, add_ops[rand() % 7], rand() % 16, rand() % 16, rand() % 16);
            set(now.words, at + 30, 1, rand() & 1);
            special(rand() & 1, rand() % 16, rand() % 16);
            constant(0, 0.5f, -2, 3, 0.25f);
            end(i == 2);
        }
        for (unsigned k = 0; k < 12; ++k) {
            quad(k, (rand() % 64 - 32) / 16.0f, rand() % 5, (rand() % 9) / 4.0f, -(rand() % 3));
        }
        SX7FragmentProgram fast;
        if (!sx7_pp_decode(&mem, ROOT, CODE | (ram[CODE / 4] & 31), 0, &fast)) {
            continue;
        }
        assert(decode());
        assert(run(15) && kept == 15);
        for (unsigned i = 0; i < 4; ++i) {
            SX7Vec v[3];
            float want[4];
            for (unsigned k = 0; k < 12; ++k) {
                v[k / 4].c[k % 4] = input.varying[k / 4][k % 4][i];
            }
            if (!sx7_pp_eval(&mem, &fast, v, uniform, NULL, NULL, want)) {
                continue;
            }
            for (unsigned k = 0; k < 4; ++k) {
                /* The interpreter clears NaN when it returns the color.
                 * The expression evaluator waits until byte conversion. */
                float raw = machine.reg[program.output][k][i];
                if (isnan(want[k])) {
                    assert(isnan(raw) && color[k][i] == 0 && sx7_unorm(want[k]) == 0);
                } else {
                    assert(raw == want[k] && color[k][i] == want[k]);
                    assert(signbit(raw) == signbit(want[k]));
                }
            }
            ++compared;
            branched += forward;
        }
    }
    assert(compared > 1000 && branched > 200);
}

/* min and max choose their second operand on a tie. Taking the reciprocal
 * makes the sign of zero visible in the final color. */
static void signed_zero(void)
{
    for (unsigned op = 16; op <= 17; ++op) {
        begin();
        input = (SX7PixelInput){0};
        quad(1, -0.0f, -0.0f, -0.0f, -0.0f);
        varying(0, 0, 1, 0, 1, X | Y);
        end(false);
        vector(false, op, 1, SAME, 1, 0x01, 0, X | Y);  /* xy, yx */
        end(false);
        unsigned at = vector(false, 31, 1, 0x55, 0, 0, 0, Z);
        set(now.words, at + 36, 2, 2);                    /* max(y, +0) */
        end(false);
        for (unsigned k = 0; k < 3; ++k) {
            special(0, k, k);
            end(false);
        }
        scalar(false, 0, 1, 4, 3);                        /* infinity * zero */
        end(true);
        assert(decode() && run(15) && kept == 15);
        SX7FragmentProgram fast;
        SX7Vec v = {{0, -0.0f, 0, 0}};
        float rgba[4];
        assert(sx7_pp_decode(&mem, ROOT, CODE | (ram[CODE / 4] & 31), 0, &fast));
        assert(sx7_pp_eval(&mem, &fast, &v, NULL, NULL, NULL, rgba));
        assert(isnan(rgba[3]) && sx7_solid(rgba) == 0x0000ffff);
        for (unsigned i = 0; i < 4; ++i) {
            assert(color[0][i] == -INFINITY && color[1][i] == INFINITY);
            assert(color[2][i] == INFINITY && color[3][i] == 0);
        }
    }
}

/* Lanes leave a counted loop at different times, then meet again. */
static void loops(void)
{
    begin();
    input = (SX7PixelInput){0};
    quad(0, 1, 2, 5, 9);
    varying(0, 0, 0, 0, 1, X);
    end(false);
    unsigned top = length;
    scalar(true, 0, 1 * 4 + 1, C0 * 4, 1 * 4 + 1);      /* count += 1 */
    constant(0, 1, 0, 0, 0);
    end(false);
    vector(true, 0, 1, SAME, 1, 0x55, 1, Z);            /* total += count */
    branch(1, 1 * 4 + 1, 1 * 4, (int)top - (int)length);
    end(false);
    finish();
    assert(decode() && program.count == 4);
    assert(run(15) && kept == 15);
    expect(1, 1, 2, 5, 9);
    expect(2, 1, 3, 15, 45);
    /* A lane that never leaves must not hang the host. */
    quad(0, 1, INFINITY, 5, 9);
    assert(!run(15));
    /* Unless it is only a helper for pixels that are already finished. */
    assert(run(1) && kept == 1 && color[2][0] == 1);
}

static void discards(void)
{
    begin();
    input = (SX7PixelInput){0};
    quad(0, 0, 1, 2, 3);
    varying(0, 0, 0, 0, 1, X);
    end(false);
    unsigned at = length;
    branch(1, 1 * 4, C0 * 4, 0);
    constant(0, 1.5f, 0, 0, 0);
    end(false);
    unsigned size = length - at;
    discard();
    end(false);
    /* Skip the discard for values under 1.5. */
    set(ram + CODE / 4 + at, 32 + 41, 27, size + (length - at - size));
    vector(true, 20, 1, 0, 1, 0, 1, Y);
    set(now.words, 32 + 27, 1, 1);
    end(false);
    finish();
    assert(decode() && run(15) && kept == 3);
    /* Pixels that were discarded still supply their neighbours. */
    expect(1, 1, 1, 1, 1);
    assert(run(14) && kept == 2);
    assert(run(12) && !kept);
    /* A program can end in the bundle that discards. */
    begin();
    discard();
    end(true);
    assert(decode() && run(15) && !kept);
}

/* A pixel that ends keeps the color it has. A discarded one is dropped.
 * Both skip the rest of the program where the condition holds. */
static void exits(void)
{
    const float x[4] = {0, 0.5f, 1, 0.5f};
    for (unsigned kind = 1; kind <= 3; kind += 2) {
        for (unsigned condition = 0; condition < 8; ++condition) {
            begin();
            input = (SX7PixelInput){0};
            quad(0, x[0], x[1], x[2], x[3]);
            varying(0, 0, 0, 0, 1, X);
            end(false);
            vector(false, 31, C0, SAME, 0, 0, 0, XYZW);
            leave(kind, condition, 1 * 4, C0 * 4 + 1);
            constant(0, 0.25f, 0.5f, 0.75f, 2);
            end(false);
            finish();
            /* Nothing follows an unconditional end. */
            assert(decode() && program.count == (kind == 1 && condition == 7 ? 2 : 3) && run(15));
            for (unsigned i = 0; i < 4; ++i) {
                bool met = condition == 7 || (condition & 1 && x[i] < 0.5f) ||
                           (condition & 2 && x[i] == 0.5f) || (condition & 4 && x[i] > 0.5f);
                assert((kept >> i & 1) == !(met && kind == 3));
                if (met && kind == 1) {
                    assert(color[0][i] == 0.25f && color[1][i] == 0.5f && color[3][i] == 2);
                } else if (!met) {
                    assert(color[0][i] == x[i] && !color[1][i] && !color[3][i]);
                }
            }
        }
    }
    for (unsigned component = 0; component < 4; ++component) {
        begin();
        input = (SX7PixelInput){0};
        quad(0, -0.25f, 0, 0.25f, -4);
        varying(0, 0, 0, 0, 1, X);
        vector(false, 31, C0, SAME, 0, 0, 0, XYZW);     /* not an operand */
        constant(0, -1, -1, -1, -1);
        end(false);
        vector(false, 31, 1, 0, 0, 0, 2, 1 << component);
        leave_negative(2, 1 << component);
        end(false);
        finish();
        assert(decode() && run(15) && kept == 6);
        expect(0, -0.25f, 0, 0.25f, -4);
    }
    /* A mask of several components needs only one of them below zero. */
    begin();
    input = (SX7PixelInput){0};
    quad(0, -1, 1, 1, 1);
    quad(1, 1, 1, -1, 1);
    quad(2, 1, -1, 1, 1);
    varying(0, 0, 2, 0, 1, XYZW);
    leave_negative(1, X | Y);
    end(false);
    finish();
    assert(decode() && run(15) && kept == 10);
    /* The operands of an unconditional operation have no meaning. */
    begin();
    quad(0, NAN, NAN, NAN, NAN);
    varying(0, 0, 0, 0, 0, X);
    discard();
    end(true);
    assert(decode() && run(15) && !kept);
}

static void derivatives(void)
{
    begin();
    input = (SX7PixelInput){0};
    quad(0, 10, 13, 20, 27);
    varying(0, 0, 0, 0, 1, X);
    end(false);
    /* d/dx is x[1] - x[0]. Mesa negates the first operand for d/dy. */
    unsigned at = vector(true, 20, 1, 0, 1, 0, 1, Y);
    set(now.words, at + 27, 1, 1);
    end(false);
    at = vector(true, 21, 1, 0, 1, 0, 1, Z);
    set(now.words, at + 13, 1, 1);
    end(false);
    at = scalar(true, 20, 1 * 4, 1 * 4, 1 * 4 + 3);
    set(now.words, at + 15, 1, 1);
    end(false);
    finish();
    assert(decode() && run(15));
    expect(1, 3, 3, 7, 7);
    expect(2, -10, -14, -10, -14);
    expect(3, 3, 3, 7, 7);
}

static void memory(void)
{
    float uniform[32];
    for (unsigned i = 0; i < 32; ++i) {
        uniform[i] = i;
    }
    begin();
    input = (SX7PixelInput){ .uniform = uniform, .uniforms = 32 };
    quad(0, 0, 1, 2, 3);
    varying(0, 0, 0, 0, 2, X);
    end(false);
    unsigned at = load(0, 2, 3);                        /* row 3 + x */
    set(now.words, at + 18, 6, 2 * 4);
    set(now.words, at + 24, 1, 1);
    vector(true, 31, UNIFORM, SAME, 0, 0, 3, XYZW);
    store(3 * 4, 2, -2);                                /* a vector below the base */
    end(false);
    at = store(3 * 4 + 1, 0, 40);                       /* one scalar at 40 + x */
    set(now.words, at + 18, 6, 2 * 4);
    set(now.words, at + 24, 1, 1);
    end(false);
    load(3, 1, -3);                                     /* the upper half of slot -2 */
    vector(true, 31, UNIFORM, 0x44, 0, 0, 1, XYZW);
    end(false);
    load(3, 2, 10);
    vector(true, 31, UNIFORM, SAME, 0, 0, 1, Z | W);
    end(false);
    finish();
    assert(decode() && program.temporaries && program.indirect_uniforms);
    assert(run(15));
    expect(0, 14, 18, 22, 26);
    expect(1, 15, 19, 23, 27);
    expect(2, 0, 0, 21, 0);
    expect(3, 0, 0, 0, 25);
    /* Only a visible pixel may fail on an index outside the table. */
    quad(0, 0, 1, 2, 5);
    assert(run(7) && !run(8));
    quad(0, 0, 1, 2, NAN);
    assert(run(7) && !run(8));
}

/* The store unit runs after the arithmetic units, so a move sees what its
 * own bundle loaded or computed. It uses no temporaries. */
static void moves(void)
{
    float uniform[8] = {10, 11, 12, 13, 14, 15, 16, 17};
    begin();
    input = (SX7PixelInput){ .uniform = uniform, .uniforms = 8 };
    quad(0, 1, 2, 3, 4);
    varying(0, 0, 0, 0, 2, XYZW);
    load(0, 0, 5);
    move(true, 4 * UNIFORM, 0, 0);                      /* the uniform into r0.x */
    end(false);
    load(0, 2, 0);
    vector(false, 0, 2, SAME, UNIFORM, SAME, 3, XYZW);
    move(false, 3, 11, 0);                              /* this bundle's product */
    end(false);
    vector(false, 31, 11, SAME, 0, 0, 4, XYZW);
    move(true, 4 * 11 + 2, 0, 1);
    end(false);
    vector(false, 31, 0, SAME, 0, 0, 5, XYZW);
    move(true, 4 * 4 + 3, 0, 3);
    end(false);
    vector(true, 31, 5, SAME, 0, 0, 1, X | Y);
    move(true, 4 * 0 + 3, 1, 2);
    end(false);
    finish();
    assert(decode() && !program.temporaries && !program.indirect_uniforms);
    assert(run(15));
    expect(0, 15, 15, 15, 15);
    expect(1, 12, 24, 36, 48);
    expect(2, 13, 26, 39, 52);
    expect(3, 0, 0, 0, 0);
    /* An offset register picks another register, or a component. */
    for (unsigned component = 0; component < 2; ++component) {
        begin();
        input = (SX7PixelInput){0};
        quad(0, 0, 1, 2, 1);
        varying(0, 0, 0, 0, 5, X);
        end(false);
        move(component, C0 * (component ? 4 : 1), component ? 1 : 0, component ? 1 : 0);
        set(now.words, 32 + 18, 6, 5 * 4);
        set(now.words, 32 + 24, 1, 1);
        constant(0, 9, 8, 7, 6);
        end(false);
        finish();
        assert(decode() && run(15));
        expect(0, 0, component ? 0 : 9, 0, component ? 0 : 9);
        expect(1, component ? 9 : 0, component ? 0 : 8, 0, component ? 0 : 8);
        expect(2, 0, component ? 9 : 7, 0, component ? 9 : 7);
        expect(3, 0, component ? 0 : 6, component ? 9 : 0, component ? 0 : 6);
    }
    /* A lane that took another path keeps its register. */
    begin();
    input = (SX7PixelInput){ .covered = 15 };
    quad(0, 1, 2, 3, 4);
    varying(0, 0, 0, 0, 1, XYZW);
    end(false);
    branch(4, 1 * 4, C0 * 4, 6 + 5);                    /* over the move */
    constant(0, 2.5f, 0, 0, 0);
    end(false);
    move(false, C0, 1, 0);
    constant(0, 9, 8, 7, 6);
    end(false);
    finish();
    assert(decode() && run(15));
    expect(0, 9, 9, 3, 4);
    expect(1, 8, 8, 3, 4);
    expect(2, 7, 7, 3, 4);
    expect(3, 6, 6, 3, 4);
    /* Every register can be copied. Only the twelve general ones and
     * their four components can be written. */
    for (unsigned i = 0; i < 24; ++i) {
        begin();
        move(false, i % 16, i, 0);
        end(true);
        assert(decode() == (i < 12));
        begin();
        move(true, 0, i % 16, 0);
        end(true);
        assert(decode() == (i % 16 < 12));
        begin();
        move(true, 63 - i, 0, i);
        end(true);
        assert(decode() == (i < 4));
    }
    /* Each field that has one known value: the low bits of the register
     * address, the width, a vector's scalar operand and an unused offset. */
    for (unsigned component = 0; component < 2; ++component) {
        for (unsigned bit = 4; bit < 24; ++bit) {
            if ((bit >= 6 && bit < 10) || (component && bit >= 12 && bit < 18)) {
                continue;
            }
            begin();
            move(component, 0, 0, 0);
            end(true);
            assert(decode());
            ram[CODE / 4 + 1] ^= 1u << bit;
            assert(!decode());
        }
    }
    for (unsigned kind = 0; kind < 16; ++kind) {        /* the other kinds */
        begin();
        unsigned at = pipe(PIPE_TEMP);
        set(now.words, at, 4, kind);
        end(true);
        assert(decode() == (kind == 1 || kind == 3 || kind == 14 || kind == 15));
    }
}

static void specials(void)
{
    static const float want[8][4] = {
        {4, 1, 0.5f, 0.125f}, {0.25f, 1, 2, 8}, {0.5f, 1, 1.41421356f, 2.82842712f},
        {2, 1, 0.70710678f, 0.35355339f}, {1.18920712f, 2, 4, 256}, {-2, 0, 1, 3},
        {1, 0, 0, 0}, {0, 1, 1, 1}
    };
    for (unsigned op = 0; op < 8; ++op) {
        begin();
        input = (SX7PixelInput){0};
        quad(0, 0.25f, 1, 2, 8);
        varying(0, 0, 0, 0, 1, X);
        end(false);
        special(op, 1 * 4, 1 * 4 + 3);
        end(false);
        finish();
        assert(decode() && run(15));
        expect(3, want[op][0], want[op][1], want[op][2], want[op][3]);
    }
}

/* The two steps of an arc tangent, with the documented product between them
 * for the form with two operands. */
static void arc_tangent(void)
{
    static const float y[4] = {1, -2, 0.5f, 3}, x[4] = {2, -1, -4, 0};
    for (unsigned two = 0; two < 2; ++two) {
        begin();
        input = (SX7PixelInput){0};
        quad(0, y[0], y[1], y[2], y[3]);
        quad(1, x[0], x[1], x[2], x[3]);
        varying(0, 0, 1, 0, 2, X | Y);
        end(false);
        unsigned at = pipe(PIPE_COMBINE);
        set(now.words, at, 1, 1);
        set(now.words, at + 2, 4, 8 + two);
        set(now.words, at + 8, 6, two ? 2 * 4 + 1 : 0);
        set(now.words, at + 16, 6, 2 * 4);
        set(now.words, at + 22, 4, X | Y | Z);
        set(now.words, at + 26, 4, 3);
        end(false);
        if (two) {
            scalar(false, 0, 3 * 4, 3 * 4 + 1, 3 * 4);
            end(false);
        }
        at = pipe(PIPE_COMBINE);
        set(now.words, at + 1, 1, 1);
        set(now.words, at + 2, 8, SAME);
        set(now.words, at + 10, 4, 3);
        set(now.words, at + 24, 6, 1 * 4 + 1);
        end(false);
        finish();
        assert(decode() && run(15));
        for (unsigned i = 0; i < 4; ++i) {
            assert(fabsf(color[1][i] - (two ? atan2f(y[i], x[i]) : atanf(y[i]))) < 1e-5f);
        }
    }
}

/* The logic, comparison, scaling and horizontal operations that the
 * expression decoder does not know. */
static void operations(void)
{
    static const struct { bool add; uint8_t op; float want[4]; } ops[] = {
        {false, 1, {-4, 0, 8, 12}}, {false, 2, {-8, 0, 16, 24}}, {false, 3, {-16, 0, 32, 48}},
        {false, 4, {-0.125f, 0, 0.25f, 0.375f}}, {false, 5, {-0.25f, 0, 0.5f, 0.75f}},
        {false, 6, {-0.5f, 0, 1, 1.5f}}, {false, 7, {-1, 0, 2, 3}},
        {true, 1, {2, 4, 8, 10}}, {true, 2, {4, 8, 16, 20}}, {true, 3, {8, 16, 32, 40}},
        {true, 5, {0.125f, 0.25f, 0.5f, 0.625f}}, {true, 6, {0.25f, 0.5f, 1, 1.25f}},
        {true, 7, {0.5f, 1, 2, 2.5f}}, {false, 8, {0, 1, 0, 0}},
        {false, 9, {1, 0, 1, 1}}, {false, 10, {1, 1, 1, 1}}, {false, 11, {0, 1, 0, 0}},
        {false, 12, {1, 1, 0, 1}}, {false, 13, {0, 0, 0, 1}}, {false, 14, {0, 0, 1, 1}},
        {false, 15, {0, 0, 1, 0}}, {true, 8, {1, 1, 0, 1}}, {true, 9, {0, 0, 0, 1}},
        {true, 10, {0, 0, 1, 1}}, {true, 11, {0, 0, 1, 0}}
    };
    for (unsigned i = 0; i < sizeof(ops) / sizeof(*ops); ++i) {
        begin();
        input = (SX7PixelInput){0};
        quad(0, -1, 0, 2, 3);
        quad(1, 2, 2, 2, 2);
        varying(0, 0, 1, 0, 1, X | Y);
        end(false);
        vector(ops[i].add, ops[i].op, 1, 0, 1, 0x55, 1, Z);
        end(false);
        scalar(ops[i].add, ops[i].op, 1 * 4, 1 * 4 + 1, 1 * 4 + 3);
        end(false);
        finish();
        assert(decode() && run(15));
        expect(2, ops[i].want[0], ops[i].want[1], ops[i].want[2], ops[i].want[3]);
        expect(3, ops[i].want[0], ops[i].want[1], ops[i].want[2], ops[i].want[3]);
    }
    /* A selection takes its condition from the scalar multiplier. Sums
     * replicate, and rounding ties go to the even integer. */
    begin();
    input = (SX7PixelInput){0};
    quad(0, 0, 1, 0, 2);
    varying(0, 0, 0, 0, 1, X);
    end(false);
    unsigned at = scalar(false, 31, 1 * 4, 0, 0);
    set(now.words, at + 22, 1, 0);
    vector(true, 23, C0, 0, C0, 0x55, 1, Y);
    constant(0, 5, 7, 2.5f, 0);
    end(false);
    vector(true, 17, C0, SAME, 0, 0, 1, Z);
    constant(0, 1, 2, 3, 4);
    end(false);
    at = vector(true, 31, C0, 0xaa, 0, 0, 1, W);
    set(now.words, at + 36, 2, 3);
    constant(0, 5, 7, 2.5f, 0);
    end(false);
    finish();
    assert(decode() && run(15));
    expect(1, 7, 5, 7, 5);
    expect(2, 10, 10, 10, 10);
    expect(3, 2, 2, 2, 2);
}

static void inputs(void)
{
    begin();
    input = (SX7PixelInput){ .front = true };
    quad(0, 2, 4, 6, 8);
    quad(1, 3, 6, 9, 12);
    quad(2, 6, 6, 6, 6);
    quad(3, 2, 2, 2, 2);
    input.fragcoord[1] = sx7_lanes(4.5f);
    input.fragcoord[3] = sx7_lanes(0.375f);
    input.point[1] = sx7_lanes(0.75f);
    input.color[2] = sx7_lanes(0.5f);
    input.depth = sx7_lanes(0.125f);
    varying(0, 3, 2, 0, 1, X);                          /* divide by w */
    end(false);
    varying(2, 3, 0, 0, 2, XYZW);
    end(false);
    varying(3, 0, 0, 0, 3, XYZW);
    end(false);
    varying(3, 1, 0, 0, 1, W);
    vector(true, 31, 2, 0x55, 0, 0, 1, Y);
    end(false);
    vector(true, 31, 3, 0x55, 0, 0, 1, Z);
    end(false);
    finish();
    assert(decode() && program.varyings == 1 && run(15));
    expect(0, 1, 2, 3, 4);
    expect(1, 4.5f, 4.5f, 4.5f, 4.5f);
    expect(2, 0.75f, 0.75f, 0.75f, 0.75f);
    expect(3, 1, 1, 1, 1);
    /* Narrow loads fill the components their mask selects, in place: the
     * second of a pair stays second, and a scalar reaches any of them. */
    begin();
    varying(0, 0, 1, 0, 1, Y | Z);
    end(false);
    varying(3, 0, 0, 0, 1, X | W);
    end(false);
    finish();
    assert(decode() && run(15));
    expect(0, 0, 0, 0, 0);
    expect(1, 3, 6, 9, 12);
    expect(2, 2, 4, 6, 8);
    expect(3, 0.375f, 0.375f, 0.375f, 0.375f);
    begin();
    varying(0, 0, 0, 2, 1, Y | W);
    end(false);
    finish();
    assert(decode() && run(15));
    expect(0, 0, 0, 0, 0);
    expect(1, 6, 6, 6, 6);
    expect(3, 6, 6, 6, 6);
    /* Read back the stored pixel, and normalize a direction. */
    begin();
    unsigned at = pipe(PIPE_TEMP);
    set(now.words, at, 1, 1);
    set(now.words, at + 1, 5, 7);
    set(now.words, at + 6, 4, 1);
    end(false);
    at = pipe(PIPE_TEMP);
    set(now.words, at + 1, 5, 7);
    set(now.words, at + 6, 4, 2);
    end(false);
    vector(true, 31, 2, SAME, 0, 0, 1, W);
    end(false);
    varying(0, 0, 2, 0, 3, XYZW);
    end(false);
    coordinate(2, 2, 3, SAME, 1, Y);
    end(false);
    finish();
    assert(decode() && program.destination && run(15));
    expect(2, 0.5f, 0.5f, 0.5f, 0.5f);
    expect(3, 0.125f, 0.125f, 0.125f, 0.125f);
    expect(1, 3 / 7.0f, 6 / sqrtf(88), 9 / sqrtf(153), 12 / sqrtf(244));
}

/* The multipliers read together, then the adders, which see what the
 * multipliers wrote. Register 0 holds 1, 2, 3 and 4. */
static void stages(void)
{
    begin();
    input = (SX7PixelInput){0};
    vector(true, 31, 12, SAME, 0, 0, 0, XYZW);
    constant(0, 1, 2, 3, 4);
    end(false);
    vector(false, 0, 0, 0, 0, SAME, 0, W);              /* w = x * w: 4 */
    scalar(false, 0, 3, 1, 2);                          /* z = w * y: 8 */
    vector(true, 0, 0, SAME, 0, SAME, 1, XYZW);         /* 2, 4, 16, 8 */
    scalar(true, 0, 3, 2, 3);                           /* w = w + z: 12 */
    end(false);
    vector(false, 0, 0, 0xff, 0, 0x55, 0, W);           /* w = w * y: 24 */
    scalar(false, 0, 3, 1, 2);                          /* z = 12 * 2, not 24 * 2 */
    vector(true, 0, 0, 0xff, 1, 0, 1, X);               /* x = 24 + 2 */
    scalar(true, 0, 4, 1, 5);                           /* y = 2 + 2, not 26 + 2 */
    end(false);
    vector(true, 31, 0, SAME, 0, 0, 1, Z | W);
    end(false);
    finish();
    assert(decode() && run(15));
    for (unsigned k = 0; k < 4; ++k) {
        static const float want[4] = {26, 4, 24, 24};
        expect(k, want[k], want[k], want[k], want[k]);
    }
}

/* The external-image program chooses a layout before it samples the extra
 * planes. Only a quad that actually needs an absent plane should fail. */
static void conditional_sampler(void)
{
    SX7Pass pass;
    begin();
    load(0, 0, 0);
    vector(true, 31, UNIFORM, 0, 0, 0, 2, X);
    end(false);
    for (unsigned unit = 0; unit < 2; ++unit) {
        varying(0, 0, 1, 0, 15, X | Y);
        sampler(unit);
        vector(true, 31, TEXEL, SAME, 0, 0, 0, XYZW);
        if (!unit) {
            leave(1, 1, 2 * 4, C0 * 4);
            constant(0, 0.5f, 0, 0, 0);
        }
        end(unit != 0);
    }
    image(0, 0xff223344, 0xff223344, 0xff223344, 0xff223344);
    SX7Draw *d = scene();
    /* The driver declares three slots and leaves two pointers null
     * when the external image is RGBA. */
    assert(prepare(d) && d->fragment == SX7_FS_GENERAL);
    assert(render(&pass) && pass.pixels[99] == 0xff223344);

    ram[DATA / 4] = half(1);
    d = scene();
    assert(prepare(d) && !render(&pass));
    ram[DATA / 4] = 0;
    d = scene();
    ram[(STATE + 512) / 4 + 1] = UINT32_MAX;
    assert(!prepare(d) && raster.stage == SX7_STAGE_TEXTURE);

    /* Even if another draw filled the next descriptor, it is outside this
     * draw's table. Switching the shader to use it must still fail. */
    image(1, 0xff667788, 0xff667788, 0xff667788, 0xff667788);
    ram[DATA / 4] = half(1);
    d = scene();
    ram[STATE / 4 + 13] = 1 << 14;
    assert(prepare(d) && !render(&pass));
    d = scene();
    ram[STATE / 4 + 13] = 2 << 14;
    assert(prepare(d) && render(&pass) && pass.pixels[99] == 0xff667788);
}

/* One shader masks one image with the alpha of another. */
static void samplers(void)
{
    SX7Pass pass;
    begin();
    varying(0, 0, 1, 0, 1, X | Y);
    sampler(1);
    vector(true, 31, TEXEL, 0xff, 0, 0, 2, XYZW);
    end(false);
    coordinate(1, 0, 1, SAME, 15, XYZW);
    sampler(0);
    vector(false, 0, TEXEL, SAME, 2, SAME, 0, XYZW);
    end(true);
    image(0, 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff);
    image(1, 0xff000000, 0x00000000, 0xff000000, 0xff000000);
    SX7Draw *d = scene();
    assert(!sx7_pp_decode(&mem, ROOT, ram[STATE / 4 + 9], 0, &d->program));
    assert(prepare(d) && d->fragment == SX7_FS_GENERAL);
    assert(render(&pass) && raster.counts.general_programs == 1 && raster.counts.triangles == 1);
    for (unsigned i = 0; i < 256; ++i) {
        bool right = i % 16 >= 8, bottom = i >= 128;
        uint32_t want = bottom ? right ? 0xffffffff : 0xff0000ff : right ? 0 : 0xffff0000;
        assert(pass.pixels[i] == want);
    }
    /* A sampler index in a register must name a bound unit. */
    begin();
    load(0, 0, 0);
    vector(true, 31, UNIFORM, 0, 0, 0, 2, X);
    end(false);
    varying(0, 0, 1, 0, 15, X | Y);
    unsigned at = sampler(0);
    set(now.words, at + 6, 6, 2 * 4);
    set(now.words, at + 29, 1, 1);
    vector(true, 31, TEXEL, SAME, 0, 0, 0, XYZW);
    end(true);
    for (unsigned unit = 0; unit < 3; ++unit) {
        uint32_t tint = 0xff000000 | (0x112233 * (unit + 1));
        image(unit, tint, tint, tint, tint);
    }
    for (unsigned unit = 0; unit < 4; ++unit) {
        ram[DATA / 4] = half(unit);
        d = scene();
        assert(prepare(d));
        assert(render(&pass) == (unit < 3));
        assert(unit == 3 || pass.pixels[77] == (0xff000000 | (0x112233 * (unit + 1))));
    }
    /* A sampler's coordinate can go to a register as well. Both decoders
     * leave the same two numbers there for the next bundle. */
    begin();
    varying(0, 0, 1, 0, 1, XYZW);
    sampler(0);
    vector(false, 31, TEXEL, SAME, 0, 0, 0, XYZW);
    end(false);
    vector(false, 0, 0, SAME, 1, SAME, 0, XYZW);
    end(true);
    image(0, 0xffffffff, 0xffffffff, 0xffffffff, 0xffffffff);
    for (unsigned general = 0; general < 2; ++general) {
        d = scene();
        assert(prepare(d) && d->fragment == SX7_FS_PROGRAM);
        assert(!general || sx7_general_state(&mem, ROOT, ram + STATE / 4, &raster.general, d, &raster.stage));
        assert(render(&pass));
        for (unsigned i = 0; i < 256; ++i) {
            unsigned u = (i % 16 * 510 + 255 + 16) / 32, v = (i / 16 * 510 + 255 + 16) / 32;
            assert(pass.pixels[i] == (v << 24 | u << 16 | v << 8 | u));
        }
    }
}

/* Vertices at different distances. The varying at a pixel must follow
 * the projected plane rather than the screen. */
static void perspective(void)
{
    SX7Pass pass;
    begin();
    varying(0, 0, 2, 0, 0, XYZW);
    end(true);
    SX7Draw *d = scene();
    for (unsigned i = 0; i < 4; ++i) {
        bool right = i == 1 || i == 2;
        d->vertices[i].position.c[3] = right ? 0.25f : 1;
    }
    raster.stage = SX7_STAGE_SHADER;
    assert(sx7_general_state(&mem, ROOT, ram + STATE / 4, &raster.general, d, &raster.stage));
    assert(render(&pass));
    for (unsigned x = 0; x < 16; ++x) {
        float s = (x + 0.5f) / 16, u = s * 0.25f / (1 - s + s * 0.25f);
        uint32_t pixel = pass.pixels[16 * 5 + x];
        assert(abs((int)(pixel >> 16 & 255) - (int)sx7_unorm(u)) <= 1);
        assert(abs((int)(pixel & 255) - (int)sx7_unorm(1 - u)) <= 1);
    }
    /* Part of the triangle is behind the eye. */
    d->vertices[1].position.c[3] = -0.25f;
    assert(!render(&pass));
    /* All of it is. Nothing is drawn. */
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].position.c[3] = -1;
    }
    assert(render(&pass) && pass.pixels[100] == 0xff000000);
}

/* Discarded pixels keep both the color and the depth behind them, and
 * each edge pixel belongs to exactly one of two adjoining triangles. */
static void coverage(void)
{
    SX7Pass pass;
    begin();
    varying(0, 0, 0, 0, 1, X);
    branch(1, 1 * 4, C0 * 4, 0);
    constant(0, 0.5f, 0, 0, 0);
    end(false);
    unsigned first = length;
    discard();
    end(true);
    unsigned second = length;
    vector(true, 31, C0, SAME, 0, 0, 0, XYZW);
    constant(0, 0, 0, 1, 0.5f);
    end(true);
    set(ram + CODE / 4, 32 + 34 + 41, 27, second);
    assert(first < second);
    SX7Draw *d = scene();
    ram[STATE / 4 + 2] = 0xfc8b1ad2 & ~0x00800000;
    assert(prepare(d) && d->fragment == SX7_FS_GENERAL);
    d->blend = SX7_OVER;
    d->vertices[2].position.c[1] = d->vertices[3].position.c[1] = 15;
    d->vertices[1].position.c[0] = 13;
    assert(render(&pass));
    for (unsigned y = 0; y < 16; ++y) {
        for (unsigned x = 0; x < 6; ++x) {
            assert(pass.pixels[16 * y + x] == (y < 15 ? 0xff0000ff : 0xff000000));
        }
        assert(pass.pixels[16 * y + 14] == 0xff000000);
    }
}

/* A clip in the shader. Ended pixels store transparent black, and
 * discarded ones leave the background. */
static void clipped(void)
{
    for (unsigned kind = 1; kind <= 3; kind += 2) {
        SX7Pass pass;
        begin();
        varying(0, 0, 0, 0, 1, X);
        vector(false, 31, C1, SAME, 0, 0, 0, XYZW);
        leave(kind, 1, 1 * 4, C0 * 4);
        constant(0, 0.5f, 0, 0, 0);
        constant(1, 0, 0, 0, 0);
        end(false);
        vector(false, 31, C0, SAME, 0, 0, 0, XYZW);
        constant(0, 0, 1, 0, 1);
        end(true);
        SX7Draw *d = scene();
        assert(prepare(d) && d->fragment == SX7_FS_GENERAL && render(&pass));
        for (unsigned i = 0; i < 256; ++i) {
            assert(pass.pixels[i] == (i % 16 >= 8 ? 0xff00ff00 : kind == 1 ? 0 : 0xff000000));
        }
    }
}

static void malformed(void)
{
    begin();
    finish();
    assert(decode());
    assert(!sx7_pixel_decode(&mem, ROOT, CODE | 3, 12, &program, bundles, 64));
    assert(!sx7_pixel_decode(&mem, ROOT, CODE, 0, &program, bundles, 64));
    assert(!sx7_pixel_decode(&mem, ROOT, CODE | 3, 0, &program, bundles, 0));
    assert(!sx7_pixel_decode(&mem, ROOT, sizeof(ram) | 3, 0, &program, bundles, 64));
    ram[CODE / 4] ^= 1;                                 /* wrong length */
    assert(!decode());
    /* Running off the end reaches a zero word, which is no bundle. */
    begin();
    vector(false, 31, 1, SAME, 0, 0, 0, XYZW);
    end(false);
    assert(!decode());
    begin();
    branch(7, 0, 0, -3);                                /* before the entry */
    end(true);
    assert(!decode());
    begin();
    branch(7, 0, 0, SX7_PIXEL_WORDS);
    end(true);
    assert(!decode());
    begin();
    branch(7, 0, 0, 0);                                 /* its own target */
    end(false);
    assert(decode() && program.count == 1 && !run(15));
    /* Unknown flow operations, and known ones with a stray bit. */
    for (unsigned kind = 0; kind < 16; ++kind) {
        begin();
        leave(kind, 7, 0, 0);
        end(true);
        assert(decode() == (kind == 0 || kind == 1 || kind == 3));
    }
    begin();
    leave_negative(3, 16);                              /* no fifth component */
    end(true);
    assert(!decode());
    static const struct {
        uint8_t kind, first, last;
    } fixed[] = {{0, 19, 40}, {1, 19, 72}, {3, 19, 72}, {8, 4, 36}, {8, 41, 67}};
    for (unsigned i = 0; i < 5; ++i) {
        for (unsigned bit = fixed[i].first; bit <= fixed[i].last; ++bit) {
            begin();
            if (fixed[i].kind == 8) {
                leave_negative(3, Y);
            } else {
                leave(fixed[i].kind, 1, 1 * 4, 2 * 4);
            }
            end(true);
            assert(decode());
            ram[CODE / 4 + (32 + bit) / 32] ^= 1u << (bit & 31);
            assert(!decode());
        }
    }
    begin();
    varying(0, 0, 1, 0, 15, X | Y);
    unsigned at = sampler(0);
    set(now.words, at + 24, 5, 31);                     /* a cube map without a direction */
    end(true);
    assert(!decode());
    begin();
    load(0, 2, -1);
    end(true);
    assert(!decode());
    begin();
    load(3, 2, -SX7_PIXEL_TEMPS);
    end(true);
    assert(decode());
    begin();
    load(3, 2, SX7_PIXEL_TEMPS);
    end(true);
    assert(!decode());
    /* More bundles than the caller has room for. */
    begin();
    for (unsigned i = 0; i < 5; ++i) {
        vector(false, 31, 1, SAME, 0, 0, 0, XYZW);
        end(i == 4);
    }
    assert(decode() && program.count == 5);
    assert(!sx7_pixel_decode(&mem, ROOT, CODE | 3, 0, &program, bundles, 4));
}

int main(void)
{
    /* sx7a_raster.c covers the command walk and the tile writeback. */
    (void)sx7_batch;
    (void)sx7_primitives;
    (void)prepare_tiles;
    (void)clear_tiles;
    signed_zero();
    agreement();
    loops();
    discards();
    exits();
    derivatives();
    memory();
    moves();
    specials();
    arc_tangent();
    operations();
    inputs();
    stages();
    conditional_sampler();
    samplers();
    perspective();
    coverage();
    clipped();
    malformed();
    return 0;
}
