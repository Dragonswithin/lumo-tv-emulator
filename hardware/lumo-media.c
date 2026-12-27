/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The display and AV processors of the SX7, as two QEMU machines.
 *
 * lumo-display starts at 0xabc00000 and lumo-av at 0xacc00000. sim/machine.py
 * runs each in a process of its own beside the ARM machine of lumo-sx7.c.
 * The three share memory and nothing else: the DRAM, the register page of
 * lumo-bus.h and the status page /objects/sx7video.
 *
 * This file owns the memory map, the interrupt controller, the order in
 * which a register access reaches the blocks, and the check that lets an
 * idle firmware loop sleep. The blocks are the headers included below. A
 * register that no block claims keeps the last value written, and LOG_UNIMP
 * lists the accesses. An address outside RAM and registers goes to the
 * ledger (lumo-nothing.h).
 *
 * Register accesses and media_tick() hold QEMU's global lock. The idle check
 * runs on the CPU thread. All periods use the virtual clock. A reset clears
 * the blocks and starts the firmware again, but keeps the shared memory.
 *
 * tools/build-engines.sh adds LUMO_SX7A_488 above for the M60-D1 only. */
#define LUMO_SX7B_DRAW 1
#include "qemu/osdep.h"
#include "hw/misc/lumo-bus.h"
#include "hw/misc/lumo-gates.h"
#include "hw/misc/lumo-otp.h"
#ifdef LUMO_SX7A_488
#include "hw/misc/lumo-pman-bus.h"
#include "qemu/units.h"
#include "hw/misc/lumo-nothing.h"
#endif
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
#include "hw/misc/lumo-audio-in.h"
#include "hw/misc/lumo-audio.h"
#include "hw/misc/lumo-avd.h"
#include "hw/misc/lumo-banks.h"
#include "hw/misc/lumo-feed.h"
#include "hw/misc/lumo-g2.h"
#include "hw/misc/lumo-media-wait.h"
#include "hw/misc/lumo-mpegdisp.h"
#include "hw/misc/lumo-source.h"
#include "hw/misc/lumo-vdsp.h"
#endif
#include "hw/misc/lumo-window.h"

typedef struct {
    MIPSCPU *cpu;
    uint32_t entry;
    uint16_t avbank[65536];
    bool display;
    uint32_t timer_base, intc, level;
    bool timer_pending;
    uint64_t next;
#ifdef LUMO_SX7A_488
    SX7Scan panel, processor;
    SX7Banks banks[2]; /* of processor A and B */
#else
    int64_t frame;
#endif
    QEMUTimer *clock;
    MemoryRegion dram, upper, bank, io;
    uint8_t *registers;
#ifdef LUMO_SX7B_DRAW
    uint8_t *led_page, *video;
    SX7Dimming dim[2];
#endif
#ifdef LUMO_SX7A_488
    SX7Capture capture; /* this and feed tick on the display core only */
    SX7Feed feed;
    SX7Avd avd; /* words stay NULL on the display core, also below */
    SX7Vdsp vdsp;
    SX7G2 g2;
    SX7MpegDisp playback; /* this and both audio parts tick on the AV core only */
    SX7AudioOut audio;
    SX7AudioIn audio_in;
    uint8_t *low_ram;
#ifdef LUMO_SX7A_488
    PmanMaster guard; /* the core's own accesses, under its security group */
    SX7Nothing nothing;
#endif
    uint32_t wait_pc;
    QEMUTimer *retry;
    bool probe_queued, after_irq, retry_queued;
    unsigned probe_delay;
#endif
    GHashTable *traced;
} SX7Media;

#include "hw/misc/lumo-panel.h"
#include "hw/misc/lumo-media-stats.h"
#include "hw/misc/lumo-media-timer.h"

static void media_reset(void *opaque)
{
    SX7Media *s = opaque;
    s->next = s->level = 0;
    s->timer_pending = false;
#ifdef LUMO_SX7A_488
    s->panel = (SX7Scan){0};
    s->processor = (SX7Scan){0};
    memset(s->banks, 0, sizeof(s->banks));
    memset(&s->capture, 0, sizeof(s->capture));
    s->feed = (SX7Feed){0};
    avd_stop(&s->avd);
    vdsp_run(&s->vdsp, false);
    g2_reset(&s->g2);
    s->playback = (SX7MpegDisp){0};
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    avd_tick(&s->avd, now);
    s->audio = (SX7AudioOut){.last = now, .sound = {.ram = s->low_ram, .page = s->video},
                             .optical = {.ram = s->low_ram, .page = s->video, .processor = s->avbank}};
    s->audio_in = (SX7AudioIn){.last = now, .ram = s->low_ram, .processor = s->avbank};
    s->wait_pc = s->probe_delay = 0;
    s->after_irq = false;
    timer_del(s->retry);
    window_reset(s->registers);
#endif
    cpu_reset(CPU(s->cpu));
    s->cpu->env.CP0_SegCtl2 = WINDOW_SEGMENTS;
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
    /* CP0 Compare runs the scheduler, independently from the peripheral
     * timer that drives callbacks. */
    uint64_t sources = s->timer_pending ? 1ULL << media_timer_input(s) : 0;
    bool compare = s->cpu->env.CP0_Cause & (1u << CP0Ca_TI);
    if (s->display) {
        sources |= compare;
        sources |= panel_pending(s);
    }
#ifdef LUMO_SX7A_488
    if (avd_pending(&s->avd)) {
        sources |= 1u << AVD_IRQ;
    }
    if (vdsp_pending(&s->vdsp)) {
        sources |= 1ULL << VDSP_IRQ;
    }
    if (g2_pending(&s->g2)) {
        sources |= 1u << G2_IRQ;
    }
    sources |= s->playback.latched;
    if (!s->display) {
        sources |= (uint64_t)compare << MEDIA_AV_COMPARE;
        sources |= aud_pending(&s->audio, s->registers);
    }
#endif
    uint32_t mbox = media_inbox(s);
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
        if (irq && !s->level) {
            media_count(s, MEDIA_RAISES);
        }
        cpu_mips_set_ripl(s->cpu, irq);
#ifdef LUMO_SX7A_488
        /* An interrupt woke the scheduler. Give its handler time to
         * return and check the loop once before the usual RAM poll.
         * This host optimization never asserts an interrupt. */
        if (irq && s->wait_pc) {
            s->after_irq = true;
        } else if (!irq && s->after_irq) {
            s->after_irq = false;
            int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
            timer_mod(s->retry, sx7a_after_ns(now, 24000));
        }
#endif
        s->level = irq;
        media_trace(s, s->intc + 0x118, false, irq);
    }
}

#ifdef LUMO_SX7A_488
/* Compare asserts and withdraws its input under the device lock. Cause.TI
 * already carries the new state. Re-evaluate all unmasked sources so
 * a pending lower priority input can take over before the next poll. */
static void media_compare(void *opaque, int line, int level)
{
    media_lines(opaque);
}

/* Bring decoded video and audio in both directions up to now. The frame
 * addresses take effect at a field boundary of channel 0. */
static bool media_playback(SX7Media *s, int64_t now)
{
    int64_t field = s->playback.next[0];
    bool raised = mpd_tick(&s->playback, s->registers, now);
    raised |= ain_tick(&s->audio_in, &s->audio, s->registers, s->video ? ain_source(s->video) : 0, now);
    raised |= aud_tick(&s->audio, s->registers, now);
    snd_volume(&s->audio.sound, s->avbank);
    snd_report(&s->audio.sound, s->registers, s->avbank);
    aud_report(&s->audio, s->registers);
    if (field && s->playback.next[0] != field) {
        int64_t period = mpd_period(s->registers, 0);
        avd_scan(&s->avd, (struct avd_scan){
            .luma = sx7_get(s->registers, MPD_PORT + MPD_LUMA, 4),
            .chroma = sx7_get(s->registers, MPD_PORT + MPD_CHROMA, 4),
            .blank = !s->playback.next[0] || sx7_get(s->registers, MPD_PORT + MPD_BLANK, 4),
            .field = !mpd_interlaced(s->registers, 0) ? AVD_FRAME :
                     mpd_bottom(s->registers, 0) ? AVD_FIELD_BOTTOM : AVD_FIELD_TOP,
            .past = {sx7_get(s->registers, MPD_PORT + MPD_LUMA + 4, 4),
                     sx7_get(s->registers, MPD_PORT + MPD_LUMA + 8, 4),
                     sx7_get(s->registers, MPD_PORT + MPD_LUMA + 12, 4)},
            .period = MIN(period, UINT32_MAX),
        });
    }
    return raised;
}

static void media_before_access(SX7Media *s, uint32_t reg)
{
    bool timer = reg - s->timer_base < 0x1c || reg - s->intc < 0x128;
    bool panel = s->display && sx7a_panel_register(reg, s->intc);
    /* A due lock can change which clocks feed this output edge. */
    bool input = s->display &&
                 (s->capture.rx.stable || s->capture.rx.acquire || s->feed.next) &&
                 (panel || sx7a_capture_register(reg, s->intc));
    bool sound = !s->display && (aud_register(reg) || ain_register(reg));
    if (!timer && !input && !panel && !sound) {
        return;
    }
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    bool arrived = timer && media_timer_tick(s, now);
    if (input && sx7a_capture_access(s, now)) {
        arrived = true;
    }
    if (panel && sx7a_panel_access(s, now)) {
        arrived = true;
    }
    if ((timer || sound) && !s->display && media_playback(s, now)) {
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
        s->probe_delay = s->wait_pc || s->retry_queued ? 0 : 4;
        s->wait_pc = 0;
    }
    s->retry_queued = false;
}

static void media_retry(void *opaque)
{
    SX7Media *s = opaque;
    if (!s->level && !s->wait_pc && !s->probe_queued && !s->probe_delay) {
        s->retry_queued = s->probe_queued = true;
        async_run_on_cpu(CPU(s->cpu), media_check_wait, RUN_ON_CPU_HOST_PTR(s));
    }
}
#endif

static void media_tick(void *opaque)
{
    SX7Media *s = opaque;
#ifdef LUMO_SX7A_488
    pman_master_sync(&s->guard);
    if (s->video) {
        sx7a_reference_clock((SX7ClockPace *)(s->video + SX7A_REFERENCE));
    }
#endif
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    media_timer_tick(s, now);
    if (s->display) {
        panel_tick(s, now);
#ifdef LUMO_SX7B_DRAW
        dimmer_tick(s->dim, s->registers, s->led_page, now);
        dimmer_report(s->dim, s->video);
#endif
    }
#ifdef LUMO_SX7A_488
    if (!s->display) {
        avd_tick(&s->avd, now);
        media_playback(s, now);
    }
#endif
    media_lines(s);
#ifdef LUMO_SX7A_488
    if (s->probe_delay) {
        s->probe_delay--;
    } else if (!s->probe_queued && (s->wait_pc || !s->level)) {
        s->probe_queued = true;
        async_run_on_cpu(CPU(s->cpu), media_check_wait, RUN_ON_CPU_HOST_PTR(s));
    }
    int64_t wake = media_timer_deadline(s, now);
    if (wake > now) {
        if (s->display) {
            wake = sx7a_panel_deadline(s, now, wake);
        } else {
            wake = avd_deadline(&s->avd, now, wake);
            wake = mpd_deadline(&s->playback, now, wake);
            wake = aud_deadline(&s->audio, s->registers, now, wake);
            wake = ain_deadline(&s->audio_in, s->registers, wake);
        }
        timer_mod(s->clock, wake);
    }
#else
    timer_mod(s->clock, now + 200000);
#endif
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
    /* A high byte or halfword reads the same live timer and interrupt
     * sources as the low lane, even after a write to the backing page. */
    uint32_t word = reg;
#ifdef LUMO_SX7A_488
    word &= ~3u;
#endif
    unsigned shift = 8 * (reg - word);
    if (word == s->timer_base + 4) {
        value = ~(uint32_t)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / 5) >> shift;
    }
    if (word == s->timer_base + 0x18) {
        value = (s->timer_pending ? (s->display ? 1u : 2u) : 0) >> shift;
    }
    if (word == s->intc + 0x120 || word == s->intc + 0x124) {
        value = media_pending(s) >> (word == s->intc + 0x120 ? 32 : 0);
        value >>= shift;
    }
    media_message(s, reg, size, false, value);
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
#ifdef LUMO_SX7A_488
    if (pman_write(reg, size, value)) {
        pman_master_sync(&s->guard);
        return;
    }
#endif
    uint32_t data = value;
    media_message(s, reg, size, true, data);
    av_access(s, reg, size, true, &data);
#ifdef LUMO_SX7A_488
    if (s->display && size == 1) {
        data = sx7a_receiver_write(s, reg, data);
    }
    sx7a_overlay_write(s->video, s->registers, s->display ? GATES_DISPLAY : GATES_AV,
                       reg, size, data);
    if (g2_fixed(reg)) {
        return;
    }
#endif
    sx7_put(s->registers, reg, size, data);
#ifdef LUMO_SX7A_488
    if (!s->display && size == 4 && (reg == AVD_MAILBOX || reg == AVD_DOORBELL)) {
        avd_tick(&s->avd, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    if (size == 4 && (avd_write(&s->avd, sx7_get(s->registers, AVD_CONTROL, 4), reg, data) ||
                      vdsp_write(&s->vdsp, reg, data) || g2_write(&s->g2, reg, data))) {
        media_lines(s);
    }
    if (!s->display) {
        mpd_ack(&s->playback, reg, data);
        if (size == 4) {
            ain_write(&s->audio_in, s->registers, reg, data);
            if (aud_write(&s->audio, s->registers, reg, data)) {
                media_lines(s);
            }
        }
    }
    if (s->display) {
        if (reg == SX7A_HPD_PORT && size == 1) {
            sx7a_monitor_hpd(s, data);
        }
        banks_write(&s->banks[0], s->registers, PROC_A, reg);
        banks_write(&s->banks[1], s->registers, PROC_B, reg);
    }
    if (reg - s->intc < 0x100) {
        media_lines(s); /* priority change while an input is pending */
    }
#endif
#ifdef LUMO_SX7B_DRAW
    if (s->display && reg - DIMMER_PORT < 2 * DIMMER_STRIDE) {
        dimmer_write(s->dim, s->registers, reg, size, data, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
#endif
    if ((reg & ~3u) == media_reload(s) || (reg & ~3u) == media_reload(s) + 8) {
        media_timer_program(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
    }
    bool timer_clear = media_timer_ack(s, reg, data);
    if (s->display && panel_write(s, reg, data)) {
        media_lines(s);
    } else if (timer_clear || reg - SX7_AV_INBOX < 48 || reg - (s->intc + 0x100u) < 8 ||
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

#ifdef LUMO_SX7A_488
static uint32_t media_guard_pc(const uint64_t *at)
{
    return at[0];
}

/* The ranges of hardware/lumo-window.h. Below 0x60000000 the RAM file has
 * the same order as the physical addresses. */
static void media_guard_init(MachineState *ms, SX7Media *s)
{
    static const PmanWindow windows[] = {
        {0, 0, WINDOW_LOWER_BYTES, 0},
        {WINDOW_UPPER, WINDOW_LOWER_BYTES, WINDOW_UPPER_BYTES, WINDOW_LOWER_BYTES},
        {WINDOW_BANK, WINDOW_BANK, WINDOW_BANK_BYTES, WINDOW_BANK_RAM},
    };
    pman_attach(s->registers, s->video, pman_clock_ms);
    pman_master_init(&s->guard, OBJECT(ms), s->display ? PMAN_DISPLAY_CPU : PMAN_AV_CPU,
                     windows, ARRAY_SIZE(windows), s->low_ram, media_guard_pc, true);
    ledger_attach(s->video, pman_clock_ms);
    nothing_init(&s->nothing, OBJECT(ms), &s->guard);
}
#endif

static void media_init(MachineState *ms, uint32_t entry)
{
    SX7Media *s = g_new0(SX7Media, 1);
    Clock *clk = clock_new(OBJECT(ms), "media-refclk");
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
    clock_set_hz(clk, media_core_hz(s));
    s->low_ram = memory_region_get_ram_ptr(ms->ram);
    s->retry = timer_new_ns(QEMU_CLOCK_VIRTUAL, media_retry, s);
#else
    clock_set_hz(clk, 320000000);
#endif
#ifdef LUMO_SX7B_DRAW
    /* Older launchers only supplied this page to the display CPU. */
    if (s->display || object_resolve_path("/objects/sx7video", NULL)) {
        s->video = sx7_backend("/objects/sx7video", MiB);
        sx7_put(s->video, media_base(s), 4, SX7_MEDIA_V1);
#ifdef LUMO_SX7A_488
        sx7_put(s->video, s->display ? GATES_DISPLAY : GATES_AV, 4, GATES_V1);
        if (!s->display) {
            uint32_t *words = (uint32_t *)(s->video + AVD_PAGE);
            s->avd.words = s->vdsp.words = words;
            s->g2 = (SX7G2){words, (uint32_t *)(s->registers + (G2_STATE & (SX7_IO_BYTES - 1)))};
        }
#endif
    }
    if (s->display) {
        s->led_page = (uint8_t *)memory_region_get_ram_ptr(ms->ram) + DIMMER_PAGE;
    }
#endif
    s->traced = g_hash_table_new(g_direct_hash, g_direct_equal);
    memory_region_init_alias(&s->dram, OBJECT(ms), "media.dram", ms->ram, 0, WINDOW_LOWER_BYTES);
    memory_region_add_subregion(get_system_memory(), 0, &s->dram);
    memory_region_init_alias(&s->upper, OBJECT(ms), "media.upper", ms->ram,
                             WINDOW_LOWER_BYTES, WINDOW_UPPER_BYTES);
    memory_region_add_subregion(get_system_memory(), WINDOW_UPPER, &s->upper);
    memory_region_init_alias(&s->bank, OBJECT(ms), "media.bank", ms->ram,
                             WINDOW_BANK_RAM, WINDOW_BANK_BYTES);
    memory_region_add_subregion(get_system_memory(), WINDOW_BANK, &s->bank);
#ifdef LUMO_SX7A_488
    if (s->video) {
        media_guard_init(ms, s);
    }
#endif
    memory_region_init_io(&s->io, OBJECT(ms), &media_ops, s, "media.io", 256 * MiB);
    memory_region_add_subregion(get_system_memory(), 0x10000000, &s->io);
    s->cpu = mips_cpu_create_with_clock(ms->cpu_type, clk, TARGET_BIG_ENDIAN);
    cpu_mips_irq_init_cpu(s->cpu);
#ifdef LUMO_SX7A_488
    s->cpu->env.veic_timer = qemu_allocate_irq(media_compare, s, 0);
#endif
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
