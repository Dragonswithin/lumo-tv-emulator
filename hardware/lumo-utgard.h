/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mali-400 MP4 register model for the SX7 bring-up.
 * The resource offsets/IRQs follow the packaged driver's platform table.
 * Command definitions follow the Linux Lima driver's lima_regs.h. */
#ifndef LUMO_UTGARD_H
#define LUMO_UTGARD_H

#include "hw/core/irq.h"
#include "qemu/log.h"
#include "system/address-spaces.h"

#include "hw/misc/lumo-tiles.h"
#ifdef LUMO_SX7A_488
#include "hw/misc/lumo-raster.h"
#endif

#define UTGARD_BASE 0xf6020000u
#define GPU_PAGES 16

#ifdef LUMO_SX7B_DRAW
extern uint8_t *sx7b_observation_page;
#endif

#ifdef LUMO_SX7A_488
/* A pass can span several pixel processors. Only count a completed
 * pass after the last tile has actually been written back. A rejected
 * GP or PP submission is a separate event, even for the same pass. */
static void sx7a_gpu_add(unsigned index, uint32_t n)
{
    uint32_t word = 0x6300u + 4 * index;
    uint8_t *video = sx7b_observation_page;
    if (video && n) {
        sx7_put(video, word, 4, sx7_get(video, word, 4) + n);
    }
}

static bool sx7a_gpu_reject(SX7Stage stage)
{
    sx7a_gpu_add(6 + stage, 1);
    return false;
}

static void sx7a_gpu_complete(const SX7Batch *batch)
{
    if (batch->pass.remaining) {
        return;
    }
    if (!batch->pass.pixels) {
        sx7a_gpu_add(0, 1);
        return;
    }
    const SX7DrawCounts *c = &batch->raster.counts;
    sx7a_gpu_add(1, 1);
    sx7a_gpu_add(2, c->rectangles);
    sx7a_gpu_add(3, c->triangles);
    sx7a_gpu_add(4, c->combined_rectangles);
    sx7a_gpu_add(5, c->general_programs);
}
#endif

typedef struct {
    MemoryRegion io;
    uint32_t words[GPU_PAGES][1024];
    qemu_irq *irq;
    unsigned rejected;
#ifdef LUMO_SX7A_488
    SX7Batch queue[SX7_PENDING];
#else
    SX7Pass pass;
#endif
    uint8_t *ram;
} SX7GPU;

static const unsigned gpu_irq[GPU_PAGES] = {
    [0] = 40, [3] = 41, [4] = 37, [5] = 39, [6] = 92, [7] = 94,
    [9] = 36, [11] = 38, [13] = 43, [15] = 93,
};

static void gpu_reset_page(SX7GPU *g, unsigned page)
{
    uint32_t *r = g->words[page];
    memset(r, 0, sizeof(g->words[page]));
    if (page == 0) {
        r[0x6c / 4] = 0x0b070101;
        r[0x24 / 4] = 1u << 19;
    } else if (page == 1) {
        r[1] = 0x07100206; /* 64 KiB, 4 ways, 64-byte line, 128-bit link */
    } else if (page >= 3 && page <= 7) {
        r[1] = 0x18; /* MMU idle, empty replay buffer */
    } else if (page >= 9 && (page & 1)) {
        memset(g->words[page - 1], 0, sizeof(g->words[page - 1]));
        r[0] = 0xcd070101;
        r[0x20 / 4] = 1u << 12;
    }
}

/* SX7-only memory access. Do not route tile traffic into any MMIO. */
static bool gpu_word(void *opaque, uint32_t addr, uint32_t *word)
{
    SX7GPU *g = opaque;
    if ((addr & 3) || !sx7_dram_page(addr & ~4095u)) {
        return false;
    }
    *word = ldl_le_p(g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr));
    return true;
}

static bool gpu_store(void *opaque, uint32_t addr, uint32_t color, unsigned n)
{
    SX7GPU *g = opaque;
    if ((addr & 3) || !sx7_dram_page(addr & ~4095u) || n > TILE_WIDTH ||
        (addr & 4095) + n * 4 > 4096) {
        return false;
    }
    uint8_t *p = g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr);
    for (unsigned i = 0; i < n; i++) {
        stl_le_p(p + i * 4, color);
        if (ldl_le_p(p + i * 4) != color) {
            return false;
        }
    }
    return true;
}

#ifdef LUMO_SX7A_488
static const uint8_t *gpu_page(void *opaque, uint32_t addr)
{
    SX7GPU *g = opaque;
    if ((addr & 4095) || !sx7_dram_page(addr)) {
        return NULL;
    }
    return g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr);
}

#if !HOST_BIG_ENDIAN
static uint32_t *gpu_target(void *opaque, uint32_t addr)
{
    SX7GPU *g = opaque;
    if ((addr & 4095) || !sx7_dram_page(addr)) {
        return NULL;
    }
    return (uint32_t *)(g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr));
}
#endif

static bool gpu_span(void *opaque, uint32_t addr, const uint32_t *src, unsigned n)
{
    SX7GPU *g = opaque;
    if ((addr & 3) || !sx7_dram_page(addr & ~4095u) || !n || n > TILE_PIXELS ||
        (addr & 4095) + n * 4 > 4096) {
        return false;
    }
    uint8_t *p = g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr);
#if HOST_BIG_ENDIAN
    for (unsigned i = 0; i < n; ++i) {
        stl_le_p(p + 4 * i, src[i]);
    }
#else
    memcpy(p, src, n * 4);
#endif
    return true;
}
#endif

static bool gpu_job(SX7GPU *g, unsigned page, uint32_t cmd)
{
    SX7Memory mem = { .word = gpu_word, .store = gpu_store, .opaque = g,
#ifdef LUMO_SX7A_488
                      .span = gpu_span, .page = gpu_page,
#if !HOST_BIG_ENDIAN
                      .target = gpu_target,
#endif
#endif
    };
    bool pixel = page >= 9;
    unsigned mmu = pixel ? 4 + (page - 9) / 2 : 3;
    uint32_t root = g->words[mmu][0];
    if (!(g->words[mmu][1] & 1)) {
#ifdef LUMO_SX7A_488
        return sx7a_gpu_reject(SX7_STAGE_MMU);
#else
        g->pass.remaining = 0;
        return false;
#endif
    }
#ifdef LUMO_SX7A_488
    SX7Batch *batch = sx7_batch(&mem, g->queue, root, g->words[pixel ? page - 1 : 0], pixel);
    if (!batch) {
        return sx7a_gpu_reject(SX7_STAGE_BATCH);
    }
    SX7Pass *pass = &batch->pass;
    if (!pixel) {
        batch->raster.count = 0;
        batch->raster.stage = SX7_STAGE_COMMAND;
        if (cmd == 3 && sx7_primitives(&mem, pass, &batch->raster, root, g->words[0])) {
            g->words[0][0x80 / 4] = g->words[0][1];
            g->words[0][0x84 / 4] = g->words[0][3];
            return true;
        }
    } else if (cmd == 64 && batch->raster.count && !pass->pixels &&
               !sx7_render(&mem, pass, &batch->raster, g->words[page - 1])) {
        pass->remaining = 0;
        return sx7a_gpu_reject(SX7_STAGE_RENDER);
    }
#else
    SX7Pass *pass = &g->pass;
#endif
    if (!pixel && cmd == 2 && prepare_tiles(&mem, pass, root, g->words[0])) {
        g->words[0][0x84 / 4] = g->words[0][3];
        qemu_log_mask(LOG_UNIMP, "SX7 clear pass %u x %u\n", pass->width, pass->height);
        return true;
    }
    if (pixel && cmd == 64 && clear_tiles(&mem, pass, root, g->words[page - 1])) {
#ifdef LUMO_SX7A_488
        sx7a_gpu_complete(batch);
#endif
#ifdef LUMO_SX7B_DRAW
        /* A host-only flag requires completion of all tiles on the same target.
         * It does not imply that a layer was selected or a menu appeared. */
        if (!pass->remaining && sx7b_observation_page
#ifdef LUMO_SX7A_488
            && !pass->pixels
#endif
            ) {
            if (pass->width == 1 && pass->height == 1) {
                qatomic_set(&sx7b_observation_page[36], 1);
            } else if (pass->width == 1920 && pass->height == 1080 && g->words[page - 1][128] == 1) {
                qatomic_set(&sx7b_observation_page[37], 1);
            }
        }
#endif
        qemu_log_mask(LOG_UNIMP, "SX7 clear PP%u, %u tiles remaining\n", mmu - 4, pass->remaining);
        return true;
    }
    pass->remaining = 0;
#ifdef LUMO_SX7A_488
    return sx7a_gpu_reject(pixel ? SX7_STAGE_WRITEBACK : batch->raster.stage);
#else
    return false;
#endif
}

static uint64_t gpu_read(void *opaque, hwaddr off, unsigned size)
{
    SX7GPU *g = opaque;
    return g->words[off >> 12][(off & 0xfff) / 4];
}

static void gpu_write(void *opaque, hwaddr off, uint64_t data, unsigned size)
{
    SX7GPU *g = opaque;
    unsigned page = off >> 12;
    unsigned reg = off & 0xfff;
    uint32_t *r = g->words[page];
    bool mmu = page >= 3 && page <= 7;
    bool pp = page >= 9;
    unsigned raw = page == 0 ? 0x24 : (mmu ? 0x14 : 0x20);

    qemu_log_mask(LOG_UNIMP, "Utgard write %04x %08x\n", (unsigned)off, (uint32_t)data);
    if (!gpu_irq[page]) {
        r[reg / 4] = data;
        return;
    }
    if (reg == raw) {
        r[raw / 4] |= data;
    } else if (reg == raw + 4) {
        r[raw / 4] &= ~data;
    } else if (mmu && reg == 0) {
        r[0] = data & ~0xfffu;
    } else if (mmu && reg == 8) {
        switch (data) {
        case 0:
            r[1] |= 1;
            break;
        case 1:
            r[1] &= ~1u;
            break;
        case 2:
            r[1] |= 4;
            break;
        case 3:
            r[1] &= ~4u;
            break;
        case 6:
            gpu_reset_page(g, page);
            break;
        }
    } else if (!mmu && reg == (pp ? 0xc : 0x20)) {
        if (data & (pp ? 0xa0 : 0x420)) {
            gpu_reset_page(g, page);
        } else if (data & (pp ? 1 : 512)) {
            r[(pp ? 8 : 0x68) / 4] |= pp ? 16 : 4;
            r[raw / 4] |= pp ? 32 : 4096;
        } else if (data & (pp ? 64 : 3)) {
            if (gpu_job(g, page, data)) {
#ifdef LUMO_SX7A_488
                r[raw / 4] |= pp ? 1 : (data & 3);
#else
                r[raw / 4] |= pp ? 1 : 2;
#endif
            } else {
                /* Unsupported draws must not report a completed frame. */
                if (!g->rejected++) {
                    warn_report("Unsupported SX7 Utgard command");
                }
                r[raw / 4] |= pp ? 16 : 2048;
            }
        }
    } else {
        r[reg / 4] = data;
    }
    r[raw / 4 + 3] = r[raw / 4] & r[raw / 4 + 2];
    qemu_set_irq(g->irq[gpu_irq[page] - 32], r[raw / 4 + 3] != 0);
}

static const MemoryRegionOps gpu_ops = {
    .read = gpu_read,
    .write = gpu_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void gpu_init(Object *owner, qemu_irq *irq)
{
    SX7GPU *g = g_new0(SX7GPU, 1);
    g->irq = irq;
    g->ram = memory_region_get_ram_ptr(MACHINE(owner)->ram);
    for (unsigned i = 0; i < GPU_PAGES; ++i) {
        gpu_reset_page(g, i);
    }
    memory_region_init_io(&g->io, owner, &gpu_ops, g, "sx7.gpu", 0x10000);
    memory_region_add_subregion(get_system_memory(), UTGARD_BASE, &g->io);
}

#endif
