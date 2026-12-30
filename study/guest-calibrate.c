// SPDX-License-Identifier: GPL-2.0-or-later
// Compare the same static ARM binary on both systems. Divide each TV
// median by the matching guest median only when the digests agree.
// Single thread, ordinary cached memory. No display, input, files or network.
#define _POSIX_C_SOURCE 200809L
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "guest-calibrate-raster.h"

enum { W = 1280, H = 720, FRAMES = 8, STEP = 16, RUNS = 3 };
static uint32_t backdrop[H][W], layer[H + FRAMES * STEP][W], output[H][W];

static uint64_t ns(clockid_t id) {
    struct timespec t;
    if (clock_gettime(id, &t)) {
        perror("clock_gettime");
        exit(2);
    }
    return (uint64_t)t.tv_sec * 1000000000 + t.tv_nsec;
}

// Fixed-point escape times. Inside the loop the radius is below 2.
// After a step each coordinate has magnitude at most 6 * 4096, so
// even the next sum of two squares fits in a signed 32-bit integer.
static uint32_t calculate(void) {
    // Read the fixed bound once per run to prevent loop hoisting across
    // the external timing calls. No volatile accesses inside the loop.
    static const volatile unsigned bound = 96;
    unsigned limit = bound;
    uint32_t sum = 0;
    for (int row = 0; row < 256; ++row) {
        for (int col = 0; col < 384; ++col) {
            int x = 0, y = 0;
            unsigned i = 0;
            while (i < limit && x * x + y * y < 4 * 4096 * 4096) {
                int next = (x * x - y * y) / 4096 + (col - 256) * 32;
                y = (2 * x * y) / 4096 + (row - 128) * 32;
                x = next;
                ++i;
            }
            sum = sum * 33u + i;
        }
    }
    return sum;
}

// Scale RGB by a fraction of 256. Red and blue have a spare byte
// between them so the two products can share one multiply.
static uint32_t scale(uint32_t rgb, unsigned factor) {
    return (((rgb & 0xff00ffu) * factor >> 8) & 0xff00ffu) |
           (((rgb & 0x00ff00u) * factor >> 8) & 0x00ff00u);
}

static void prepare(void) {
    for (unsigned y = 0; y < H + FRAMES * STEP; ++y) {
        for (unsigned x = 0; x < W; ++x) {
            if (y < H)
                backdrop[y][x] = 0x183040u + ((x / 10) << 8) + y / 8;
            unsigned a = 64 + ((x + 3 * y) & 127);
            unsigned colour = y % 48 < 6 ? 0x78efcdu : 0x203646u;
            layer[y][x] = (a << 24) | scale(colour, a);
        }
    }
}

static uint32_t draw(void) {
    uint32_t sum = 0;
    for (unsigned f = 1; f <= FRAMES; ++f) {
        for (unsigned y = 0; y < H; ++y) {
            for (unsigned x = 0; x < W; ++x) {
                uint32_t src = layer[y + STEP * f][x];
                output[y][x] = 0xff000000u | ((src & 0xffffffu) +
                    scale(backdrop[y][x], 256 - (src >> 24)));
            }
        }
        // Require a materialized frame, like handing it to a consumer.
        __asm__ volatile("" : : "r"(output) : "memory");
        for (unsigned y = 0; y < H; ++y)
            sum = sum * 33u + output[y][(y * 73 + f) % W];
    }
    return sum;
}

static uint64_t median(uint64_t a, uint64_t b, uint64_t c) {
    if (a > b) { uint64_t t = a; a = b; b = t; }
    return b < c ? b : (a > c ? a : c);
}

static void report(const char *name, const uint64_t wall[RUNS], const uint64_t cpu[RUNS],
                   uint32_t digest) {
    printf("calibration=1 test=%s runs=%d wall_median_us=%" PRIu64
           " cpu_median_us=%" PRIu64 " digest=%08" PRIx32 "\n",
           name, RUNS, median(wall[0], wall[1], wall[2]) / 1000,
           median(cpu[0], cpu[1], cpu[2]) / 1000, digest);
}

static void measure(const char *name, uint32_t (*work)(void)) {
    uint64_t wall[RUNS], cpu[RUNS];
    uint32_t digest = work(); // Untimed warm-up and first touch.
    for (unsigned i = 0; i < RUNS; ++i) {
        uint64_t start = ns(CLOCK_MONOTONIC);
        uint64_t active = ns(CLOCK_PROCESS_CPUTIME_ID);
        uint32_t result = work();
        cpu[i] = ns(CLOCK_PROCESS_CPUTIME_ID) - active;
        wall[i] = ns(CLOCK_MONOTONIC) - start;
        if (result != digest) {
            fprintf(stderr, "%s digest changed\n", name);
            exit(1);
        }
    }
    report(name, wall, cpu, digest);
}

static void compare_raster(void) {
    static SourceRows src;
    static Pictures pixels[2];
    Paint *const paint[] = {paint_scalar, paint_neon};
    uint64_t wall[2][RUNS], cpu[2][RUNS];
    uint32_t digest = 0;
    for (unsigned y = 0; y < TILE_H; ++y) {
        for (unsigned x = 0; x < TILE_W; ++x)
            src[y][x] = 0xff000000u | (((x + y * 5) & 255u) << 16) |
                (((y + x * 3) & 255u) << 8) | ((x ^ y) & 255u);
        src[y][TILE_W] = src[y][TILE_W - 1];
    }
    memcpy(src[TILE_H], src[TILE_H - 1], sizeof src[0]);
    // Different initial contents expose unwritten pixels. Alternate which
    // path goes first. Run zero warms both. Check every byte outside timing.
    memset(pixels[1], 0xff, sizeof pixels[1]);
    for (unsigned run = 0; run <= RUNS; ++run) {
        for (unsigned j = 0; j < 2; ++j) {
            unsigned path = j ^ (run & 1u);
            uint64_t start = ns(CLOCK_MONOTONIC);
            uint64_t active = ns(CLOCK_PROCESS_CPUTIME_ID);
            paint[path](src, pixels[path]);
            uint64_t used = ns(CLOCK_PROCESS_CPUTIME_ID) - active;
            uint64_t elapsed = ns(CLOCK_MONOTONIC) - start;
            if (run) {
                cpu[path][run - 1] = used;
                wall[path][run - 1] = elapsed;
            }
        }
        uint32_t sum = 0;
        const unsigned char *bytes = (const unsigned char *)&pixels[0];
        for (size_t i = 0; i < sizeof pixels[0]; ++i)
            sum = sum * 33u + bytes[i];
        if (memcmp(pixels[0], pixels[1], sizeof pixels[0]) || (run && sum != digest)) {
            fprintf(stderr, "raster pixels differ on run %u\n", run);
            exit(1);
        }
        digest = sum;
    }
    report("raster-vfpv3-d16-320x180x4", wall[0], cpu[0], digest);
    report("raster-neon-320x180x4", wall[1], cpu[1], digest);
}

int main(void) {
    measure("integer-384x256", calculate);
    prepare();
    measure("scroll-alpha-1280x720x8", draw);
    compare_raster();
    return 0;
}
