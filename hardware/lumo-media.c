/* SPDX-License-Identifier: GPL-2.0-or-later */
#define LUMO_SX7A_488 1
#define LUMO_SX7B_DRAW 1
/* Experimental SX7 media cores. Run against the same volatile DDR as ARM. */
#include "qemu/osdep.h"
#include "hw/misc/lumo-bus.h"
#include "hw/misc/lumo-otp.h"
#include "qemu/units.h"
#include "qemu/host-utils.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "qemu/error-report.h"
#include "hw/core/boards.h"
#include "hw/core/clock.h"
#include "hw/mips/mips.h"
#include "system/address-spaces.h"
#include "system/reset.h"
#include "target/mips/internal.h"
#include "target/mips/cpu.h"
#ifdef LUMO_SX7B_DRAW
#include "hw/misc/lumo-dimming.h"
#endif
#ifdef LUMO_SX7A_488
#include "hw/misc/lumo-media-wait.h"
#include "hw/misc/lumo-source.h"
#endif

typedef struct {
    MIPSCPU *cpu;
    uint32_t entry;
    uint16_t avbank[65536];
    bool display;
    uint32_t timer_base, intc, level;
    bool timer_pending;
    int64_t next, frame;
    QEMUTimer *clock;
    MemoryRegion dram, upper, io;
    uint8_t *registers;
#ifdef LUMO_SX7B_DRAW
    uint8_t *led_page, *video;
    SX7Dimming dim[2];
#endif
#ifdef LUMO_SX7A_488
    SX7Capture capture;
    uint8_t *low_ram;
    uint32_t wait_pc;
    bool probe_queued;
    unsigned probe_delay;
#endif
    GHashTable *traced;
} SX7Media;

#include "hw/misc/lumo-panel.h"

static void media_reset(void *opaque)
{
    SX7Media *s = opaque;
#ifdef LUMO_SX7A_488
    memset(&s->capture, 0, sizeof(s->capture));
    s->wait_pc = s->probe_delay = 0;
#endif
    cpu_reset(CPU(s->cpu));
    /* Extended memory window at virtual address zero. */
    s->cpu->env.CP0_SegCtl2 = (s->cpu->env.CP0_SegCtl2 & 0xffff) |
        ((2u << CP0SC_PA) | (CP0SC_AM_UK << CP0SC_AM) | (2 << CP0SC_C)) << 16;
    s->cpu->env.CP0_Config3 |= 1u << CP0C3_VEIC;
    cpu_set_pc(CPU(s->cpu), s->entry);
}

static void media_trace(SX7Media *s, uint32_t reg, bool w, uint32_t value)
{
    if (!qemu_loglevel_mask(LOG_UNIMP)) {
        return;
    }
    gpointer key = GUINT_TO_POINTER(reg * 2 + w);
    unsigned n = GPOINTER_TO_UINT(g_hash_table_lookup(s->traced, key));
    if (n < 3 || n == 16 || n == 1024 || n == 65536) {
        qemu_log_mask(LOG_UNIMP, "%c %08x %08x (%u) pc=%08x\n",
                      w ? 'W' : 'R', reg, value, n, (uint32_t)s->cpu->env.active_tc.PC);
    }
    if (n <= 65536) {
        g_hash_table_insert(s->traced, key, GUINT_TO_POINTER(n + 1));
    }
}

static uint64_t media_pending(SX7Media *s)
{
    /* The display core uses CP0 Compare for its scheduler, independently
     * from the peripheral timer driving the video callbacks on input 18. */
    uint64_t sources = s->timer_pending ? 1ULL << (s->display ? 18 : 1) : 0;
    if (s->display) {
        if (s->cpu->env.CP0_Cause & (1u << CP0Ca_TI)) {
            sources |= 1;
        }
        sources |= panel_pending(s);
    }
    uint32_t mbox = s->display ? 0x15024058 : 0x15024038;
    for (unsigned i = 0; i < 4; ++i) {
        if (sx7_get(s->registers, mbox + 4 * i, 4) >> 31) {
            sources |= 1u << (4 + i);
        }
    }
    return sources;
}

static void media_lines(SX7Media *s)
{
    unsigned irq = 0;
    uint64_t mask = ((uint64_t)sx7_get(s->registers, s->intc + 0x100, 4) << 32) |
                    sx7_get(s->registers, s->intc + 0x104, 4);
    uint64_t active = media_pending(s) & ~mask;
    while (active) {
        unsigned index = ctz64(active);
        unsigned priority = sx7_get(s->registers, s->intc + 4 * index, 4) & 63;
        irq = MAX(irq, priority);
        active &= active - 1;
    }
    if (irq != s->level) {
        for (int i = 0; i < 6; ++i) {
            qemu_set_irq(s->cpu->env.irq[i + 2], (irq >> i) & 1);
        }
        s->level = irq;
        media_trace(s, s->intc + 0x118, false, irq);
    }
}

#ifdef LUMO_SX7A_488
static void media_before_access(SX7Media *s, uint32_t reg)
{
    if (!s->display) {
        return;
    }
    bool panel = sx7a_panel_register(reg, s->intc);
    bool input = (s->capture.rx.stable || s->capture.rx.acquire) && sx7a_capture_register(reg, s->intc);
    if (!input && !panel) {
        return;
    }
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool arrived = input && sx7a_capture_access(s, now);
    if (panel && sx7a_panel_access(s, now)) {
        arrived = true;
    }
    if (arrived) {
        media_lines(s);
    }
}

static uint32_t media_ram_word(SX7Media *s, uint32_t address)
{
    uint32_t *word = (uint32_t *)(s->low_ram + (address - 0x80000000u));
    return le32_to_cpu(qatomic_read(word));
}

static bool media_waiting(SX7Media *s, CPUState *cs, uint32_t pc)
{
    CPUMIPSState *env = &s->cpu->env;
    uint32_t code[7];
    if (!sx7a_wait_pc(pc) || s->level || cs->singlestep_flags ||
        !QTAILQ_EMPTY(&cs->watchpoints) || !QTAILQ_EMPTY(&cs->breakpoints) ||
        (env->hflags & (MIPS_HFLAG_BMASK | MIPS_HFLAG_M16 | MIPS_HFLAG_KSU | MIPS_HFLAG_RE)) ||
        (env->CP0_SegCtl1 >> 16) != 3 || !cpu_mips_hw_interrupts_enabled(env) ||
        cpu_has_work(cs)) {
        return false;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(code); i++) {
        code[i] = media_ram_word(s, pc - 8 + 4 * i);
    }
    uint32_t addr = sx7a_wait_word(code, env->active_tc.gpr, env->CP0_Status);
    return addr && !media_ram_word(s, addr);
}

/* The I/O thread cannot sample the PC of a running translated block.
 * Inspect it between blocks on the CPU thread with the BQL held. Leave
 * the PC pointing at LW. QEMU wakes on an eligible interrupt as usual.
 * Recheck the instruction stream and RAM on every peripheral tick as
 * another bus master can publish a pointer without an interrupt. */
static void media_check_wait(CPUState *cs, run_on_cpu_data data)
{
    SX7Media *s = data.host_ptr;
    uint32_t pc = s->cpu->env.active_tc.PC;
    bool ours = s->wait_pc != 0 && s->wait_pc == pc;
    s->probe_queued = false;
    if ((!cs->halted || ours) && media_waiting(s, cs, pc)) {
        cs->halted = 1;
        s->wait_pc = pc;
    } else {
        if (ours) {
            cs->halted = 0;
        }
        /* During busy work avoid interrupting TCG just to check again. */
        s->probe_delay = s->wait_pc ? 0 : 4;
        s->wait_pc = 0;
    }
}
#endif

static void media_tick(void *opaque)
{
    SX7Media *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    uint32_t offset = s->display ? 0 : 12;
    uint32_t duration = sx7_get(s->registers, s->timer_base + offset, 4);
    uint32_t control = sx7_get(s->registers, s->timer_base + offset + 8, 4);
    if (duration && (control & 1) && now >= s->next) {
        s->timer_pending = true;
        s->next = now + (int64_t)duration * (s->display ? 10 : 5);
    }
    if (s->display) {
        panel_tick(s, now);
#ifdef LUMO_SX7B_DRAW
        dimmer_tick(s->dim, s->registers, s->led_page, now);
        dimmer_report(s->dim, s->video);
#endif
    }
    media_lines(s);
#ifdef LUMO_SX7A_488
    if (s->probe_delay) {
        s->probe_delay--;
    } else if (!s->probe_queued && (s->wait_pc || !s->level)) {
        s->probe_queued = true;
        async_run_on_cpu(CPU(s->cpu), media_check_wait, RUN_ON_CPU_HOST_PTR(s));
    }
#endif
    timer_mod(s->clock, now + 200000);
}

/* Three ports share an indirect 16-bit AV register file. The upper half
 * of a request selects the register. Status bits 2, 5 and 8 latch until
 * the AV guest consumes the corresponding response. No audio samples. */
#define AV_PORT 0x11004000u

static void av_access(SX7Media *s, uint32_t reg, unsigned size, bool write, uint32_t *value)
{
    uint32_t offset = reg - AV_PORT;
    if (s->display || size != 4 || offset < 4 || offset > 24 || (offset & 3)) {
        return;
    }
    unsigned index = (offset - 4) / 8;
    uint16_t addr = *value >> 16;
    uint32_t status = sx7_get(s->registers, AV_PORT, 4);
    uint32_t bit = 1u << (index * 3 + 2);
    if (offset & 4) {
        if (write) {
            s->avbank[addr] = (uint16_t)*value;
        }
    } else if (write) {
        *value = (*value & 0xffff0000u) | s->avbank[addr];
        sx7_put(s->registers, AV_PORT, 4, status | bit);
    } else {
        sx7_put(s->registers, AV_PORT, 4, status & ~bit);
    }
}

static uint64_t media_read(void *opaque, hwaddr offset, unsigned size)
{
    SX7Media *s = opaque;
    uint32_t reg = 0x10000000u + offset;
#ifdef LUMO_SX7A_488
    media_before_access(s, reg);
#endif
#ifdef LUMO_SX7B_DRAW
    if (s->display && reg - DIMMER_PORT < 2 * DIMMER_STRIDE) {
        dimmer_tick(s->dim, s->registers, s->led_page, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
#endif
    uint32_t value = sx7_get(s->registers, reg, size);
    if (s->display && reg - SX7_OTP_DISPLAY < 0x40) {
        sx7_otp_read(s->video, reg - SX7_OTP_DISPLAY, 4, size);
    }
#ifdef LUMO_SX7A_488
    if (s->display && reg == SX7A_DISPLAY_UART && size == 4) {
        value = sx7a_console_status(value);
    }
    if (s->display && reg - SX7A_RX_COUNT <= SX7A_RX_SIZE + 7 - SX7A_RX_COUNT) {
        sx7a_measurement_read(s, reg, size);
    }
    if (s->display && size == 1) {
        value = sx7a_packet_read(s, reg, value);
    }
#endif
    if (reg == 0x10012000) {
        value |= (1u << 26) | (1u << 22);
    }
    if (reg == s->timer_base + 4) {
        value = ~((uint32_t)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 5));
    }
    if (reg == s->timer_base + 0x18) {
        value = s->timer_pending ? (s->display ? 1 : 2) : 0;
    }
    if (reg == s->intc + 0x120 || reg == s->intc + 0x124) {
        value = media_pending(s) >> (reg == s->intc + 0x120 ? 32 : 0);
    }
    av_access(s, reg, size, false, &value);
    media_trace(s, reg, false, value);
    return value;
}

static void media_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    SX7Media *s = opaque;
    uint32_t reg = 0x10000000u + offset;
    if (s->display && reg - SX7_OTP_DISPLAY < 0x40 &&
        sx7_otp_write(s->registers, s->video, reg, SX7_OTP_DISPLAY,
                      4, size, value)) {
        return;
    }
    bool console = reg == 0x10012004;
#ifdef LUMO_SX7A_488
    media_before_access(s, reg);
    console |= s->display && reg == SX7A_DISPLAY_UART + 4 && size == 4;
#endif
    if (console) {
        fputc(value & 255, stdout);
        fflush(stdout);
        return;
    }
    media_trace(s, reg, true, value);
    uint32_t data = value;
    av_access(s, reg, size, true, &data);
#ifdef LUMO_SX7A_488
    if (s->display && size == 1) {
        data = sx7a_receiver_write(s, reg, data);
    }
#endif
    sx7_put(s->registers, reg, size, data);
#ifdef LUMO_SX7A_488
    if (s->display && reg == SX7A_HPD_PORT && size == 1) {
        sx7a_monitor_hpd(s, data);
    }
#endif
#ifdef LUMO_SX7B_DRAW
    if (s->display && reg - DIMMER_PORT < 2 * DIMMER_STRIDE) {
        dimmer_write(s->dim, s->registers, reg, size, data, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
#endif
    if (reg == s->timer_base + (s->display ? 8 : 20)) {
        uint32_t period = sx7_get(s->registers, reg - 8, 4);
        s->next = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)period * (s->display ? 10 : 5);
    }
    if ((reg == s->timer_base + 0x18 && (value & (s->display ? 1 : 2))) ||
        (reg == s->intc + 0x124 && (value & (1u << (s->display ? 18 : 1))))) {
        s->timer_pending = false;
    }
    if (s->display && panel_write(s, reg, data)) {
        media_lines(s);
    } else if (reg - 0x15024038u < 48 || reg - (s->intc + 0x100u) < 8 ||
               reg - (s->intc + 0x120u) < 8) {
        media_lines(s);
    }
}

static const MemoryRegionOps media_ops = {
    .read = media_read,
    .write = media_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 4 },
};

static void media_init(MachineState *ms, uint32_t entry)
{
    SX7Media *s = g_new0(SX7Media, 1);
    Clock *clk = clock_new(OBJECT(ms), "media-refclk");
    clock_set_hz(clk, 320000000);
    if (ms->ram_size != 2560 * MiB) {
        error_report("Expected shared SX7 RAM");
        exit(1);
    }
    s->entry = entry;
    s->display = entry == 0xabc00000;
    s->intc = s->display ? 0x19e80000 : 0x10010000;
    s->timer_base = s->display ? 0x19480000 : 0x10011000;
    s->clock = timer_new_ns(QEMU_CLOCK_VIRTUAL, media_tick, s);
    timer_mod(s->clock, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 200000);
    s->registers = sx7_registers();
#ifdef LUMO_SX7A_488
    s->low_ram = memory_region_get_ram_ptr(ms->ram);
#endif
#ifdef LUMO_SX7B_DRAW
    if (s->display) {
        s->video = sx7_backend("/objects/sx7video", MiB);
        s->led_page = (uint8_t *)memory_region_get_ram_ptr(ms->ram) + DIMMER_PAGE;
    }
#endif
    s->traced = g_hash_table_new(g_direct_hash, g_direct_equal);
    memory_region_init_alias(&s->dram, OBJECT(ms), "media.dram", ms->ram, 0, 256 * MiB);
    memory_region_add_subregion(get_system_memory(), 0, &s->dram);
    memory_region_init_alias(&s->upper, OBJECT(ms), "media.upper", ms->ram, 256 * MiB, 768 * MiB);
    memory_region_add_subregion(get_system_memory(), 0x40000000, &s->upper);
    memory_region_init_io(&s->io, OBJECT(ms), &media_ops, s, "media.io", 256 * MiB);
    memory_region_add_subregion(get_system_memory(), 0x10000000, &s->io);
    s->cpu = mips_cpu_create_with_clock(ms->cpu_type, clk, TARGET_BIG_ENDIAN);
    cpu_mips_irq_init_cpu(s->cpu);
    cpu_mips_clock_init(s->cpu);
    qemu_register_reset(media_reset, s);
}

static void display_init(MachineState *ms)
{
    media_init(ms, 0xabc00000);
}

static void decoder_init(MachineState *ms)
{
    media_init(ms, 0xacc00000);
}

static void display_machine(MachineClass *mc)
{
    mc->desc = "Experimental SX7 display core";
    mc->init = display_init;
    mc->default_cpu_type = MIPS_CPU_TYPE_NAME("24KEc");
    mc->default_ram_size = 2560 * MiB;
    mc->default_ram_id = "sx7.ram";
    mc->ignore_memory_transaction_failures = true;
}

static void decoder_machine(MachineClass *mc)
{
    display_machine(mc);
    mc->desc = "Experimental SX7 AV core";
    mc->init = decoder_init;
}

DEFINE_MACHINE("lumo-display", display_machine)
DEFINE_MACHINE("lumo-av", decoder_machine)
