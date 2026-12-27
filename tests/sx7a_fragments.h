/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Assemble short pixel programs from individual fields. These run in
 * the synthetic page tables and raster fixture in sx7a_raster.c. */
static void pp_alu(uint32_t *code, unsigned at, unsigned op, unsigned src, unsigned other,
                   unsigned dest, unsigned mask)
{
    set(code, at, 4, src);
    set(code, at + 4, 8, 0xe4);
    set(code, at + 14, 4, other);
    set(code, at + 18, 8, 0xe4);
    set(code, at + 28, 4, dest);
    set(code, at + 32, 4, mask);
    set(code, at + 38, 5, op);
}

static void pp_varying(uint32_t *code, unsigned align, unsigned index, unsigned dest)
{
    set(code, 32 + 5, 2, align);
    set(code, 32 + 10, 4, 15);
    set(code, 32 + 18, 6, index);
    set(code, 32 + 24, 4, dest);
    set(code, 32 + 28, 4, 15);
}

static void pp_arithmetic(void)
{
    /* Load the first varying, reverse R/B, multiply by an in-line
     * constant, and place the result in a non-default color register. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    uint32_t *code = ram + TEX / 4;
    code[0] = 6 | 32 | ((1 | 8 | 1024) << 7);
    pp_varying(code, 3, 0, 1);
    pp_alu(code, 66, 0, 1, 12, 2, 15);
    set(code, 70, 8, 0xc6);
    for (unsigned i = 0; i < 4; ++i) {
        set(code, 109 + 16 * i, 16, i < 2 ? 0x3800 : 0x3c00);
    }
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, 16, 16}};
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 0, &d->program));
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 5, 2, &d->program));
    assert(sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &d->program));
    assert(d->program.varyings == 1 && !d->program.rows);
    d->fragment = sx7_pp_classify(&d->program);
    assert(d->fragment == SX7_FS_PROGRAM);
    pass = (SX7Pass){.width = 16, .height = 16, .remaining = 1, .directory = ROOT};
    raster.count = 1;
    for (unsigned i = 0; i < 4; ++i) {
        float x = i == 1 || i == 2, y = i >= 2;
        d->vertices[i].position = (SX7Vec){{x * 16, y * 16, 0, 1}};
        d->vertices[i].varying[0] = (SX7Vec){{x, 0.5f, y, 1}};
    }
    assert(render(0));
    for (unsigned i = 0; i < 256; ++i) {
        unsigned r = ((2 * (i / 16) + 1) * 255 + 32) / 64;
        unsigned b = ((2 * (i % 16) + 1) * 255 + 16) / 32;
        assert(pass.pixels[i] == (0xff004000 | (r << 16) | b));
    }
    /* Unknown ALU, nonfinite constant, unwritten register, branch and
     * impossible packet length all fail before any target write. */
    set(code, 66 + 38, 5, 7);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &d->program));
    set(code, 66 + 38, 5, 0);
    set(code, 109, 16, 0x7c00);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &d->program));
    set(code, 109, 16, 0x3c00);
    set(code, 66, 4, 3);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &d->program));
    set(code, 66, 4, 1);
    code[0] |= 512 << 7;
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &d->program));
    code[0] = 1 | 32 | ((1 | 8 | 1024) << 7);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 1, 2, &d->program));
}

static void pp_chain(void)
{
    /* Equivalent solid fill over 34 words with different register
     * allocation. The third bundle straddles a non-contiguous page. */
    uint32_t code[34] = {4 | ((4 | 32) << 7) | (3 << 19)};
    set(code, 42, 2, 2);
    pp_alu(code, 73, 31, 15, 0, 3, 15);
    for (unsigned i = 4; i < 34; i += 3) {
        bool last = i == 31;
        code[i] = 3 | (32 << 7) | (last ? 32 : 3 << 19);
        pp_alu(code + i, 32, 31, 3, 0, last ? 0 : 3, 15);
    }
    const unsigned start = TEX + 4064;
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 0x5005;
    memcpy(ram + start / 4, code, 32);
    memcpy(ram + 0x5000 / 4, code + 8, sizeof(code) - 32);
    SX7FragmentProgram p;
    assert(!sx7_pp_decode(&mem, ROOT, start | 4, 0, &p));
    ram[TABLE / 4 + 4] = 0x5003;
    assert(sx7_pp_decode(&mem, ROOT, start | 4, 0, &p));
    assert(p.rows == 1 && sx7_pp_classify(&p) == SX7_FS_SOLID);
    float u[] = {0.75f, 0.5f, 0.25f, 1}, out[4];
    assert(sx7_pp_eval(&mem, &p, NULL, u, NULL, NULL, out));
    assert(!memcmp(out, u, sizeof(out)));
    ram[start / 4] ^= 1u << 19;
    assert(!sx7_pp_decode(&mem, ROOT, start | 4, 0, &p));
    ram[start / 4] ^= 1u << 19;
    ram[0x5000 / 4 + 23] &= ~32u;
    assert(!sx7_pp_decode(&mem, ROOT, start | 4, 0, &p));
    assert(!gpu_words(&mem, ROOT, (uint64_t)UINT32_MAX - 3, code, 2));
}

static void pp_branch(void)
{
    /* if (v.x >= 0.5) skip "$2 = $1 * 0.25". Bundles of 6, 6, 5 and 5
     * words: load and copy, branch to the last bundle, scale, finish. */
    uint32_t code[22] = {0};
    uint32_t *b0 = code, *b1 = code + 6, *b2 = code + 12, *b3 = code + 17;
    b0[0] = 6 | ((1 | 8 | 1024) << 7) | (6 << 19);
    pp_varying(b0, 3, 0, 1);
    pp_alu(b0, 66, 0, 1, 12, 2, 15);
    b1[0] = 6 | ((512 | 1024) << 7) | (5 << 19);
    set(b1, 32 + 4, 6, 48);         /* arg1 ^const0.x */
    set(b1, 32 + 10, 6, 4);         /* arg0 $1.x */
    set(b1, 32 + 16, 2, 3);         /* gt | eq */
    set(b1, 32 + 41, 16, 11);       /* to b3, relative to b1 */
    b2[0] = 5 | ((8 | 1024) << 7) | (5 << 19);
    pp_alu(b2, 32, 0, 1, 12, 2, 15);
    b3[0] = 5 | 32 | ((8 | 1024) << 7);
    pp_alu(b3, 32, 0, 2, 12, 2, 15);
    for (unsigned i = 0; i < 4; ++i) {
        set(b0, 109 + 16 * i, 16, 0x3c00);   /* 1.0 */
        set(b1, 105 + 16 * i, 16, 0x3800);   /* 0.5 */
        set(b2, 75 + 16 * i, 16, 0x3400);    /* 0.25 */
        set(b3, 75 + 16 * i, 16, 0x3c00);    /* 1.0 */
    }
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    memcpy(ram + TEX / 4, code, sizeof(code));
    SX7FragmentProgram p;
    assert(sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &p));
    assert(sx7_pp_classify(&p) == SX7_FS_PROGRAM);
    for (unsigned i = 0; i < 4; ++i) {
        SX7Vec v = {{i * 0.25f + 0.125f, 0.5f, 0.75f, 1}};
        float out[4], scale = v.c[0] >= 0.5f ? 1 : 0.25f;
        assert(sx7_pp_eval(&mem, &p, &v, NULL, NULL, NULL, out));
        for (unsigned k = 0; k < 4; ++k) {
            assert(out[k] == v.c[k] * scale);
        }
    }
    /* A select may discard an infinite reciprocal from the other path.
     * As an output color, infinity saturates. */
    SX7FragmentProgram q = {0};
    uint8_t x = sx7_pp_emit(&q, PP_VARYING, 0, 0), y = sx7_pp_emit(&q, PP_VARYING, 1, 0);
    uint8_t half = sx7_pp_emit(&q, PP_LITERAL, 0, 0x38);
    uint8_t cond = sx7_pp_emit3(&q, PP_COND, x, half, 6);
    uint8_t inverse = sx7_pp_emit(&q, PP_RCP, y, 0);
    uint8_t pick = sx7_pp_emit3(&q, PP_SELECT, cond, x, inverse);
    for (unsigned k = 0; k < 4; ++k) {
        q.color[k] = pick;
    }
    SX7Vec taken = {{0.75f, 0, 0, 0}}, skipped = {{0.25f, 0, 0, 0}}, halved = {{0.25f, 2, 0, 0}};
    float out[4];
    assert(sx7_pp_eval(&mem, &q, &taken, NULL, NULL, NULL, out) && out[0] == 0.75f);
    assert(sx7_pp_eval(&mem, &q, &skipped, NULL, NULL, NULL, out) && sx7_solid(out) == 0xffffffff);
    assert(sx7_pp_eval(&mem, &q, &halved, NULL, NULL, NULL, out) && out[3] == 0.5f);
    /* Backward, unaligned and never-taken branches and discard fail. */
    ram[TEX / 4 + 6 + 2] = 0;
    set(ram + TEX / 4 + 6, 32 + 41, 16, 0);
    set(ram + TEX / 4 + 6, 32 + 57, 11, 2047);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &p));
    memcpy(ram + TEX / 4, code, sizeof(code));
    set(ram + TEX / 4 + 6, 32 + 41, 16, 10);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &p));
    set(ram + TEX / 4 + 6, 32 + 41, 16, 11);
    set(ram + TEX / 4 + 6, 32 + 16, 2, 0);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &p));
    memcpy(ram + TEX / 4, code, sizeof(code));
    ram[TEX / 4 + 7] = 0x007f0003;
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &p));
    memcpy(ram + TEX / 4, code, sizeof(code));
    assert(sx7_pp_decode(&mem, ROOT, TEX | 6, 2, &p));
}

static void pp_sampling(void)
{
    /* Sample a 2D RGBA image and modulate with the scalar from uniform
     * row 1. Changing the source to a per-channel vector must leave
     * the scalar shortcut and execute the new arithmetic. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    uint32_t *code = ram + TEX / 4;
    code[0] = 7 | 32 | 64 | ((1 | 2 | 4 | 8) << 7);
    pp_varying(code, 1, 0, 15);
    set(code, 128 + 25, 16, 4);
    pp_alu(code, 169, 0, 14, 15, 0, 15);
    set(code, 169 + 18, 8, 0);
    SX7FragmentProgram p;
    assert(sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
    assert(p.rows == 2 && p.varyings == 1 && sx7_pp_classify(&p) == SX7_FS_SAMPLE);
    SX7Texture t = {.width = 2, .height = 1, .pitch = 2, .texel_bytes = 4, .nearest = true,
                    .address = TEX + 128};
    SX7Sampler sampler = { .level = {t} };
    ram[TEX / 4 + 33] = 0xff804020;
    uint32_t map[] = {TEX};
    float u[8] = {[4] = 0.5f, 1, 0.25f, 1}, out[4];
    SX7Vec v = {{0.75f, 0.5f, 0, 1}};
    assert(sx7_pp_eval(&mem, &p, &v, u, &sampler, map, out));
    assert(sx7_solid(out) == 0x80402010);
    /* The coordinate can go to a register as well. Only 0 to 11 exist. */
    for (unsigned dest = 1; dest < 15; ++dest) {
        set(code, 32 + 24, 4, dest);
        assert(sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p) == (dest < 12));
        assert(dest >= 12 || sx7_pp_classify(&p) == SX7_FS_SAMPLE);
    }
    set(code, 32 + 24, 4, 15);
    /* An explicit level needs a defined scalar source. The vector
     * destination of this instruction isn't available as an input. */
    set(code, 66 + 17, 1, 1);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
    set(code, 66 + 18, 1, 1);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
    set(code, 66 + 17, 1, 0);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
    /* An inline half constant is available to the sampler before
     * vector execution. Keep the register source on the general path. */
    code[0] += 2 + (1024 << 7);
    set(code, 66, 6, 49);
    set(code, 212 + 16, 16, 0x3c00);
    assert(sx7_pp_decode(&mem, ROOT, TEX | 9, 0, &p));
    assert(p.lod && !p.explicit_lod && sx7_pp_classify(&p) == SX7_FS_PROGRAM);
    assert(p.nodes[p.lod].op == PP_LITERAL && p.nodes[p.lod].b == 0x3c);
    assert(sx7_pp_eval(&mem, &p, &v, u, &sampler, map, out));
    assert(sx7_solid(out) == 0x80402010);
    code[0] -= 2 + (1024 << 7);
    set(code, 66, 6, 0);
    set(code, 66 + 18, 1, 0);
    set(code, 128 + 10, 2, 2);
    set(code, 128 + 25, 16, 1);
    set(code, 169 + 18, 8, 0xe4);
    assert(sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
    assert(sx7_pp_classify(&p) == SX7_FS_PROGRAM);
    assert(sx7_pp_eval(&mem, &p, &v, u, &sampler, map, out));
    assert(sx7_solid(out) == 0xff404008);
    set(code, 66 + 30, 12, 1);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
    set(code, 66 + 30, 12, 0);
    set(code, 128 + 25, 16, SX7_PP_ROWS);
    assert(!sx7_pp_decode(&mem, ROOT, TEX | 7, 0, &p));
}

static void pp_lod(SX7Draw *d)
{
    /* Load r3.z from the first varying, then use it as a scalar in the
     * next instruction. Both pixels of a quad can use different levels. */
    const uint32_t pc = TEX + 256;
    uint32_t *code = ram + pc / 4;
    memset(code, 0, 40);
    code[0] = 3 | (1 << 7) | (7 << 19);
    pp_varying(code, 3, 0, 3);
    code += 3;
    code[0] = 7 | 32 | 64 | ((1 | 2 | 4 | 8) << 7);
    pp_varying(code, 1, 0, 15);
    set(code, 66, 6, 3 * 4 + 2);
    set(code, 66 + 18, 1, 1);
    set(code, 128 + 25, 16, 4);
    pp_alu(code, 169, 0, 14, 15, 0, 15);
    set(code, 169 + 18, 8, 0);
    SX7Texture original = d->texture;
    d->texture.lod_bias = 0;
    for (unsigned direct = 0; direct < 2; ++direct) {
        set(code, 66 + 17, 1, direct);
        assert(sx7_pp_decode(&mem, ROOT, pc | 3, 0, &d->program));
        d->fragment = sx7_pp_classify(&d->program);
        assert(d->fragment == SX7_FS_PROGRAM && d->program.explicit_lod == direct);
        assert(d->program.nodes[d->program.lod].op == PP_VARYING);
        for (unsigned i = 0; i < 4; ++i) {
            float x = i == 1 || i == 2, y = i >= 2;
            /* Bias adjusts the 2:1 footprint. An explicit LOD replaces
             * the 4:1 footprint completely. Both yield 2*x - 1/8. */
            d->vertices[i].varying[0] = (SX7Vec){{(direct ? 4 : 2) * x, y,
                                                   2 * x - (direct ? 0.125f : 1.125f), 0}};
        }
        assert(render(0));
        for (unsigned i = 0; i < 256; ++i) {
            unsigned x = i % 16;
            assert(pass.pixels[i] == (x < 5 ? 0xffff0000 : x < 13 ? 0xff00ff00 : 0xff0000ff));
        }
    }
    d->texture.mip_linear = true;
    d->texture.lod_bias = -4;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0] = (SX7Vec){{0.5f, 0.5f, 0.5f, 0}};
    }
    assert(render(0));
    for (unsigned i = 0; i < 256; ++i) {
        assert(pass.pixels[i] == 0xffbf4000);
    }
    /* With no gradients, finite additive bias still samples the base. */
    d->program.explicit_lod = false;
    d->texture.lod_bias = 8;
    assert(render(0) && pass.pixels[127] == 0xffff0000);
    d->program = (SX7FragmentProgram){0};
    d->fragment = SX7_FS_SAMPLE;
    d->texture = original;
}

/* Construct the same arithmetic using a different instruction order.
 * Check the optimized evaluators against the expression interpreter,
 * then change a single output and require the generic path. */
static void pp_equivalence(SX7Fragment type)
{
    SX7Draw *d = &raster.draws[0];
    *d = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .clip = {0, 0, 16, 16},
        .uniform = {1, .5f, .25f, 1, .25f, .25f, .5f, .5f, .5f},
        .texture = {.width = 2, .height = 2, .pitch = 2, .texel_bytes = 4,
                    .address = TEX, .nearest = true, .min_nearest = true}};
    bool solid = type == SX7_FS_SOLID || type == SX7_FS_SOLID_EDGE;
    bool edge = type == SX7_FS_SOLID_EDGE || type == SX7_FS_SAMPLE_EDGE || type == SX7_FS_EDGE;
    SX7FragmentProgram *p = &d->program;
    p->varyings = 3;
    p->rows = 3;
    uint8_t u[12], v[12], t[4] = {0};
    for (int k = 11; k >= 0; --k) {
        v[k] = sx7_pp_emit(p, PP_VARYING, k, 0);
        u[k] = sx7_pp_emit(p, PP_UNIFORM, k, 0);
    }
    uint8_t one = sx7_pp_emit(p, PP_LITERAL, 0, 0x3c);
    uint8_t coverage = v[0];
    if (edge) {
        for (int k = 7; k > 0; --k) {
            coverage = sx7_pp_alu(p, true, 14, k == 1, coverage, v[k]);
        }
    }
    if (!solid) {
        for (unsigned k = 0; k < 2; ++k) {
            uint8_t uv = v[(edge ? 8 : type == SX7_FS_MASK ? 4 : 0) + k];
            if (type == SX7_FS_EDGE) {
                uv = sx7_pp_alu(p, true, 31, 1, uv, 0);
                uv = sx7_pp_alu(p, false, 0, 0, u[6 + k], uv);
                uv = sx7_pp_alu(p, true, 0, 0, u[4 + k], uv);
            } else if (type == SX7_FS_SAMPLE_CLAMP) {
                uv = sx7_pp_alu(p, false, 16, 0, u[6 + k], uv);
                uv = sx7_pp_alu(p, false, 17, 0, u[4 + k], uv);
            }
            p->coord[k] = uv;
        }
        for (unsigned k = 0; k < 4; ++k) {
            t[k] = sx7_pp_emit(p, PP_TEXTURE, k, 0);
        }
    }
    for (unsigned k = 0; k < 4; ++k) {
        uint8_t color;
        if (solid) {
            color = u[k];
        } else if (type == SX7_FS_MASK) {
            color = sx7_pp_alu(p, false, 0, 0, t[3], v[k]);
        } else if (type == SX7_FS_RGB) {
            color = k == 3 ? one : t[k];
        } else {
            unsigned scalar = type == SX7_FS_EDGE || type == SX7_FS_SAMPLE_CLAMP ? 8 : 4;
            color = sx7_pp_alu(p, false, 0, 0, u[scalar], t[k]);
        }
        p->color[k] = edge ? sx7_pp_alu(p, false, 0, 0, coverage, color) : color;
        assert(p->color[k]);
    }
    assert(sx7_pp_classify(p) == type);
    for (unsigned k = 0; k < 4; ++k) {
        d->vertices[k] = (SX7Vertex){
            .position = {{k == 1 || k == 2 ? 16 : 0, k >= 2 ? 16 : 0, 0, 1}},
            .varying = {{{1, .25f, .5f, 1}}, {{1, .5f, 2, 1}}, {{.5f, .25f, 1, 1}}}};
    }
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    for (unsigned k = 0; k < 4; ++k) {
        ram[TEX / 4 + k] = 0xc0204080 + k * 0x101010;
    }
    pass.width = pass.height = 16;
    pass.directory = ROOT;
    pass.remaining = raster.count = 1;
    uint32_t result[256];
    d->fragment = SX7_FS_PROGRAM;
    assert(render(0));
    memcpy(result, pass.pixels, sizeof(result));
    d->fragment = type;
    assert(render(0));
    assert(result[0] && !memcmp(result, pass.pixels, sizeof(result)));
    /* No other uniform or varying may tell the two apart, not even one that
     * is infinite or not a number. The evaluator has to decline a uniform
     * exactly where it cannot follow. The varyings change at all corners or
     * at those of one side. The diagonal misses the pixel centers here. A
     * slope may differ by one step because the evaluators weigh in 256ths. */
    static const float odd[] = {8, -0.5f, INFINITY, -INFINITY, NAN};
    static const uint8_t sides[] = {15, 9, 6, 3, 12};
    assert(sx7_pp_direct(type, d->uniform));
    d->vertices[2].position.c[1] = d->vertices[3].position.c[1] = 15;
    const SX7Draw usual = *d;
    for (unsigned n = 0; n < 5 * (9 + 5 * 12); ++n) {
        unsigned at = n / 5, side = at < 9 ? 0 : sides[(at - 9) / 12];
        *d = usual;
        for (unsigned k = 0; k < 4; ++k) {
            if (side >> k & 1) {
                d->vertices[k].varying[(at - 9) % 12 / 4].c[(at - 9) % 4] = odd[n % 5];
            }
        }
        if (at < 9) {
            d->uniform[at] = odd[n % 5];
        }
        d->fragment = SX7_FS_PROGRAM;
        assert(render(0));
        memcpy(result, pass.pixels, sizeof(result));
        d->fragment = type;
        assert(render(0));
        bool same = true;
        for (unsigned i = 0; i < 4 * 256; ++i) {
            unsigned shift = i % 4 * 8;
            same &= abs((int)(result[i / 4] >> shift & 255) - (int)(pass.pixels[i / 4] >> shift & 255)) <= 1;
        }
        assert(sx7_pp_direct(type, d->uniform) == same);
    }
    *d = usual;
    p->color[1] = one;
    assert(sx7_pp_classify(p) == SX7_FS_PROGRAM);
}

/* Compare the new filtered rows directly with the original expression
 * evaluator, including the charge for each triangle on a short budget. */
static void pp_rgba_compare(bool rect, unsigned limit)
{
    const uint32_t argb = 0x79312245;
    uint32_t clear[7] = {[6] = sx7_swap_rb(argb)}, expected[32 * 32];
    SX7Draw *d = raster.draws;
    unsigned size = pass.width * pass.height;
    assert(size <= 32 * 32);
    for (unsigned i = 0; i < size; ++i) {
        raster.pixels[i] = argb;
    }
    assert(sx7_map_mips(&mem, &d->texture, ROOT, raster.texture_pages, raster.level_pages));
    unsigned left = limit;
    bool ok = sx7_triangle(&mem, &pass, &raster, d, 0, &left) &&
              sx7_triangle(&mem, &pass, &raster, d, 3, &left);
    memcpy(expected, raster.pixels, size * sizeof(*expected));
    assert(sx7_render_sample(&mem, &pass, &raster, clear, &limit) == ok);
    assert(limit == left && raster.counts.general_programs == 1);
    assert(raster.counts.rectangles == rect && raster.counts.triangles == !rect);
    assert(raster.counts.combined_rectangles == (rect && d->blend == SX7_COMBINE));
    assert(ok ? !memcmp(expected, pass.pixels, size * sizeof(*expected)) : !pass.pixels);
}

static void pp_rgba(void)
{
    /* An ordinary varying, sampler and vector move. Pages 3 and 4
     * do not follow each other in physical RAM. */
    memset(ram, 0, sizeof(ram));
    ram[ROOT / 4] = TABLE | 1;
    ram[TABLE / 4 + 3] = TEX | 3;
    ram[TABLE / 4 + 4] = 20480 | 3;
    uint32_t *code = ram + TEX / 4;
    code[0] = 6 | 32 | ((1 | 2 | 8) << 7);
    pp_varying(code, 1, 0, 15);
    pp_alu(code, 128, 31, 14, 0, 0, 15);
    for (unsigned i = 0; i < 1024; ++i) {
        ram[(i < 16 ? TEX / 4 + 1024 : 20480 / 4) + i - 16] = i * 0x454df5e9u;
    }
    SX7Draw *d = raster.draws;
    *d = (SX7Draw){.indices = {0, 1, 2, 0, 2, 3}, .supplied = 1,
        .texture = {.address = TEX + 4096 - 64, .width = 16, .height = 24, .pitch = 32,
                    .format = SX7_TEX_RGBA8888, .texel_bytes = 4, .wrap = {SX7_EDGE, SX7_EDGE}}};
    assert(sx7_pp_decode(&mem, ROOT, TEX | 6, 0, &d->program));
    d->fragment = sx7_pp_classify(&d->program);
    assert(d->fragment == SX7_FS_PROGRAM);
    pass = (SX7Pass){.width = 23, .height = 17, .remaining = 1, .directory = ROOT};
    raster.count = 1;
    uint32_t state[16] = {[3] = 0x3e, [5] = 7, [6] = 7, [8] = 0xf807};
    const uint32_t blends[] = {0xfc3b1ad2, 0xfc8bc2d2, 0xfcb3c2d2, 0xfc8bc412};
    SX7Texture *t = &d->texture;
    for (unsigned bits = 0; bits < 512; ++bits) {
        state[2] = blends[bits & 3];
        assert(sx7_color_state(state, &d->color, &d->blend));
        t->tiled = bits & 4;
        t->swap = bits & 8;
        t->reverse = bits & 16;
        t->nearest = bits & 32;
        d->clip = bits & 64 ? (SX7Scissor){3, 1, 16, 15} : (SX7Scissor){0, 0, 23, 17};
        /* Stretch the last column across the rest of the rectangle.
         * Both axes still advance 1.5 texels per pixel before clamping. */
        t->width = 8;
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            float u = x ^ !!(bits & 128), v = y ^ !!(bits & 256);
            d->vertices[i].position = (SX7Vec){{x * 20, y * 16, 0, 1}};
            d->vertices[i].varying[0] = (SX7Vec){{3.75f * u, v, 0, 1}};
        }
        t->min_nearest = t->nearest;
        pp_rgba_compare(true, SX7_WORK_LIMIT);
        t->min_nearest = !t->nearest;
        pp_rgba_compare(true, SX7_WORK_LIMIT);
        t->width = 16;
        /* Different min and mag filters. Shrink a crop that crosses
         * two borders by half a texel, then enlarge an interior strip. */
        t->min_nearest = !t->nearest;
        t->lod_bias = t->min_nearest ? 8 : 0; /* half a level in the ARM nearest-minification case */
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            d->vertices[i].position = (SX7Vec){{x * 10, y * 16, 0, 1}};
            float u = x ^ !!(bits & 128), v = y ^ !!(bits & 256);
            d->vertices[i].varying[0] = (SX7Vec){{(15 * u - .5f) / 16, (24 * v + .5f) / 24, 0, 1}};
        }
        pp_rgba_compare(true, SX7_WORK_LIMIT);
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            d->vertices[i].position = (SX7Vec){{x * 23, y * 24, 0, 1}};
            float u = x ^ !!(bits & 128), v = y ^ !!(bits & 256);
            d->vertices[i].varying[0] = (SX7Vec){{u, (3 + 18 * v) / 24, 0, 1}};
        }
        if (t->lod_bias) {
            /* 0.75 texel/pixel is close to the biased threshold. */
            pp_rgba_compare(false, SX7_WORK_LIMIT);
            t->lod_bias = 0;
        }
        pp_rgba_compare(true, SX7_WORK_LIMIT);
        t->min_nearest = t->nearest;
        for (unsigned i = 0; i < 4; ++i) {
            int x = i == 1 || i == 2, y = i >= 2;
            d->vertices[i].position = (SX7Vec){{x * 23, y * 16, 0, 1}};
            float u = x ^ !!(bits & 128), v = y ^ !!(bits & 256);
            d->vertices[i].varying[0] = (SX7Vec){{u, t->nearest ? (1 + 2 * v) / 3 : v, 0, 1}};
        }
        pp_rgba_compare(true, SX7_WORK_LIMIT);
    }
    /* The texture move is unchanged if another varying is loaded
     * alongside its coordinates. The longer expression costs more. */
    pp_varying(code, 2, 0, 15);
    assert(sx7_pp_decode(&mem, ROOT, TEX | 6, 0, &d->program) && d->program.length == 8);
    memcpy(d->indices, (uint16_t[]){0, 1, 3, 2, 3, 1}, sizeof(d->indices));
    d->clip = (SX7Scissor){0, 0, 23, 17};
    unsigned cost = 2 * 23 * 16;
    pp_rgba_compare(true, 2 * cost);
    pp_rgba_compare(true, 2 * cost - 1);
    pp_rgba_compare(true, cost - 1);
    /* A mixed filter near one texel per pixel must evaluate derivatives
     * for each quad. A clearly minified image can share them, but still
     * pays for the helper lanes, even with too little work left. */
    t->min_nearest = false;
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    d->vertices[2].varying[0].c[1] = d->vertices[3].varying[0].c[1] = 0;
    pp_rgba_compare(true, 6 * cost);
    pp_rgba_compare(true, 6 * cost - 1);
    pp_rgba_compare(true, 3 * cost - 1);
    /* At 1.5 texels per pixel, a bias of -9/16 puts the filter
     * threshold inside the uncertainty interval. Its neighbours here
     * land on opposite sides, both safely away from the boundary. */
    t->lod_bias = -8;
    pp_rgba_compare(true, SX7_WORK_LIMIT);
    t->lod_bias = -9;
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    t->lod_bias = -16;
    pp_rgba_compare(true, SX7_WORK_LIMIT);
    t->lod_bias = 0;
    /* Bilinear crops are safe only if rounding cannot change a weight.
     * Nearest sampling has its own boundary at each integral texel. */
    t->nearest = false;
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[1] = (8.5f + 1.0f / 512) / 24;
    }
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[1] = 8.0f / 24;
    }
    pp_rgba_compare(true, SX7_WORK_LIMIT);
    t->nearest = t->min_nearest = true;
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    d->vertices[0].varying[0].c[1] = d->vertices[1].varying[0].c[1] = 1;
    d->vertices[2].varying[0].c[1] = d->vertices[3].varying[0].c[1] = 8.5f / 24;
    pp_rgba_compare(true, SX7_WORK_LIMIT);
    d->vertices[2].varying[0].c[1] = d->vertices[3].varying[0].c[1] = 8.2f / 24;
    pp_rgba_compare(true, SX7_WORK_LIMIT);
    /* A wide span can still put unclamped samples on nearest-texel
     * boundaries. 46 texels over 23 pixels puts the first center at 1. */
    d->vertices[0].varying[0].c[0] = d->vertices[3].varying[0].c[0] = 0;
    d->vertices[1].varying[0].c[0] = d->vertices[2].varying[0].c[0] = 2.875f;
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    /* The coordinate bound applies in source texels, even if the
     * entire texture footprint clamps to the first column. */
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[0] = -512;
    }
    pp_rgba_compare(true, SX7_WORK_LIMIT);
    d->vertices[1].varying[0].c[0] = d->vertices[2].varying[0].c[0] = nextafterf(-512, -INFINITY);
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    for (unsigned i = 0; i < 4; ++i) {
        d->vertices[i].varying[0].c[0] = i == 0 || i == 3;
    }
    /* A channel swizzle and fractional geometry must run the expression. */
    uint8_t alpha = d->program.color[3];
    d->program.color[3] = d->program.color[2];
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    d->program.color[3] = alpha;
    d->vertices[0].position.c[0] = d->vertices[3].position.c[0] = 0.25f;
    pp_rgba_compare(false, SX7_WORK_LIMIT);
    d->vertices[0].position.c[0] = d->vertices[3].position.c[0] = 0;
    ram[TABLE / 4 + 4] &= ~2u;
    assert(!render(0));
}
