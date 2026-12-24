/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Stress program for the ARM engine and its patches (hardware/sx7-*.patch).
 *
 * Four bare Cortex-A9 cores share memory, page tables and code. In random
 * order each of them calls functions, loads, stores, maps other memory,
 * rewrites an instruction, changes its address space and interrupts another
 * core. A timer interrupts all of that. tests/stress_check.py builds the
 * program, starts it from RAM and reads its report from the serial line.
 *
 * Nobody stops the others to check a result. Each mapping and each rewritable
 * instruction has a slot with a sequence number, which is odd while it
 * changes. A core reads the number before and after. If nothing changed, the
 * result must be right and no fault may happen. Otherwise the result is
 * skipped, because the old one, the new one and a fault are all allowed.
 *
 * The cores follow the rules of the architecture for page tables, address
 * spaces and code. An instruction is never rewritten while a core may be
 * running it, because QEMU can keep the old one then. */
#include "sx7_stress_memory.h"

#ifndef ROUNDS
#define ROUNDS 1000000
#endif
#ifndef SEED
#define SEED 1
#endif

enum { OUTSIDE, CALLING, LOADING };     /* who takes a fault. sx7_stress_start.S sets the first two */

static struct core {
    vu32 stack, active;                 /* used by call4() in sx7_stress_start.S */
    vu32 traps, faults, ticks;          /* counted by the handlers */
    u32 id, random, space, checked, skipped;
} __attribute__((aligned(64))) cores[CORES];

static vu32 requests[CORES], answers[CORES];
static vu32 ready, finished, failures, serial;

u32 call4(const u32 *function, u32 *result, u32 user);

static u32 rnd(struct core *c)
{
    c->random ^= c->random << 13;
    c->random ^= c->random >> 17;
    return c->random ^= c->random << 5;
}

static void fail(const char *what, u32 a, u32 b, u32 d, u32 e)
{
    if (add(&failures, 1) > 40) {
        return;
    }
    lock(&serial);
    print("FAIL core ");
    print_hex(((struct core *)get_percpu())->id);
    print(" ");
    print(what);
    for (int i = 0; i < 4; i++) {
        print(" ");
        print_hex(i == 0 ? a : i == 1 ? b : i == 2 ? d : e);
    }
    print("\n");
    unlock(&serial);
}

static void halt(void)
{
    print("STOPPED\n");
    for (;;) {
        wfe();
    }
}

/* One function to call, what it must return, and the slots that may not change meanwhile */
struct probe {
    struct slot *slot[2], *held;
    u32 seq[2], want, vfp;
};

static void watch(struct probe *p, int i, struct slot *s)
{
    p->slot[i] = s;
    p->seq[i] = s->seq;
    dmb();
}

static int unchanged(const struct probe *p)
{
    dmb();
    for (int i = 0; i < 2; i++) {
        if (p->slot[i] && ((p->seq[i] & 1) || p->slot[i]->seq != p->seq[i])) {
            return 0;
        }
    }
    return 1;
}

static u32 choose(struct core *c, struct probe *p)
{
    u32 r = rnd(c), kind = r & 15, form = r >> 4 & 15, k = 1 + (r >> 8 & 15) + (r >> 12 & 7);
    u32 pick = r >> 16, va, n, frame, next;
    struct slot *s;

    *p = (struct probe){0};
    if (kind >= 14) {
        pick %= CODES;
        s = &codes[pick];
        add(&s->users, 1);
        if (s->lock) {                          /* rewrite() waits for it */
            add(&s->users, -1u);
            return choose(c, p);
        }
        p->held = s;
        watch(p, 0, s);
        p->want = s->frame;
        return (r >> 24 & 1 ? CODE_VA : CODE_PA) + pick * 4096 + code_offset(pick);
    }
    if (kind >= 12) {
        u32 page = r >> 20 & (BLOCK_PAGES - 1);
        pick %= SECTIONS;
        watch(p, 0, &sections[pick]);
        p->want = NAME(FRAMES + sections[pick].frame * BLOCK_PAGES + page, k);
        return SECTION_VA + (pick << 20) + page * 0x3000 + k * FUNCTION;
    }
    s = kind >= 8 ? shared : pages[c->space];
    va = kind >= 8 ? SHARED_VA : PAGE_VA;
    n = kind >= 8 ? SHARED : PAGES;
    pick %= n - 1;                              /* the last page has no neighbor */
    va += pick * 4096;
    watch(p, 0, &s[pick]);
    frame = s[pick].frame;
    if (form < 2) {
        watch(p, 1, &s[pick + 1]);
        next = s[pick + 1].frame;
        if (form == 0) {
            p->want = NAME(next, 1);
            return va + NEXT;
        }
        p->want = (frame >> 1 & 15) << 12 | (frame & 1) << 11 | (next & 0x7ff);
        return va + SPLIT + 1;                  /* odd: Thumb */
    }
    if (form < 4) {
        p->vfp = 1;
        p->want = NAME(frame, VFP_FUNCTION);
        return va + VFP;
    }
    p->want = NAME(frame, k);
    return va + k * FUNCTION;
}

/* Four calls in a row, in kernel or user mode. The first use of VFP traps while it is off. */
static void calls(struct core *c)
{
    struct probe p[4];
    u32 function[4], result[4], user = rnd(c) & 1, on = vfp_on(), traps = c->traps;
    u32 vfp = 0, all = 1, fault;

    for (int i = 0; i < 4; i++) {
        function[i] = choose(c, &p[i]);
        if (user && function[i] - CODE_PA < CODES * 4096) {
            function[i] += CODE_VA - CODE_PA;   /* users have no one to one mapping */
        }
    }
    isb();
    fault = call4(function, result, user);
    for (int i = 0; i < 4; i++) {
        int same = unchanged(&p[i]);
        if (p[i].held) {
            add(&p[i].held->users, -1u);
        }
        all &= same;
        vfp |= p[i].vfp;
        if (fault) {
            continue;
        }
        if (!same) {
            c->skipped++;
            continue;
        }
        c->checked++;
        if (result[i] != p[i].want) {
            fail(user ? "user call" : "kernel call", function[i], result[i], p[i].want,
                 c->space << 16 | spaces[c->space].asid);
        }
    }
    if (fault) {
        c->faults++;
        if (all) {
            fail("fault without a change", function[0], function[1], get_ifar(), get_dfar());
        }
    } else if (c->traps - traps != (!on && vfp)) {
        fail("VFP traps", c->traps - traps, !on && vfp, on, vfp);
    }
}

/* A page of this address space or a shared one, and its address */
static struct slot *any_page(struct core *c, u32 r, u32 *va)
{
    u32 pick = r >> 8;
    if (r & 1) {
        *va = SHARED_VA + pick % SHARED * 4096;
        return &shared[pick % SHARED];
    }
    *va = PAGE_VA + pick % PAGES * 4096;
    return &pages[c->space][pick % PAGES];
}

static void loads(struct core *c)
{
    for (int n = 0; n < 6; n++) {
        u32 r = rnd(c), va, got, want, faults = c->faults;
        struct probe p = {0};
        watch(&p, 0, any_page(c, r, &va));
        want = 0xda7a0000 | p.slot[0]->frame;
        va += DATA;
        c->active = LOADING;
        dmb();
        if (r & 2) {                            /* with the rights of a user */
            __asm__ volatile("ldrt %0, [%1]" : "=r"(got) : "r"(va) : "memory");
        } else {
            got = reg(va);
        }
        dmb();
        c->active = OUTSIDE;
        if (!unchanged(&p)) {
            c->skipped++;
            continue;
        }
        c->checked++;
        if (c->faults != faults || got != want) {
            fail("load", va, got, want, c->faults - faults);
        }
    }
}

/* Count in a page and look for the result in its frame. */
static void stores(struct core *c)
{
    u32 r = rnd(c), va, frame, v;
    struct slot *s = any_page(c, r, &va);
    vu32 *in_page, *in_frame;

    lock(&s->lock);
    frame = s->frame;
    in_page = (vu32 *)(va + COUNTS) + c->id;
    in_frame = (vu32 *)(frame_pa(frame) + COUNTS) + c->id;
    v = *in_page + 1;
    if (v != counts[frame][c->id] + 1) {
        fail("old count", va, v - 1, counts[frame][c->id], frame);
    }
    if (r & 2) {
        __asm__ volatile("strt %1, [%0]" :: "r"(in_page), "r"(v) : "memory");
    } else {
        *in_page = v;
    }
    counts[frame][c->id] = v;
    if (*in_frame != v) {
        fail("store went elsewhere", va, *in_frame, v, frame);
    }
    unlock(&s->lock);
    c->checked++;
}

/* Exchange 1 MiB in all address spaces. Any address in it has to be enough for the invalidation. */
static void remap_section(u32 r)
{
    u32 pick = (r >> 8) % SECTIONS, va = SECTION_VA + (pick << 20), block, entry;
    struct slot *s = &sections[pick];

    if (!trylock(&s->lock)) {
        return;
    }
    s->seq++;
    dmb();
    block = (s->frame + 1 + (r >> 28) % (BLOCKS - 1)) % BLOCKS;
    entry = section_entry(BLOCK_PA + (block << 20));
    for (u32 i = 0; i < SPACES; i++) {
        l1[i][va >> 20] = r & 2 ? 0 : entry;
    }
    dsb();
    set_flush_page_everywhere(va + (r >> 16 & 0xff) * 4096);
    dsb();
    isb();
    for (u32 i = 0; i < SPACES; i++) {
        l1[i][va >> 20] = entry;
    }
    dsb();
    s->frame = block;
    dmb();
    s->seq++;
    unlock(&s->lock);
}

/* Give one page or a run of neighbors new frames, directly or through an
 * invalid entry, and with each kind of invalidation before one DSB. */
static void remap(struct core *c)
{
    u32 r = rnd(c), pick = r >> 8, how = r >> 5 & 31, global = r & 1, target = (r >> 20) % SPACES;
    u32 n = r >> 28 < 3 ? 1 + (r >> 24 & 7) : 1, limit = global ? SHARED : PAGES, got = 0;
    u32 va, asid, *entry, frame[8];
    struct slot *s;

    if ((r >> 4 & 15) == 0) {
        remap_section(r);
        return;
    }
    pick %= limit;
    if (pick + n > limit) {
        n = 1;
    }
    va = (global ? SHARED_VA : PAGE_VA) + pick * 4096;
    entry = (global ? l2_shared : l2_pages[target]) + pick;
    s = (global ? shared : pages[target]) + pick;
    if (!global) {
        lock(&spaces[target].lock);             /* it keeps its ASID */
    }
    while (got < n && trylock(&s[got].lock)) {
        got++;
    }
    if (got) {
        asid = spaces[target].asid;
        for (u32 i = 0; i < got; i++) {
            s[i].seq++;
        }
        dmb();
        for (u32 i = 0; i < got; i++) {
            frame[i] = rnd(c) % FRAMES;
            entry[i] = r & 2 ? 0 : page_entry(frame_pa(frame[i]), global);
        }
        dsb();
        if (how == 0) {
            set_flush_all(0);
        } else if (how <= 2 && !global) {
            set_flush_space(asid);
        } else {
            for (u32 i = 0; i < got; i++) {
                if (global || (how & 1)) {
                    set_flush_page_everywhere(va + i * 4096);
                } else {
                    set_flush_page((va + i * 4096) | asid);
                }
            }
        }
        dsb();
        isb();
        for (u32 i = 0; i < got; i++) {
            entry[i] = page_entry(frame_pa(frame[i]), global);
        }
        dsb();
        for (u32 i = 0; i < got; i++) {
            s[i].frame = frame[i];
        }
        dmb();
        for (u32 i = 0; i < got; i++) {
            s[i].seq++;
            unlock(&s[i].lock);
        }
    }
    if (!global) {
        unlock(&spaces[target].lock);
    }
}

/* Change the value that a function returns, through one of its two mappings. */
static void rewrite(struct core *c)
{
    u32 r = rnd(c), pick = (r >> 8) % CODES, v;
    struct slot *s = &codes[pick];
    vu32 *w = (vu32 *)((r & 1 ? CODE_VA : CODE_PA) + pick * 4096 + code_offset(pick));

    if (!trylock(&s->lock)) {
        return;
    }
    while (s->users) {
        __asm__ volatile("yield");
    }
    dmb();
    v = (s->frame + 1 + (r >> 16 & 7)) & 0xffff;
    s->seq++;
    dmb();
    *w = movw(v);
    set_clean_line((u32)w);
    dsb();
    if (r & 2) {
        set_drop_code_line((u32)w);
    } else {
        set_drop_code_all(0);
    }
    set_drop_branches_all(0);
    dsb();
    isb();
    s->frame = v;
    dmb();
    s->seq++;
    unlock(&s->lock);
}

/* As Linux does it: ASID 0, which has no pages, while the table changes */
static void leave_space(struct core *c)
{
    set_contextidr(0);
    isb();
    add(&spaces[c->space].users, -1u);
}

static void enter_space(struct core *c, u32 space)
{
    u32 asid;
    lock(&spaces[space].lock);
    add(&spaces[space].users, 1);
    asid = spaces[space].asid;
    unlock(&spaces[space].lock);
    c->space = space;
    set_ttbr0((u32)l1[space] | 0x4a);
    isb();
    set_contextidr(asid | space << 8);
    isb();
}

static void change_space(struct core *c)
{
    u32 r = rnd(c);
    leave_space(c);
    enter_space(c, (r >> 4) % SPACES);
    switch_vfp(r & 1);
}

/* Exchange the ASIDs of two address spaces that nobody uses, as a system that runs out of them. */
static void swap_asids(struct core *c)
{
    u32 r = rnd(c), a = r % SPACES, b = (r >> 8) % SPACES, back = c->space, asid;
    if (a == b) {
        return;
    }
    if (a > b) {                                /* always lock in the same order */
        u32 t = a;
        a = b;
        b = t;
    }
    leave_space(c);
    lock(&spaces[a].lock);
    lock(&spaces[b].lock);
    if (!spaces[a].users && !spaces[b].users) {
        asid = spaces[a].asid;
        spaces[a].asid = spaces[b].asid;
        spaces[b].asid = asid;
        dsb();
        if (r >> 16 & 3) {
            set_flush_space(spaces[a].asid);
            set_flush_space(spaces[b].asid);
        } else {
            set_flush_all(0);
        }
        set_drop_branches_all(0);
        dsb();
        isb();
    }
    unlock(&spaces[b].lock);
    unlock(&spaces[a].lock);
    enter_space(c, back);
}

/* Interrupt another core and sleep until it has answered. */
static void ping(struct core *c)
{
    u32 to = rnd(c) % CORES, want;
    if (to == c->id) {
        return;
    }
    want = add(&requests[to], 1);
    dsb();
    reg(PRIVATE + 0x1f00) = 1u << (16 + to) | 1u << 15 | 1;
    for (u32 n = 0; (int)(answers[to] - want) < 0; n++) {
        wfe();
        if (n == 200000000) {
            fail("lost interrupt", to, want, answers[to], 0);
            break;
        }
    }
}

void irq_c(void)
{
    struct core *c = (struct core *)get_percpu();
    u32 taken = reg(PRIVATE + 0x10c), id = taken & 0x3ff;
    if (id == 29) {                             /* the core's own timer, at irregular intervals */
        reg(PRIVATE + 0x60c) = 1;
        reg(PRIVATE + 0x600) = 2000 + (++c->ticks * 2654435761u >> 18);
    } else if (id < 16) {
        u32 request = requests[c->id];
        dmb();
        answers[c->id] = request;
        dsb();
        sev();
    }
    if (id < 1020) {
        reg(PRIVATE + 0x110) = taken;
    }
}

/* Both handlers get r0 to r12, lr, pc and cpsr. They return 1 to leave call4() with a fault. */
u32 undefined_c(u32 *frame)
{
    struct core *c = (struct core *)get_percpu();
    frame[14] -= frame[15] & 0x20 ? 2 : 4;      /* back to the instruction, Thumb or ARM */
    if (!vfp_on()) {
        c->traps++;
        switch_vfp(1);
        return 0;
    }
    if (c->active != CALLING) {
        fail("undefined", frame[14], frame[15], 0, 0);
        halt();
    }
    return 1;
}

u32 abort_c(u32 *frame, u32 data)
{
    struct core *c = (struct core *)get_percpu();
    if (c->active == LOADING) {
        c->faults++;
        frame[14] += 4;                         /* go on after the load */
        return 0;
    }
    if (c->active != CALLING) {
        fail(data ? "data abort" : "prefetch abort", frame[14], get_dfar(), get_dfsr(), get_ifsr());
        halt();
    }
    return 1;
}

static void report(void)
{
    for (u32 i = 0; i < FRAMES * CORES; i++) {
        u32 got = reg(frame_pa(i / CORES) + COUNTS + i % CORES * 4);
        u32 want = counts[i / CORES][i % CORES];
        if (got != want) {
            fail("final count", i / CORES, i % CORES, got, want);
        }
    }
    lock(&serial);
    for (u32 i = 0; i < CORES; i++) {
        const u32 numbers[] = { i, cores[i].checked, cores[i].skipped, cores[i].faults, cores[i].traps,
                                cores[i].ticks };
        print("CORE");
        for (u32 k = 0; k < 6; k++) {
            print(" ");
            print_hex(numbers[k]);
        }
        print("\n");
    }
    print("DONE ");
    print_hex(failures);
    print("\n");
    unlock(&serial);
}

void core_main(u32 id)
{
    struct core *c = &cores[id];
    if (id == 0) {
        prepare();
        dsb();
        ready = 1;
        dsb();
        sev();
    }
    while (!ready) {
        wfe();
    }
    c->id = id;
    c->random = (SEED * CORES + id + 1) * 2654435761u;  /* not zero */
    set_percpu((u32)c);
    set_dacr(1);
    set_ttbcr(0);
    set_ttbr0((u32)l1[id] | 0x4a);              /* shared write-back tables */
    set_contextidr(0);
    set_flush_own(0);
    dsb();
    isb();
    set_sctlr((get_sctlr() | 0x1805) & ~0x30000002u);  /* MMU and caches on, alignment faults off */
    isb();
    enter_space(c, id);
    switch_vfp(0);
    reg(PRIVATE + 0x104) = 0xff;                /* interrupt controller: every priority */
    reg(PRIVATE + 0x100) = 1;
    reg(PRIVATE + 0x1000) = 1;
    reg(PRIVATE + 0x1100) = 1u << 29 | 0xffff;
    reg(PRIVATE + 0x600) = 5000 + id * 77;      /* timer: reload, interrupt, run */
    reg(PRIVATE + 0x608) = 7;
    __asm__ volatile("cpsie i");

    for (u32 n = 0; n < ROUNDS; n++) {
        u32 r = rnd(c) >> 7, k = r & 63;
        if (k < 26) {
            calls(c);
        } else if (k < 40) {
            loads(c);
        } else if (k < 46) {
            stores(c);
        } else if (k < 53) {
            remap(c);
        } else if (k < 56) {
            rewrite(c);
        } else if (k < 62) {
            change_space(c);
        } else if (k == 62) {
            ping(c);
        } else if ((r >> 6 & 3) == 0) {
            swap_asids(c);
        }
    }

    add(&finished, 1);
    sev();
    while (finished < CORES) {
        wfe();
    }
    if (id == 0) {
        report();
    }
    for (;;) {
        __asm__ volatile("wfi");
    }
}
