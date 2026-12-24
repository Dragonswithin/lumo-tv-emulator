/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What sx7_stress.c needs from a Cortex-A9 without an operating system:
 * barriers, coprocessor 15, VFP access, locks and a serial line.
 *
 * lock() sleeps in WFE and unlock() wakes the others with SEV, as Linux does.
 * That exercises the engine's events on purpose. */
#ifndef SX7_STRESS_CPU_H
#define SX7_STRESS_CPU_H

typedef unsigned u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef volatile unsigned vu32;

#define PRIVATE 0xf2100000u         /* interrupt controller and timers of the cores */
#define UART 0xf0012000u
#define reg(address) (*(vu32 *)(address))

#define dmb() __asm__ volatile("dmb ish" ::: "memory")
#define dsb() __asm__ volatile("dsb ish" ::: "memory")
#define isb() __asm__ volatile("isb" ::: "memory")
#define sev() __asm__ volatile("sev" ::: "memory")
#define wfe() __asm__ volatile("wfe" ::: "memory")

/* get_NAME() and set_NAME() for one register or operation of coprocessor 15 */
#define CP15(name, crn, crm, op2) \
    static inline void set_##name(u32 v) \
    { \
        __asm__ volatile("mcr p15, 0, %0, " #crn ", " #crm ", " #op2 :: "r"(v) : "memory"); \
    } \
    static inline u32 get_##name(void) \
    { \
        u32 v; \
        __asm__ volatile("mrc p15, 0, %0, " #crn ", " #crm ", " #op2 : "=r"(v)); \
        return v; \
    }

CP15(sctlr, c1, c0, 0)
CP15(ttbr0, c2, c0, 0)
CP15(ttbcr, c2, c0, 2)
CP15(dacr, c3, c0, 0)
CP15(dfsr, c5, c0, 0)
CP15(ifsr, c5, c0, 1)
CP15(dfar, c6, c0, 0)
CP15(ifar, c6, c0, 2)
CP15(contextidr, c13, c0, 1)
CP15(percpu, c13, c0, 4)
/* Cache maintenance. "All" reaches every core. */
CP15(clean_line, c7, c11, 1)
CP15(drop_code_line, c7, c5, 1)
CP15(drop_code_all, c7, c1, 0)
CP15(drop_branches_all, c7, c1, 6)
/* TLB invalidation. Only the first one stays on this core. */
CP15(flush_own, c8, c7, 0)
CP15(flush_all, c8, c3, 0)
CP15(flush_page, c8, c3, 1)             /* one page of one address space */
CP15(flush_space, c8, c3, 2)
CP15(flush_page_everywhere, c8, c3, 3)  /* one page in every address space */

static inline u32 vfp_on(void)
{
    u32 v;
    __asm__ volatile(".fpu neon\n vmrs %0, fpexc" : "=r"(v));
    return v >> 30 & 1;
}

static inline void switch_vfp(u32 on)
{
    __asm__ volatile(".fpu neon\n vmsr fpexc, %0" :: "r"(on << 30));
    isb();
}

static void lock(vu32 *l)
{
    u32 t;
    __asm__ volatile("1: ldrex %0, [%1]\n teq %0, #0\n wfene\n strexeq %0, %2, [%1]\n"
                     " teqeq %0, #0\n bne 1b\n dmb ish"
                     : "=&r"(t) : "r"(l), "r"(1) : "cc", "memory");
}

static int trylock(vu32 *l)
{
    u32 held, failed;
    __asm__ volatile("1: ldrex %0, [%2]\n teq %0, #0\n bne 2f\n strex %1, %3, [%2]\n"
                     " teq %1, #0\n bne 1b\n2: dmb ish"
                     : "=&r"(held), "=&r"(failed) : "r"(l), "r"(1) : "cc", "memory");
    return !held;
}

static void unlock(vu32 *l)
{
    dmb();
    *l = 0;
    dsb();
    sev();
}

/* Add atomically and return the new value. */
static u32 add(vu32 *p, u32 n)
{
    u32 v, failed;
    __asm__ volatile("dmb ish\n1: ldrex %0, [%2]\n add %0, %0, %3\n strex %1, %0, [%2]\n"
                     " teq %1, #0\n bne 1b\n dmb ish"
                     : "=&r"(v), "=&r"(failed) : "r"(p), "r"(n) : "cc", "memory");
    return v;
}

static void print(const char *s)
{
    while (*s) {
        reg(UART + 4) = (u8)*s++;
    }
}

static void print_hex(u32 v)
{
    for (int bit = 28; bit >= 0; bit -= 4) {
        reg(UART + 4) = (u8)"0123456789abcdef"[v >> bit & 15];
    }
}

#endif
