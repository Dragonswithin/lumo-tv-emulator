/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The memory of sx7_stress.c: where everything lies, what a frame holds, and
 * the slots that say what is mapped where.
 *
 * Every frame names itself. Its functions and its data return its number, so
 * a wrong number shows that a core used an old translation or old code.
 * prepare() runs once on the first core, before any core turns its MMU on. */
#ifndef SX7_STRESS_MEMORY_H
#define SX7_STRESS_MEMORY_H
#include "sx7_stress_cpu.h"

enum { CORES = 4, SPACES = 8, PAGES = 48, SHARED = 32, SECTIONS = 2, CODES = 24,
       FRAMES = 512, BLOCKS = 4, BLOCK_PAGES = 16, FUNCTIONS = 24, VFP_FUNCTION = 30 };

/* Virtual */
#define PAGE_VA    0x20000000u      /* PAGES pages, different ones in each address space */
#define SHARED_VA  0x20100000u      /* SHARED pages that all address spaces have in common */
#define CODE_VA    0x20200000u      /* CODES pages with one rewritable function each */
#define USER_VA    0x20300000u      /* call4() in user mode, also known to sx7_stress_start.S */
#define SECTION_VA 0x21000000u      /* SECTIONS mappings of 1 MiB */
/* Physical, and mapped one to one for the kernel */
#define FRAME_PA   0x02000000u
#define BLOCK_PA   0x03000000u
#define CODE_PA    0x04000000u
#define USER_PA    0x04080000u

/* What a frame holds, by offset. The rest are undefined instructions. */
enum {
    SPLIT_END = 0x000,      /* second half of a Thumb instruction from the page before, and a return */
    FUNCTION = 0x040,       /* function k at k * 0x40 */
    NEXT = 0x800,           /* jump to function 1 of the next page */
    VFP = 0x840,            /* a function that starts with VFP */
    DATA = 0xa00,           /* a word for loads() */
    COUNTS = 0xb00,         /* one counter per core for stores() */
    SPLIT = 0xffe,          /* first half of that Thumb instruction */
};
#define UNDEFINED 0xe7f000f0u
#define RETURN 0xe12fff1eu
#define NAME(frame, k) ((frame) << 5 | (k))

/* seq is odd while the mapping or the instruction changes. Whoever changes it holds the lock. */
struct slot { vu32 lock, seq, frame, users; };
struct space { vu32 lock, users, asid; };

static struct slot pages[SPACES][PAGES], shared[SHARED], sections[SECTIONS];
static struct slot codes[CODES];        /* here frame is the value that the function returns */
static struct space spaces[SPACES];
static u32 l1[SPACES][4096] __attribute__((aligned(16384)));
static u32 l2_pages[SPACES][256] __attribute__((aligned(1024)));
static u32 l2_shared[256] __attribute__((aligned(1024)));
static u32 l2_codes[256] __attribute__((aligned(1024)));
static u32 l2_user[256] __attribute__((aligned(1024)));
static vu32 counts[FRAMES][CORES];      /* what the counters in the frames must say */
extern u32 user_begin[], user_end[];

/* Shared write-back memory for kernel and user */
static u32 page_entry(u32 pa, int global) { return pa | (global ? 0 : 0x800) | 0x47e; }
static u32 section_entry(u32 pa) { return pa | 0x11c0e; }
static u32 frame_pa(u32 frame) { return FRAME_PA + frame * 4096; }
static u32 movw(u32 v) { return 0xe3000000 | (v >> 12) << 16 | (v & 0xfff); }     /* movw r0, #v */
static u32 code_offset(u32 i) { return 0x100 + (i & 7) * 0x120; }

static void fill(u32 pa, u32 frame)
{
    u32 *w = (u32 *)pa;
    u16 *h = (u16 *)pa;
    for (u32 i = 0; i < 1024; i++) {
        w[i] = UNDEFINED;
    }
    h[SPLIT_END / 2] = (frame >> 8 & 7) << 12 | (frame & 0xff);
    h[SPLIT_END / 2 + 1] = 0x4770;              /* bx lr */
    for (u32 k = 1; k <= FUNCTIONS; k++) {
        w[FUNCTION * k / 4] = movw(NAME(frame, k));
        w[FUNCTION * k / 4 + 1] = RETURN;
    }
    w[NEXT / 4] = 0xea00020e;                   /* b to 0x1040 */
    w[VFP / 4] = 0xee000a10;                    /* vmov s0, r0 */
    w[VFP / 4 + 1] = 0xee300a00;                /* vadd.f32 s0, s0, s0 */
    w[VFP / 4 + 2] = movw(NAME(frame, VFP_FUNCTION));
    w[VFP / 4 + 3] = RETURN;
    w[DATA / 4] = 0xda7a0000 | frame;
    for (u32 i = 0; i < CORES; i++) {
        w[COUNTS / 4 + i] = 0;
    }
    h[SPLIT / 2] = 0xf240 | (frame & 1) << 10 | (frame >> 1 & 15);     /* movw r0, #... */
}

static void prepare(void)
{
    for (u32 i = 0; i < FRAMES; i++) {
        fill(frame_pa(i), i);
    }
    for (u32 i = 0; i < BLOCKS * BLOCK_PAGES; i++) {
        fill(BLOCK_PA + (i / BLOCK_PAGES << 20) + i % BLOCK_PAGES * 0x3000, FRAMES + i);
    }
    for (u32 i = 0; i < CODES; i++) {
        u32 pa = CODE_PA + i * 4096;
        fill(pa, 0);
        reg(pa + code_offset(i)) = movw(i);
        reg(pa + code_offset(i) + 4) = RETURN;
        codes[i].frame = i;
        l2_codes[i] = page_entry(pa, 1);
    }
    for (u32 i = 0; i < (u32)(user_end - user_begin); i++) {
        ((u32 *)USER_PA)[i] = user_begin[i];
    }
    l2_user[0] = page_entry(USER_PA, 1);
    for (u32 i = 0; i < SHARED; i++) {
        shared[i].frame = i * 7 % FRAMES;
        l2_shared[i] = page_entry(frame_pa(shared[i].frame), 1);
    }
    for (u32 i = 0; i < SECTIONS; i++) {
        sections[i].frame = i;
    }
    for (u32 space = 0; space < SPACES; space++) {
        spaces[space].asid = space + 1;
        for (u32 i = 0; i < PAGES; i++) {
            pages[space][i].frame = (space * 61 + i * 5) % FRAMES;
            l2_pages[space][i] = page_entry(frame_pa(pages[space][i].frame), 0);
        }
        for (u32 mib = 0; mib < 256; mib++) {
            l1[space][mib] = mib << 20 | 0x1140e;       /* memory for the kernel alone */
        }
        for (u32 mib = 0xf00; mib < 4096; mib++) {
            l1[space][mib] = mib << 20 | 0x416;         /* devices */
        }
        l1[space][PAGE_VA >> 20] = (u32)l2_pages[space] | 1;
        l1[space][SHARED_VA >> 20] = (u32)l2_shared | 1;
        l1[space][CODE_VA >> 20] = (u32)l2_codes | 1;
        l1[space][USER_VA >> 20] = (u32)l2_user | 1;
        for (u32 i = 0; i < SECTIONS; i++) {
            l1[space][(SECTION_VA >> 20) + i] = section_entry(BLOCK_PA + (i << 20));
        }
    }
}

#endif
