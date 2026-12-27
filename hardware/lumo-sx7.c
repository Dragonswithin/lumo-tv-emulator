/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Experimental Sigma TRIX-SX7 machine for an isolated QEMU build.
 * tools/build-engines.sh selects the board at compile time: LUMO_SX7A_488
 * for the M60-D1 main board (its RAM map, SX7 model word and M60-D1
 * peripherals) or LUMO_SX7B_BOARD for the SX7B comparison board. */
#include "qemu/osdep.h"
#include "hw/misc/lumo-bus.h"
#include "hw/misc/lumo-polls.h"
#include "hw/misc/lumo-markers.h"
#include "hw/misc/lumo-otp.h"
#include "hw/misc/lumo-turing.h"
#include "qapi/error.h"
#include "qemu/units.h"
#include "qemu/log.h"
#include "qemu/fifo8.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/notify.h"
#include "qemu/processor.h"
#include "qemu/rcu.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "hw/core/irq.h"
#include "hw/core/boards.h"
#include "hw/core/loader.h"
#include "hw/core/sysbus.h"
#include "hw/core/qdev-properties.h"
#include "system/block-backend.h"
#include "hw/arm/boot.h"
#include "hw/arm/machines-qom.h"
#include "hw/cpu/a9mpcore.h"
#include "hw/char/serial-mm.h"
#include "chardev/char-fe.h"
#include "system/system.h"
#include "system/blockdev.h"
#include "hw/usb/hcd-ehci.h"
#include "hw/usb/xhci.h"
#include "hw/sd/sdhci.h"
#include "hw/sd/sd.h"
#include "system/address-spaces.h"
#include "target/arm/cpu-qom.h"
#include "hw/misc/lumo-utgard.h"
#include "hw/misc/lumo-mcu.h"
#include "hw/misc/lumo-2d.h"
#ifdef LUMO_SX7A_488
#include "hw/misc/lumo-dcsn.h"
#include "hw/misc/lumo-nothing.h"
#include "hw/misc/lumo-pman-bus.h"
#include "hw/misc/lumo-uncached.h"
#endif
#ifdef LUMO_SX7B_DRAW
uint8_t *sx7b_observation_page;
/* Set only when the host opts in before boot (SX7A_TLS_ACTIVE == 1). */
uint8_t *sx7a_tls_page;
SX7BMarker sx7b_markers[SX7B_MARKER_LIMIT];
unsigned sx7b_marker_count;
unsigned sx7a_turing_offset[4];
#include "hw/misc/lumo-amp.h"
#include "hw/misc/lumo-frcx.h"
#include "hw/misc/lumo-frcx-reset.h"
#include "hw/misc/lumo-gates.h"
#include "hw/misc/lumo-gmac.h"
#include "hw/misc/lumo-light.h"
#include "hw/misc/lumo-retimer.h"
#include "hw/misc/lumo-slot.h"
#include "hw/misc/lumo-tsp.h"
#include "hw/misc/lumo-usb.h"
#endif

#define PRIVATE_BASE 0xf2100000u
#define IO_BASE 0xf0000000u
#define MEDIA_RUN 0xf500ee80u   /* a one lets a unit run: bit 15 for the 2D engine */
#define MEDIA_RUN_BITS 0x60u    /* the two MIPS cores */
#define EXTERNAL_IRQS 160

/* The bus masters of this process that reach RAM through QEMU. */
enum { GUARD_ARM, GUARD_ARM_SECURE, GUARD_USB, GUARD_SDIO, GUARD_MASTERS };

typedef struct {
    QEMUTimer *tick;
#ifdef LUMO_SX7A_488
    int64_t tick_due;
#endif
    QEMUTimer *mailbox;
    SX7Controller controller;
#ifdef LUMO_SX7A_488
    SX7Tsp tsp;
#endif
    uint8_t *ram, *pool; /* start of RAM, and of the 2D engine's surfaces */
    bool unhandled_2d;
    int64_t i2c_due[4];
#ifdef LUMO_SX7A_488
    SX7Scan picture, menu; /* the two rasters behind interrupt 116 */
    SX7Latches latches[2];
    PmanMaster guard[GUARD_MASTERS]; /* the memory guard, see sx7_guard_init */
    SX7Nothing nothing;
    AddressSpace usb;
#else
    int64_t vblank;
#endif
    uint32_t mode, reload, pending, masked;
    CharFrontend uart;
    Fifo8 rx;
    uint32_t uart_control;
    MemoryRegion io, sys, sram, bank[4];
    qemu_irq irq[EXTERNAL_IRQS];
    uint8_t *registers;
#ifdef LUMO_SX7B_DRAW
    uint8_t *video;
    uint32_t lamp;
    SX7Amp amp;
    SX7ATuring turing;
    SX7Frcx frcx;
    SX7GMAC ethernet;
    SX7Light light;
    SX7Retimer retimer;
#endif
    GHashTable *traced;
    struct arm_boot_info info;
} SX7;

#ifdef LUMO_SX7A_488
#include "hw/misc/lumo-gpio.h"
#endif
#include "hw/misc/lumo-i2c.h"
#include "hw/misc/lumo-blend.h"

static void trace_access(SX7 *soc, uint32_t reg, bool write, uint32_t value)
{
    if (!qemu_loglevel_mask(LOG_UNIMP)) {
        return;
    }
    gpointer key = GUINT_TO_POINTER(reg * 2 + write);
    unsigned n = GPOINTER_TO_UINT(g_hash_table_lookup(soc->traced, key));
    if (n < 4 || n == 64 || n == 1024 || n == 65536) {
        qemu_log_mask(LOG_UNIMP, "%c %08x %08x (%u)\n", write ? 'W' : 'R', reg, value, n);
    }
    if (n <= 65536) {
        g_hash_table_insert(soc->traced, key, GUINT_TO_POINTER(n + 1));
    }
}

#define CLOCK_BASE 0xf5027000
#define CLOCK_IRQ (57 - 32)
#define NS_PER_TICK 5

#ifdef LUMO_SX7A_488
/* Bring every master and the three interrupt lines up to date with the
 * hubs. Other processes can write the tables and record accesses too. */
static void sx7_guard_update(SX7 *s)
{
    static const unsigned line[PMAN_HUBS] = {52 - 32, 53 - 32, 96 - 32};
    for (unsigned i = 0; i < GUARD_MASTERS; i++) {
        pman_master_sync(&s->guard[i]);
    }
    for (unsigned hub = 0; hub < PMAN_HUBS; hub++) {
        qemu_set_irq(s->irq[line[hub]], pman_pending(hub));
    }
}
#endif

static const uint32_t display_mail[] = {0xf94c0030, 0xf94c0034, 0xf94c00dc, 0xf94c00e0};
static const uint32_t av_mail[] = {0xf0014034, 0xf0014038, 0xf00140e0, 0xf00140e4};

static void mail_tick(void *opaque)
{
    SX7 *s = opaque;
    int64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
    for (unsigned i = 0; i < ARRAY_SIZE(display_mail); ++i) {
        uint32_t value = sx7_get(s->registers, display_mail[i], 4);
        qemu_set_irq(s->irq[45 - 32 + i], value >> 31);
        value = sx7_get(s->registers, av_mail[i], 4);
        qemu_set_irq(s->irq[i], value >> 31);
    }
#ifdef LUMO_SX7B_DRAW
    if (s->controller.link) {
        uint32_t lamp = qatomic_load_acquire(&s->controller.link->lamp);
        if (s->lamp != lamp) {
            s->lamp = lamp;
            sx7_put(s->registers, 0xf500e8b9, 1, lamp & 255u);
        }
    }
#endif
    controller_irq(&s->controller, s->irq);
#ifdef LUMO_SX7A_488
    sx7_guard_update(s);
    core_speed_tick();
    if (s->controller.link) {
        const SX7ClockPace *ref = &s->controller.link->sync;
        sx7a_forward_clock((SX7ClockPace *)(s->video + SX7A_REFERENCE), ref);
        sx7a_reference_clock(ref);
        uint32_t lines = qatomic_load_acquire(&s->controller.link->hdmi);
        sx7a_ddc_mirror(s->video, lines, s->controller.link->ddc);
        if (frcx_reset_line(&s->frcx, qatomic_read(&s->controller.link->ports), s->video, now)) {
            frcx_report(&s->frcx, s->video);
            sx7_put(s->video, SX7A_HDMI5_DISPLAY, 4, 0);
        }
    }
#endif
    i2c_tick(s, now);
    blend_tick(s, now);
#ifdef LUMO_SX7A_488
    int64_t wake = sx7a_after_ns(now, SX7A_POLL_NS);
    wake = sx7a_earlier(now, wake, s->picture.next);
    wake = sx7a_earlier(now, wake, s->menu.next);
    if (wake > now) {
        timer_mod(s->mailbox, sx7a_i2c_deadline(s, now, wake));
    }
#else
    timer_mod(s->mailbox, now + 200000);
#endif
}

#ifdef LUMO_SX7A_488
#include "hw/misc/lumo-arm-timer.h"
#else
static void tick(void *opaque)
{
    SX7 *s = opaque;
    s->pending |= 2;
    if (!(s->masked & 2)) {
        qemu_irq_raise(s->irq[CLOCK_IRQ]);
    }
    if ((s->mode & 3) == 3 && s->reload) {
        timer_mod(s->tick, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)s->reload * NS_PER_TICK);
    }
}

static void timer_write(SX7 *s, uint32_t off, uint32_t value)
{
    switch (off) {
    case 0xc:
        s->reload = value;
        break;
    case 0x14:
        s->mode = value;
        timer_del(s->tick);
        if ((s->mode & 1) && s->reload) {
            timer_mod(s->tick, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + (int64_t)s->reload * NS_PER_TICK);
        }
        break;
    case 0x18:
        s->pending &= ~value;
        if (!(s->pending & 2)) {
            qemu_irq_lower(s->irq[CLOCK_IRQ]);
        }
        break;
    case 0x1c:
        s->masked = value;
        if (s->masked & 2) {
            qemu_irq_lower(s->irq[CLOCK_IRQ]);
        }
        break;
    }
}
#endif

static uint64_t sx7_read(void *opaque, hwaddr offset, unsigned size)
{
    SX7 *s = opaque;
    uint32_t reg = IO_BASE + offset;
#ifdef LUMO_SX7A_488
    sx7a_mixer_access(s, reg);
    sx7a_i2c_access(s, reg);
#endif
    uint32_t value = sx7_get(s->registers, reg, size);
    unsigned cpu = current_cpu ? current_cpu->cpu_index : 4;
    sx7a_count_poll(sx7a_tls_page, reg, cpu);
    value |= sx7a_turing_access(&s->turing, sx7a_tls_page, reg, size, false, cpu);
#ifdef LUMO_SX7A_488
    if (reg - SX7_OTP_ARM < 0x40) {
        sx7_otp_read(s->video, reg - SX7_OTP_ARM, current_cpu ? current_cpu->cpu_index : 5, size);
    }
#endif
#ifdef LUMO_SX7B_DRAW
    if (reg == I2C_BASE + (AMP_PORT << 12) + 8 && size == 1 && s->amp.active && (s->amp.address & 1)) {
        return amp_pop(&s->amp);
    }
#endif
#ifdef LUMO_SX7A_488
    /* M60-D1 peripherals: the FRC bridge, the light sensor and the
     * controller's own view of its bridge registers. */
    if (reg == I2C_BASE + (FRCX_PORT << 12) + 8 && size == 1 && frcx_reading(&s->frcx)) {
        return frcx_pop(&s->frcx);
    }
    if (reg == I2C_BASE + (LIGHT_PORT << 12) + 8 && size == 1 && s->light.reading) {
        return light_pop(&s->light, s->video);
    }
    if (reg == I2C_BASE + (RETIMER_PORT << 12) + 8 && size == 1 && s->retimer.reading) {
        return retimer_pop(&s->retimer, s->video);
    }
    if (s->controller.link && size == 1 && reg >= MCU_BASE && reg <= MCU_BASE + MCU_RUNNING) {
        uint8_t byte;
        if (controller_read(s->controller.link, reg - MCU_BASE, &byte)) {
            value = byte;
        }
    }
#endif
    if (s->controller.link && reg >= MCU_BASE + 0x30 && reg + size <= MCU_BASE + 0x40) {
        value = 0;
        for (unsigned i = 0; i < size; i++) {
            uint8_t byte = qatomic_read(&s->controller.link->rx[reg - MCU_BASE - 0x30 + i]);
            value |= (uint32_t)byte << (8 * i);
        }
    }
    if (reg == 0xf5021488 || reg == 0xf5023488 || reg == 0xf503b488) {
        uint32_t state = sx7_get(s->registers, reg - 4, 4);
        uint32_t pending = (~(state >> 16) & 0xffffu) | 0x8000u;
        return pending & -pending;
    }
#ifdef LUMO_SX7A_488
    if (s->ethernet.link && reg - LAN_BASE < 0x2000 && size == 4) {
        return sx7_lan_access(&s->ethernet, reg, 0, false);
    }
#endif
    if (reg == 0xf5030014) {
        return 0xffff; /* MDIO bus pulled high, no physical PHY or network */
    }
    uint32_t word = reg;
#ifdef LUMO_SX7A_488
    word &= ~3u;
#endif
    unsigned shift = 8 * (reg - word);
    if (word == CLOCK_BASE + 4) {
        return ~(uint32_t)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / NS_PER_TICK) >> shift;
    }
    if (word == CLOCK_BASE + 0x18) {
#ifdef LUMO_SX7A_488
        arm_timer_sync(s, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL));
#endif
        return s->pending >> shift;
    }
    trace_access(s, reg, false, value);
    return value;
}

/* Three memory channels. The simulator treats calibration and command
 * submission as instantaneous. No analogue timing or error injection. */
static uint32_t dram_write(SX7 *s, uint32_t reg, uint32_t data)
{
    uint32_t base = reg & ~0xfffu;
    uint32_t off = reg & 0xfff;
    switch (off) {
    case 4:
        sx7_put(s->registers, base + 8, 4, (data & 7) == 2 ? 3 : (data & 7));
        break;
    case 0x40:
        return data & 0x7fffffffu; /* command buffer no longer busy */
    case 0x44:
        sx7_put(s->registers, base + 0x48, 4, data & 1 ? 3 : 0);
        break;
    case 0x4c:
        if (data & 1) {
            uint32_t key = base + 0x484;
            uint32_t training = sx7_get(s->registers, key, 4);
            sx7_put(s->registers, key, 4, training | (2u << 16));
        }
        break;
    case 0x404:
        if (data & 3) {
            sx7_put(s->registers, base + 0x410, 4, 0x27);
        }
        break;
    case 0x40c:
        return data & ~1u;
    case 0x484:
        return data | (~data << 16);
    }
    return data;
}

static void sx7_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    SX7 *s = opaque;
    uint32_t reg = IO_BASE + offset;
#ifdef LUMO_SX7A_488
    sx7a_mixer_access(s, reg);
    sx7a_i2c_access(s, reg);
#endif
    unsigned cpu = current_cpu ? current_cpu->cpu_index : 5;
    value &= ~(uint64_t)sx7a_turing_access(&s->turing, sx7a_tls_page, reg, size, true, cpu);
#ifdef LUMO_SX7A_488
    if (reg - SX7_OTP_ARM < 0x40) {
        bool handled = sx7_otp_write(s->registers, s->video, reg, SX7_OTP_ARM,
                                     cpu, size, value);
        sx7a_turing_otp(&s->turing, sx7a_tls_page, cpu);
        if (handled) {
            return;
        }
    }
    if (pman_write(reg, size, value)) {
        sx7_guard_update(s);
        trace_access(s, reg, true, value);
        return;
    }
#endif
    if (s->controller.link && reg >= MCU_BASE && reg < MCU_BASE + 0x20) {
        for (unsigned i = 0; i < size; i++) {
            controller_write(s->controller.link, reg - MCU_BASE + i, value >> (8 * i));
        }
    }
#ifdef LUMO_SX7A_488
    if (s->ethernet.link && reg - LAN_BASE < 0x2000 && size == 4) {
        sx7_lan_access(&s->ethernet, reg, value, true);
        return;
    }
#endif
    if (reg == 0xf5030010 || reg == 0xf5031000) {
        value &= ~1u; /* finish the MDIO transaction or MAC DMA reset */
    }
    if (reg == 0xf500e940 || reg == 0xf500e94f || reg == 0xf500e9bf || reg == 0xf500e9b0 ||
        reg == 0xf5020ff0 || reg == 0xf5022ff0 || reg == 0xf503aff0) {
        /* Provisional self-clearing strobe during early clock programming. */
        value &= ~1u;
    }
    if ((reg & 0xffffd000u) == 0xf5021000u || (reg & 0xfffff000u) == 0xf503b000u) {
        value = dram_write(s, reg, value);
    }
    if (reg - CLOCK_BASE < 32) {
#ifdef LUMO_SX7A_488
        arm_timer_write(s, reg - CLOCK_BASE, value, size);
#else
        timer_write(s, reg - CLOCK_BASE, value);
#endif
    }
    value = i2c_write(s, reg, value);
#ifdef LUMO_SX7A_488
    value = gpio_write(s, reg, size, value);
    /* Even a single nine-clock transfer can finish before the next
     * mailbox poll. Never postpone an earlier mixer or bus deadline. */
    uint32_t off = reg - I2C_BASE;
    unsigned port = off >> 12;
    if (port < I2C_PORTS && !(off & 4095) && s->i2c_due[port]) {
        timer_mod_anticipate_ns(s->mailbox, s->i2c_due[port]);
    }
#endif
    /* Process the clear strobes before retaining the new control
     * bytes in the register file. */
    blend_write(s, reg, value);
    trace_access(s, reg, true, value);
#ifdef LUMO_SX7A_488
    sx7a_overlay_write(s->video, s->registers, GATES_ARM, reg, size, value);
    uint32_t media = sx7_get(s->registers, MEDIA_RUN, 4);
#endif
    sx7_put(s->registers, reg, size, value);
#ifdef LUMO_SX7A_488
    if (media & ~sx7_get(s->registers, MEDIA_RUN, 4) & MEDIA_RUN_BITS) {
        ledger_refused(PMAN_ARM, REFUSED_HALT, media); /* the MIPS processes go on */
    }
    if (tsp_write(&s->tsp, s->registers, s->ram, reg)) {
        for (unsigned dma = 0; dma < TSP_PORTS; dma++) {
            qemu_set_irq(s->irq[TSP_DMA_IRQ + dma], tsp_dma_pending(s->registers, dma));
        }
    }
#endif
    if (reg == BLIT_BASE + 0x24 && size == 4 && (value & 0x80000000u)) {
        uint32_t words[0xe4 / 4 + 1] = {0};
        for (unsigned i = 0x24 / 4; i < ARRAY_SIZE(words); i++) {
            words[i] = sx7_get(s->registers, BLIT_BASE + 4 * i, 4);
        }
#ifdef LUMO_SX7A_488
        uint64_t bytes = 0;
        /* The driver clears this bit and sets it again to reset the engine.
         * Bit 2 of 0xf500e928 is its power, but the stock system draws
         * without ever setting it, so the value at power-on is not known. */
        bool running = sx7_get(s->registers, MEDIA_RUN, 4) & 0x8000;
        bool completed = running && sx7_blit(s->pool, words, &bytes);
        if (!running) {
            ledger_refused(PMAN_ARM, REFUSED_STOPPED, words[0x24 / 4]);
        }
        if (completed) {
            sx7a_graphics_bytes(SX7A_BLIT_BYTES, bytes);
        }
        /* Append separate 2D counts after the existing Mali stage counters. */
        sx7a_gpu_add(6 + SX7_STAGES + !completed, 1);
#else
        bool completed = blit(s->pool, words);
#endif
        if (!completed && !s->unhandled_2d) {
            s->unhandled_2d = true;
            warn_report("Unsupported SX7 2D command");
        }
    }
    if (reg - 0xf94c0030u < 8 || reg - 0xf94c00dcu < 8 ||
        reg - 0xf0014034u < 8 || reg - 0xf00140e0u < 8) {
        mail_tick(s);
    }
}

static int sx7_uart_space(void *opaque)
{
    SX7 *s = opaque;
    return fifo8_num_free(&s->rx);
}

static void sx7_uart_rx(void *opaque, const uint8_t *buf, int size)
{
    SX7 *s = opaque;
    fifo8_push_all(&s->rx, buf, size);
}

static uint64_t sx7_uart_read(void *opaque, hwaddr offset, unsigned size)
{
    SX7 *s = opaque;
    trace_access(s, 0xf0012000 + offset, false, s->uart_control);
    if (offset == 0) {
        return (s->uart_control & 0xffff) | (1u << 26) | (1u << 22)
               | (fifo8_is_empty(&s->rx) ? 0 : (1u << 24));
    }
    if (offset == 4 && !fifo8_is_empty(&s->rx)) {
        uint8_t byte = fifo8_pop(&s->rx);
        qemu_chr_fe_accept_input(&s->uart);
        return byte;
    }
    return 0;
}

static void sx7_uart_write(void *opaque, hwaddr offset, uint64_t value, unsigned size)
{
    SX7 *s = opaque;
    if (offset == 4) {
        uint8_t byte = value;
        qemu_chr_fe_write_all(&s->uart, &byte, 1);
        return;
    }
    trace_access(s, 0xf0012000 + offset, true, value);
    if (offset == 0) {
        s->uart_control = value;
    }
}

static const MemoryRegionOps sx7_uart_ops = {
    .read = sx7_uart_read,
    .write = sx7_uart_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
};

#ifdef LUMO_SX7A_488
static uint32_t sx7_ledger_pc(void *opaque)
{
    return pman_master_pc(opaque);
}

/* Enter the block of a register that an ARM core uses into the ledger, and how its page is mapped if that is wrong. */
static void sx7_ledger(SX7 *s, hwaddr offset, bool write, MemTxAttrs attrs)
{
    if (current_cpu) {
        ledger_register(PMAN_ARM, IO_BASE + offset, write, sx7_ledger_pc, &s->guard[GUARD_ARM]);
        if (attrs.requester_id == MEMORY_CACHED || attrs.requester_id == MEMORY_BUFFERED) {
            ledger_mapped(PMAN_ARM, IO_BASE + offset, write, sx7_ledger_pc(&s->guard[GUARD_ARM]));
        }
    }
}

/* Stop the normal world at a register page of secure code. */
static bool sx7_refused(SX7 *s, hwaddr offset, bool write, MemTxAttrs attrs)
{
    uint32_t reg = IO_BASE + offset, *page = (uint32_t *)(s->registers + (DCSN_BASE - IO_BASE));
    if (attrs.secure || attrs.debug || !current_cpu || !dcsn_secure_only(reg, write)) {
        return false;
    }
    dcsn_refuse(page, reg, write);
    ledger_secure(PMAN_ARM, reg, write, sx7_ledger_pc(&s->guard[GUARD_ARM]));
    qemu_set_irq(s->irq[DCSN_IRQ - 32], dcsn_pending(page));
    return true;
}
#endif

/* Every register access takes QEMU's global lock, except the free-running
 * counter. Linux reads it about 35,000 times a second, from all four cores.
 * It is the virtual clock itself, which any thread may read. */
static MemTxResult sx7_io_read(void *opaque, hwaddr offset, uint64_t *value, unsigned size, MemTxAttrs attrs)
{
    if (offset == CLOCK_BASE + 4 - IO_BASE && size == 4) {
        *value = ~(uint32_t)(qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) / NS_PER_TICK);
        return MEMTX_OK;
    }
    BQL_LOCK_GUARD();
#ifdef LUMO_SX7A_488
    if (sx7_refused(opaque, offset, false, attrs)) {
        *value = 0;
        return MEMTX_OK;
    }
    sx7_ledger(opaque, offset, false, attrs);
#endif
    *value = sx7_read(opaque, offset, size);
    return MEMTX_OK;
}

static MemTxResult sx7_io_write(void *opaque, hwaddr offset, uint64_t value, unsigned size, MemTxAttrs attrs)
{
    BQL_LOCK_GUARD();
#ifdef LUMO_SX7A_488
    if (sx7_refused(opaque, offset, true, attrs)) {
        return MEMTX_OK;
    }
    sx7_ledger(opaque, offset, true, attrs);
#endif
    sx7_write(opaque, offset, value, size);
#ifdef LUMO_SX7A_488
    if (offset >= DCSN_BASE - IO_BASE && offset < DCSN_BASE + 0x1000 - IO_BASE) {
        SX7 *s = opaque;
        uint32_t *page = (uint32_t *)(s->registers + (DCSN_BASE - IO_BASE));
        dcsn_written(page, offset - (DCSN_BASE - IO_BASE), value);
        qemu_set_irq(s->irq[DCSN_IRQ - 32], dcsn_pending(page));
    }
#endif
    return MEMTX_OK;
}

static const MemoryRegionOps sx7_ops = {
    .read_with_attrs = sx7_io_read,
    .write_with_attrs = sx7_io_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 }, /* LDRD and STRD arrive as two words */
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

static void sx7_ram(SX7 *s, MachineState *ms, unsigned i, uint64_t addr, uint32_t off, uint32_t size)
{
    memory_region_init_alias(&s->bank[i], OBJECT(ms), "sx7.dram", ms->ram, off, size);
    memory_region_add_subregion(get_system_memory(), addr, &s->bank[i]);
}

static BlockBackend *sx7_storage(SX7 *s)
{
    DeviceState *host = qdev_new(TYPE_SYSBUS_SDHCI);
#ifdef LUMO_SX7A_488
    object_property_set_link(OBJECT(host), "dma", OBJECT(&s->guard[GUARD_SDIO].root), &error_fatal);
#endif
    sysbus_realize_and_unref(SYS_BUS_DEVICE(host), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(host), 0, 0xfb00a000);
    sysbus_connect_irq(SYS_BUS_DEVICE(host), 0, s->irq[62 - 32]);
    DriveInfo *image = drive_get(IF_SD, 0, 0);

#ifdef LUMO_SX7A_488
    sx7_silent_slot(0xfb00c000, s->irq[59 - 32]);
#else
    sysbus_create_simple(TYPE_SYSBUS_SDHCI, 0xfb00c000, s->irq[59 - 32]);
#endif
    if (!image) {
        error_report("SX7 needs the emulated boot card");
        exit(1);
    }
    {
        DeviceState *card = qdev_new(TYPE_EMMC);
        qdev_prop_set_uint8(card, "boot-config", 8);
        qdev_prop_set_uint64(card, "boot-partition-size", 2 * MiB);
        qdev_prop_set_uint64(card, "rpmb-partition-size", 512 * KiB);
        qdev_prop_set_drive_err(card, "drive", blk_by_legacy_dinfo(image), &error_fatal);
        qdev_realize_and_unref(card, qdev_get_child_bus(host, "sd-bus"), &error_fatal);
    }
    return blk_by_legacy_dinfo(image);
}

#ifdef LUMO_SX7A_488
/* Set the port count and register layout on the class. EHCI computes
 * HCSPARAMS and the size of the port register bank before device
 * realization. Each controller block starts at its glue base with the
 * capability registers at +0x100 and a 0x40 CAPLENGTH. The stock loader
 * reads PORTSC1 directly at glue base +0x184 to decide whether to run
 * its power-on USB update, so the layout must match the chip. */
#define SX7_EHCI "lumo-sx7a-ehci"
#define SX7_EHCI0 0xf502f000
#define SX7_EHCI1 0xfb008000
static void sx7a_ehci_class_init(ObjectClass *klass, const void *data)
{
    SysBusEHCIClass *sec = SYS_BUS_EHCI_CLASS(klass);
    sec->portnr = 1;
    sec->capsbase = 0x100;
    sec->opregbase = 0x140;
}

static const TypeInfo sx7a_usb_types[] = {
    {
        .name = SX7_EHCI,
        .parent = TYPE_PLATFORM_EHCI,
        .class_init = sx7a_ehci_class_init,
    },
};
DEFINE_TYPES(sx7a_usb_types)
#else
#define SX7_EHCI TYPE_PLATFORM_EHCI
#define SX7_EHCI0 0xf502f100
#define SX7_EHCI1 0xfb008100
#endif

static void sx7_usb(SX7 *s)
{
    DeviceState *usb3 = qdev_new(TYPE_XHCI_SYSBUS);
#ifdef LUMO_SX7A_488
    sx7a_usb_observe(s->video);
#endif
    DeviceState *usb2[] = {
        sysbus_create_simple(SX7_EHCI, SX7_EHCI0, s->irq[50 - 32]),
        sysbus_create_simple(SX7_EHCI, SX7_EHCI1, s->irq[51 - 32]),
    };
    (void)usb2;
#ifdef LUMO_SX7A_488
    /* No transfer starts before the guest runs. */
    address_space_init(&s->usb, &s->guard[GUARD_USB].root, "sx7.usb");
    SYS_BUS_EHCI(usb2[0])->ehci.as = &s->usb;
    SYS_BUS_EHCI(usb2[1])->ehci.as = &s->usb;
    object_property_set_link(OBJECT(usb3), "dma", OBJECT(&s->guard[GUARD_USB].root), &error_fatal);
    /* Two logical root hubs on one controller, each reporting one
     * port. The faster root alone cannot establish connector wiring. */
    qdev_prop_set_uint32(usb3, "p2", 1);
    qdev_prop_set_uint32(usb3, "p3", 1);
#endif
    qdev_prop_set_uint32(usb3, "intrs", 1);
    sysbus_realize_and_unref(SYS_BUS_DEVICE(usb3), &error_fatal);
    sysbus_mmio_map(SYS_BUS_DEVICE(usb3), 0, 0xf5200000);
    sysbus_connect_irq(SYS_BUS_DEVICE(usb3), 0, s->irq[122 - 32]);
}

/* Model the mask ROM handoff. Only the first twelve sectors are put in
 * SRAM. Starting at sector twelve the factory loader reads its own card. */
static void sx7_firmware(BlockBackend *card, SX7 *s)
{
    uint8_t boot[12 * 512];
    if (blk_pread(card, 0, sizeof boot, boot, 0) < 0) {
        error_report("Cannot read SX7 boot partition");
        exit(1);
    }
    memory_region_init_ram(&s->sram, NULL, "sx7.sram", 128 * KiB, &error_fatal);
    memory_region_add_subregion(get_system_memory(), 0xfffe0000, &s->sram);
    rom_add_blob_fixed("sx7.first", boot, sizeof boot, 0xfffe0100);
    static const uint32_t start[] = {
        0xee100fb0, /* mrc p15,0,r0,c0,c0,5 */
        0xe31000ff, /* tst r0,#255 */
        0x059ff000, /* ldreq pc, [pc] */
        0xea000000, /* b 0x14 */
        0xfffe0100,
        0xe59f0010, /* ldr r0, [pc,#16] */
        0xe320f001, /* yield */
        0xe5901000, /* ldr r1,[r0] */
        0xe3510000, /* cmp r1,#0 */
        0x0afffffb, /* beq yield */
        0xe12fff11, /* bx r1 */
        0xf502415c,
    };
    rom_add_blob_fixed("sx7.reset", start, sizeof start, 0);
}

/* RAM-only reset shim. The stock SX7 startup code releases all secondary
 * cores to a common 16-byte-aligned entry. The kernel selects each CPU. */
static void sx7_secondaries(ARMCPU *cpu, const struct arm_boot_info *info)
{
    static const ARMInsnFixup wait[] = {
        { 0xe59f1014 }, /* ldr r1,=release */
        { 0xe320f002 }, /* wfe */
        { 0xe5912000 }, /* ldr r2,[r1] */
        { 0xe3c2200f }, /* bic r2,r2,#15 */
        { 0xe3520000 }, /* cmp r2,#0 */
        { 0x0afffffa }, /* beq wfe */
        { 0xe12fff12 }, /* bx r2 */
        { 0xf502415c },
        { 0, FIXUP_TERMINATOR }
    };
    static const uint32_t context[FIXUP_MAX] = { 0 };
    arm_write_bootloader("sx7.secondary", arm_boot_address_space(cpu, info),
                         info->smp_loader_start, wait, context);
}

static void sx7_prepare(MachineState *ms, SX7 *s)
{
    s->info = (struct arm_boot_info) {
        .ram_size = 188 * MiB,
        .board_id = 0x0f35,
        .loader_start = 0,
        .smp_loader_start = 0x0ff00000,
        .smp_bootreg_addr = 0x0ff00100,
        .gic_cpu_if_addr = PRIVATE_BASE + 0x100,
        .write_secondary_boot = sx7_secondaries,
        .secure_boot = true,
    };
    arm_load_kernel(ARM_CPU(first_cpu), ms, &s->info);
}

#include "target/arm/cpu.h"
#include "hw/misc/lumo-modes.h"
#include "hw/misc/lumo-wakeup.h"

#ifdef LUMO_SX7A_488
/* The program counter of an access that the guard looks at. QEMU keeps its
 * place within the page for each instruction, and the page for the block. */
static uint32_t sx7_guard_pc(const uint64_t *at)
{
    return (ARM_CPU(current_cpu)->env.regs[15] & ~0xfffu) | (at[0] & 0xfff);
}

/* Put the memory guard before the ARM cores and QEMU's controllers. */
static void sx7_guard_init(MachineState *ms, SX7 *s)
{
    static const PmanWindow windows[] = {
        {0, 0, GiB, 0},
        {0x40000000, 0x40000000, 512 * MiB, GiB},
        {0x80000000, 0x80000000, GiB, 1536 * MiB},
    };
    static const unsigned group[GUARD_MASTERS] = {
        [GUARD_ARM] = PMAN_ARM, [GUARD_ARM_SECURE] = PMAN_ARM_SECURE,
        [GUARD_USB] = PMAN_USB, [GUARD_SDIO] = PMAN_SDIO,
    };
    uint8_t *video = sx7_backend("/objects/sx7video", MiB);
    pman_attach(sx7_registers(), video, pman_clock_ms);
    ledger_attach(video, pman_clock_ms);
    nothing_init(&s->nothing, OBJECT(ms), &s->guard[GUARD_ARM]);
    uncached_init(video);
    core_speed_init(video);
    for (unsigned i = 0; i < GUARD_MASTERS; i++) {
        pman_master_init(&s->guard[i], OBJECT(ms), group[i], windows, ARRAY_SIZE(windows), s->ram,
                         i <= GUARD_ARM_SECURE ? sx7_guard_pc : NULL, false);
    }
}
#endif

static void sx7b_cpu_mode(ARMCPU *cpu, void *opaque)
{
    SX7 *board = opaque;
    sx7b_mode_change(board->video, CPU(cpu)->cpu_index, arm_is_secure(&cpu->env));
}

#ifdef LUMO_SX7B_BOARD
/* SX7B board RAM maps, chosen with -M lumo-sx7,ram-layout=NAME:
 *   288       the board's own map: 256 MiB middle channel, aliased above
 *   448       the comparison loader's 448 profile: 512 MiB top channel,
 *             aliased above
 *   measured  the M60-D1 map: 512 MiB middle and 1 GiB top channels
 * The backing offsets never change, so shared RAM lines up across
 * restarts that switch layouts. One machine runs per process. */
static const char *const sx7b_layouts[] = { "288", "448", "measured" };
enum { SX7B_RAM_288, SX7B_RAM_448, SX7B_RAM_MEASURED };
static unsigned sx7b_ram_layout = SX7B_RAM_288;

static char *sx7b_layout_get(Object *obj, Error **errp)
{
    return g_strdup(sx7b_layouts[sx7b_ram_layout]);
}

static void sx7b_layout_set(Object *obj, const char *value, Error **errp)
{
    for (unsigned i = 0; i < ARRAY_SIZE(sx7b_layouts); i++) {
        if (!strcmp(value, sx7b_layouts[i])) {
            sx7b_ram_layout = i;
            return;
        }
    }
    error_setg(errp, "ram-layout must be 288, 448 or measured");
}
#endif

static void sx7_common(MachineState *ms, bool installer)
{
    SX7 *s = g_new0(SX7, 1);
    MemoryRegion *space = get_system_memory();
    unsigned n = ms->smp.cpus;
    DeviceState *priv;
    SysBusDevice *cluster;
    BlockBackend *card;
    if (ms->firmware || (!!ms->kernel_filename != installer) || (!!ms->initrd_filename != installer)) {
        error_report("Only the installer machine accepts a kernel and RAM disk");
        exit(1);
    }
    if (ms->ram_size != 2560 * MiB) {
        error_report("sx7 requires -m 2560M");
        exit(1);
    }
    sx7_ram(s, ms, 0, 0, 0, GiB);
#ifdef LUMO_SX7B_BOARD
    if (sx7b_ram_layout == SX7B_RAM_288) {
        /* The next 256 MiB aliases the middle channel during the guest's
         * memory sizing pass. */
        sx7_ram(s, ms, 1, 0x40000000, GiB, 256 * MiB);
        sx7_ram(s, ms, 3, 0x50000000, GiB, 256 * MiB);
    } else {
        sx7_ram(s, ms, 1, 0x40000000, GiB, 512 * MiB);
    }
    if (sx7b_ram_layout == SX7B_RAM_448) {
        sx7_ram(s, ms, 2, 0x80000000, 1536 * MiB, 512 * MiB);
        sx7_ram(s, ms, 3, 0xa0000000, 1536 * MiB, 512 * MiB);
    } else {
        sx7_ram(s, ms, 2, 0x80000000, 1536 * MiB, GiB);
    }
#else
    sx7_ram(s, ms, 1, 0x40000000, GiB, 512 * MiB);
    sx7_ram(s, ms, 2, 0x80000000, 1536 * MiB, GiB);
#endif
    /* The graphics profile supplies the backing offset for its bounded pool. */
    s->ram = memory_region_get_ram_ptr(ms->ram);
    s->pool = s->ram + SURFACE_OFFSET;
#ifdef LUMO_SX7A_488
    sx7_guard_init(ms, s);
#endif

    for (unsigned i = 0; i < n; ++i) {
        Object *cpu = object_new(ms->cpu_type);
        object_property_set_int(cpu, "reset-cbar", PRIVATE_BASE, &error_abort);
#ifdef LUMO_SX7A_488
        object_property_set_link(cpu, "memory", OBJECT(&s->guard[GUARD_ARM].root), &error_abort);
        object_property_set_link(cpu, "secure-memory", OBJECT(&s->guard[GUARD_ARM_SECURE].root), &error_abort);
#endif
        qdev_realize(DEVICE(cpu), NULL, &error_fatal);
        arm_register_pre_el_change_hook(ARM_CPU(cpu), sx7b_cpu_mode, s);
        arm_register_el_change_hook(ARM_CPU(cpu), sx7b_cpu_mode, s);
    }
    priv = qdev_new(TYPE_A9MPCORE_PRIV);
    qdev_prop_set_uint32(priv, "num-cpu", n);
    qdev_prop_set_uint32(priv, "num-irq", EXTERNAL_IRQS + GIC_INTERNAL);
    cluster = SYS_BUS_DEVICE(priv);
    sysbus_realize_and_unref(cluster, &error_fatal);
    sysbus_mmio_map(cluster, 0, PRIVATE_BASE);
    for (unsigned i = 0; i < EXTERNAL_IRQS; ++i) {
        s->irq[i] = qdev_get_gpio_in(priv, i);
    }
    for (unsigned i = 0; i < n; ++i) {
        DeviceState *cpu = DEVICE(qemu_get_cpu(i));
        sysbus_connect_irq(cluster, i + n, qdev_get_gpio_in(cpu, ARM_CPU_FIQ));
        sysbus_connect_irq(cluster, i + n * 2, qdev_get_gpio_in(cpu, ARM_CPU_VIRQ));
        sysbus_connect_irq(cluster, i + n * 3, qdev_get_gpio_in(cpu, ARM_CPU_VFIQ));
    }
    wakeup_connect(cluster, n);
    /* Linux cleans and invalidates the L2 cache line by line, on all cores at
     * once. Those writes do nothing here, and the other registers are single
     * words, so accesses need no global lock. */
    cluster = SYS_BUS_DEVICE(sysbus_create_varargs("l2x0", PRIVATE_BASE + 0x2000, NULL));
    memory_region_enable_lockless_io(sysbus_mmio_get_region(cluster, 0));

    s->tick = timer_new_ns(QEMU_CLOCK_VIRTUAL, tick, s);
    s->registers = sx7_registers();
#ifdef LUMO_SX7A_488
    /* Provision the loader's fuse word before any CPU runs. The stock
     * loader reads 0xf104110c at every stage transition and derives the
     * secure-boot verdict from it; bit 1 is the enforcement trigger.
     * LUMO_OTP_FUSES selects the word (default 0 = unprovisioned board). */
    sx7_put(s->registers, SX7_OTP_FUSE_WORD, 4, sx7_otp_fuse_word());
#endif
#ifdef LUMO_SX7B_DRAW
    s->video = sx7_backend("/objects/sx7video", MiB);
#ifdef LUMO_SX7A_488
    sx7_put(s->video, GATES_ARM, 4, GATES_V1);
#endif
    sx7b_observation_page = s->video;
    sx7a_tls_page = s->video[SX7A_TLS_ACTIVE] == 1 ? s->video : NULL;
    sx7_markers_load();
#endif
#ifdef LUMO_SX7A_488
    sx7_lan_init(&s->ethernet, s->ram, s->irq);
#endif
    if (!installer) {
        s->controller.link = sx7_backend("/objects/sx7mcu", LINK_BYTES);
#ifdef LUMO_SX7A_488
        controller_attach(&s->controller);
#endif
    }
#ifdef LUMO_SX7B_BOARD
    else if (object_resolve_path("/objects/sx7mcu", NULL)) {
        /* Restart only the ARM cluster beside the controller and media
         * processors of an earlier start. Each new Linux instance
         * releases its own secondary CPUs, so clear that latch. */
        s->controller.link = sx7_backend("/objects/sx7mcu", LINK_BYTES);
        sx7_put(s->registers, 0xf502415c, 4, 0);
        if (!qatomic_load_acquire(&s->controller.link->released)) {
            error_report("Missing running secondary controller");
            exit(1);
        }
        controller_attach(&s->controller);
    }
#endif
    s->mailbox = timer_new_ns(QEMU_CLOCK_VIRTUAL, mail_tick, s);
#ifdef LUMO_SX7A_488
    s->frcx.bus = s->registers;
    if (object_resolve_path("/objects/sx7pattern", NULL)) {
        s->frcx.monitor = sx7_backend("/objects/sx7pattern", SX7A_PATTERN_MIB * MiB);
        __atomic_store_n(s->frcx.monitor, 0, __ATOMIC_SEQ_CST);
    }
    if (s->controller.link) {
        frcx_restore(&s->frcx, &s->controller.link->converter);
    }
#endif
    mail_tick(s);
    s->traced = g_hash_table_new(g_direct_hash, g_direct_equal);
    memory_region_init_io(&s->io, OBJECT(ms), &sx7_ops, s, "sx7.io", 208 * MiB);
    memory_region_enable_lockless_io(&s->io);
    memory_region_add_subregion_overlap(space, IO_BASE, &s->io, -1);
    serial_mm_init(space, 0xfb005100, 0, s->irq[85 - 32], 115200, serial_hd(1), DEVICE_LITTLE_ENDIAN);
    serial_mm_init(space, 0xfb005200, 0, s->irq[86 - 32], 115200, NULL, DEVICE_LITTLE_ENDIAN);
    serial_mm_init(space, 0xfb005300, 0, s->irq[87 - 32], 115200, NULL, DEVICE_LITTLE_ENDIAN);
    sx7_usb(s);
    gpu_init(OBJECT(ms), s->irq);
    card = sx7_storage(s);
    fifo8_create(&s->rx, 1024);
    qemu_chr_fe_init(&s->uart, serial_hd(0), &error_fatal);
    qemu_chr_fe_set_handlers(&s->uart, sx7_uart_space, sx7_uart_rx, NULL, NULL, s, NULL, true);
    memory_region_init_io(&s->sys, OBJECT(ms), &sx7_uart_ops, s, "sx7.uart", 4096);
    memory_region_add_subregion(space, 0xf0012000u, &s->sys);
    if (installer) {
        sx7_prepare(ms, s);
    } else {
        sx7_firmware(card, s);
    }
}

static void sx7_init(MachineState *ms)
{
    sx7_common(ms, false);
}

static void sx7_install_init(MachineState *ms)
{
    sx7_common(ms, true);
}

static void sx7_machine(MachineClass *mc)
{
    mc->desc = "Experimental TRIX-SX7";
    mc->init = sx7_init;
    mc->max_cpus = 4;
    /* The Cortex-A9 maps nothing smaller than 4 KiB. Without this QEMU
     * keeps the 1 KiB pages of ARMv5: one guest page then takes up to four
     * TLB entries, and because each counts as part of a larger page, the
     * guest's page flushes empty the whole TLB. */
    mc->minimum_page_bits = 12;
    mc->default_cpu_type = ARM_CPU_TYPE_NAME("cortex-a9");
    mc->default_ram_size = 2560 * MiB;
    mc->default_ram_id = "sx7.ram";
    mc->ignore_memory_transaction_failures = true;
#ifdef LUMO_SX7B_BOARD
    object_class_property_add_str(OBJECT_CLASS(mc), "ram-layout", sx7b_layout_get, sx7b_layout_set);
    object_class_property_set_description(OBJECT_CLASS(mc), "ram-layout",
                                          "SX7B RAM map: 288 (default), 448 or measured");
#endif
}

static void sx7_install_machine(MachineClass *mc)
{
    sx7_machine(mc);
    mc->desc = "Experimental TRIX-SX7, installation from RAM";
    mc->init = sx7_install_init;
}
DEFINE_MACHINE_WITH_INTERFACE_ARRAY("lumo-sx7-install", sx7_install_machine, arm_machine_interfaces)
DEFINE_MACHINE_WITH_INTERFACE_ARRAY("lumo-sx7", sx7_machine, arm_machine_interfaces)
