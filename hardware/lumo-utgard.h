/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mali-400 MP4 register model for the SX7 bring-up.
 *
 * The resource offsets/IRQs follow the packaged driver's platform table.
 * Command definitions follow the Linux Lima driver's lima_regs.h.
 * A start command copies the core's registers into an SX7GpuJob. gpu_job()
 * draws or writes back from that copy, and gpu_finish() reports the result
 * in the registers and raises the interrupt. On the M60-D1 the job runs on
 * the worker thread of lumo-gpu-jobs.h while the ARM goes on, and takes the
 * time that lumo-gpu-time.h computes. On the SX7B
 * board, whose passes are small, all of it happens in the register write.
 * lumo-sx7.c includes the QEMU headers that this file needs. */
#ifndef LUMO_UTGARD_H
#define LUMO_UTGARD_H

#include "lumo-pman.h"
#include "lumo-writeback.h"
#ifdef LUMO_SX7A_488
#include "lumo-commands.h"
#include "lumo-frame-stats.h"
#include "lumo-gpu-jobs.h"
#else
typedef struct {
    uint32_t command, root;
    uint32_t registers[256];
    bool paging, completed;
} SX7GpuJob;
#endif

#define UTGARD_BASE 0xf6020000u
#define GPU_PAGES 16

#ifdef LUMO_SX7B_DRAW
extern uint8_t *sx7b_observation_page;
#endif

#ifdef LUMO_SX7A_488
_Static_assert(0x6300u + 4 * (8 + SX7_STAGES) <= SX7A_GPU_WRITES, "GPU totals overlap");

static void sx7a_graphics_bytes(unsigned at, uint64_t bytes)
{
    if (sx7b_observation_page && bytes) {
        __atomic_add_fetch((uint64_t *)(sx7b_observation_page + at), bytes, __ATOMIC_RELAXED);
    }
}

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
    sx7a_graphics_bytes(SX7A_GPU_WRITES, batch->pass.written);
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
    SX7GpuJobs jobs;
    SX7Batch queue[SX7_PENDING];      /* the worker's, like `passes` */
    uint64_t passes;
#else
    SX7Pass pass;
#endif
    uint8_t *ram;
    PmanMap guard;       /* the worker's: what the memory guard grants */
    uint32_t lost[1024]; /* takes a page of stores that the guard stops */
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

/* Ask the memory guard about an access inside one page. A stopped read
 * gives zeros and a stopped store is lost, and the job goes on. */
static bool gpu_granted(const SX7GPU *g, uint32_t kind, uint32_t addr, uint32_t bytes)
{
    return pman_map_pass(&g->guard, PMAN_GRAPHICS, kind, addr, bytes);
}

/* SX7-only memory access. Do not route tile traffic into any MMIO. */
static bool gpu_word(void *opaque, uint32_t addr, uint32_t *word)
{
    SX7GPU *g = opaque;
    if ((addr & 3) || !sx7_dram_page(addr & ~4095u)) {
        return false;
    }
    *word = gpu_granted(g, PMAN_READ, addr, 4) ?
            ldl_le_p(g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr)) : 0;
    return true;
}

static bool gpu_store(void *opaque, uint32_t addr, uint32_t color, unsigned n)
{
    SX7GPU *g = opaque;
    if ((addr & 3) || !sx7_dram_page(addr & ~4095u) || n > TILE_WIDTH ||
        (addr & 4095) + n * 4 > 4096) {
        return false;
    }
    if (!gpu_granted(g, PMAN_WRITE, addr, n * 4)) {
        return true;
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
    static const uint8_t nothing[4096];
    return gpu_granted(g, PMAN_READ, addr, 4096) ?
           g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr) : nothing;
}

#if !HOST_BIG_ENDIAN
static uint32_t *gpu_target(void *opaque, uint32_t addr)
{
    SX7GPU *g = opaque;
    if ((addr & 4095) || !sx7_dram_page(addr)) {
        return NULL;
    }
    return gpu_granted(g, PMAN_READ, addr, 4096) && gpu_granted(g, PMAN_WRITE, addr, 4096) ?
           (uint32_t *)(g->ram + (addr >= 0x80000000 ? addr - 0x20000000 : addr)) : g->lost;
}
#endif

static bool gpu_span(void *opaque, uint32_t addr, const uint32_t *src, unsigned n)
{
    SX7GPU *g = opaque;
    if ((addr & 3) || !sx7_dram_page(addr & ~4095u) || !n || n > TILE_PIXELS ||
        (addr & 4095) + n * 4 > 4096) {
        return false;
    }
    if (!gpu_granted(g, PMAN_WRITE, addr, n * 4)) {
        return true;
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

/* Run a job. True if the core completes it. Registers stay untouched. */
static bool gpu_job(SX7GPU *g, unsigned page, SX7GpuJob *job)
{
    SX7Memory mem = { .word = gpu_word, .store = gpu_store, .opaque = g,
#ifdef LUMO_SX7A_488
                      .span = gpu_span, .page = gpu_page,
#if !HOST_BIG_ENDIAN
                      .target = gpu_target,
#endif
#endif
    };
    pman_map_sync(&g->guard, PMAN_GRAPHICS);
    bool pixel = page >= 9;
#ifdef LUMO_SX7A_488
    job->ns = GPU_JOB_NS;
#endif
    uint32_t cmd = job->command, root = job->root;
    const uint32_t *regs = job->registers;
    if (!job->paging) {
#ifdef LUMO_SX7A_488
        return sx7a_gpu_reject(SX7_STAGE_MMU);
#else
        g->pass.remaining = 0;
        return false;
#endif
    }
#ifdef LUMO_SX7A_488
    SX7Batch *batch = sx7_batch(&mem, g->queue, root, regs, pixel);
    if (!batch && !pixel && !sx7_batch_room(g->queue)) {
        sx7_batch_forget(g->queue);
        batch = sx7_batch(&mem, g->queue, root, regs, false);
    }
    if (!batch) {
        return sx7a_gpu_reject(SX7_STAGE_BATCH);
    }
    SX7Pass *pass = &batch->pass;
    if (!pixel) {
        batch->order = ++g->passes;
        if (!sx7_list_resumes(&mem, root, regs)) {
            batch->raster.count = 0;
            batch->raster.held = false;
        }
        batch->raster.stage = SX7_STAGE_COMMAND;
        batch->work = (SX7GpuWork){0};
        if (cmd == 3 && sx7_primitives(&mem, pass, &batch->raster, root, regs)) {
            job->ns = gpu_geometry_ns(batch->raster.count - batch->raster.earlier);
            return true;
        }
    } else if (cmd == 64 && batch->raster.count && !pass->pixels) {
        if (!sx7_render(&mem, pass, &batch->raster, regs)) {
            pass->remaining = 0;
            return sx7a_gpu_reject(SX7_STAGE_RENDER);
        }
        batch->work = gpu_work(pass, &batch->raster);
    }
    unsigned tiles = pass->remaining;
#else
    SX7Pass *pass = &g->pass;
#endif
    if (!pixel && cmd == 2 && prepare_tiles(&mem, pass, root, regs)) {
        qemu_log_mask(LOG_UNIMP, "SX7 clear pass %u x %u\n", pass->width, pass->height);
        return true;
    }
#ifdef LUMO_SX7A_488
    if (!pixel && cmd == 2 && sx7_primitives(&mem, pass, &batch->raster, root, regs)) {
        return true;
    }
#endif
    if (pixel && cmd == 64 && clear_tiles(&mem, pass, root, regs)) {
#ifdef LUMO_SX7A_488
        job->ns = gpu_pixel_ns(&batch->work, pass->written, tiles - pass->remaining, pass->columns * pass->rows);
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
            } else if (pass->width == 1920 && pass->height == 1080 && regs[128] == 1) {
                qatomic_set(&sx7b_observation_page[37], 1);
            }
        }
#endif
        qemu_log_mask(LOG_UNIMP, "SX7 clear PP%u, %u tiles remaining\n", (page - 9) / 2, pass->remaining);
        return true;
    }
    pass->remaining = 0;
#ifdef LUMO_SX7A_488
    return sx7a_gpu_reject(pixel ? SX7_STAGE_WRITEBACK : batch->raster.stage);
#else
    return false;
#endif
}

static unsigned gpu_raw(unsigned page)
{
    return page == 0 ? 0x24 : page >= 3 && page <= 7 ? 0x14 : 0x20;
}

static void gpu_interrupt(SX7GPU *g, unsigned page)
{
    uint32_t *raw = g->words[page] + gpu_raw(page) / 4;
    raw[3] = raw[0] & raw[2];
    qemu_set_irq(g->irq[gpu_irq[page] - 32], raw[3] != 0);
}

/* The status bits of the units that a start command sets in motion. The
 * driver takes a single finished half of a geometry job for the whole only
 * once both are clear. */
static uint32_t gpu_active(unsigned page, uint32_t command)
{
    return page >= 9 ? 1 : (command & 1 ? 2 : 0) | (command & 2 ? 8 : 0);
}

static void gpu_finish(SX7GPU *g, unsigned page, const SX7GpuJob *job)
{
    uint32_t *r = g->words[page];
    bool pp = page >= 9;
    r[(pp ? 8 : 0x68) / 4] &= ~gpu_active(page, job->command);
    if (job->completed) {
        if (!pp) {
            if (job->command & 1) {
                r[0x80 / 4] = job->registers[1];
            }
            r[0x84 / 4] = job->registers[3];
        }
        r[gpu_raw(page) / 4] |= pp ? 1 : job->command & 3;
    } else {
        /* Unsupported draws must not report a completed frame. */
        if (!g->rejected++) {
            warn_report("Unsupported SX7 Utgard command");
        }
        r[gpu_raw(page) / 4] |= pp ? 16 : 2048;
    }
    gpu_interrupt(g, page);
}

#ifdef LUMO_SX7A_488
static bool gpu_room(void *opaque, const SX7GpuJob *job)
{
    SX7GPU *g = opaque;
    SX7Memory mem = { .word = gpu_word, .opaque = g };
    return sx7_batch_room(g->queue) || sx7_batch(&mem, g->queue, job->root, job->registers, false);
}

static unsigned gpu_core_page(unsigned core)
{
    return core == SX7_GEOMETRY ? 0 : 9 + 2 * (core - SX7_PIXEL);
}

static bool gpu_run(void *opaque, unsigned core, SX7GpuJob *job)
{
    return gpu_job(opaque, gpu_core_page(core), job);
}

static void gpu_done(void *opaque, unsigned core, const SX7GpuJob *job, uint64_t late)
{
    gpu_time_report(sx7b_observation_page, core != SX7_GEOMETRY, job->ns, late);
    gpu_finish(opaque, gpu_core_page(core), job);
}
#endif

static void gpu_start(SX7GPU *g, unsigned page, uint32_t command)
{
    bool pp = page >= 9;
    const uint32_t *mmu = g->words[pp ? 4 + (page - 9) / 2 : 3];
    SX7GpuJob job = { .command = command, .root = mmu[0], .paging = mmu[1] & 1 };
    memcpy(job.registers, g->words[pp ? page - 1 : 0], sizeof(job.registers));
#ifdef LUMO_SX7A_488
    if (!gpu_jobs_start(&g->jobs, pp ? SX7_PIXEL + (page - 9) / 2 : SX7_GEOMETRY, &job)) {
        qemu_log_mask(LOG_GUEST_ERROR, "Utgard start on a busy core\n");
        return;
    }
    g->words[page][(pp ? 8 : 0x68) / 4] |= gpu_active(page, command);
#else
    job.completed = gpu_job(g, page, &job);
    gpu_finish(g, page, &job);
#endif
}

static uint64_t gpu_read(void *opaque, hwaddr off, unsigned size)
{
    SX7GPU *g = opaque;
    assert(size == 4);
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
    unsigned raw = gpu_raw(page);

    assert(size == 4);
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
#ifdef LUMO_SX7A_488
            gpu_jobs_settle(&g->jobs, pp ? SX7_PIXEL + (page - 9) / 2 : SX7_GEOMETRY);
#endif
            gpu_reset_page(g, page);
        } else if (data & (pp ? 1 : 512)) {
            r[(pp ? 8 : 0x68) / 4] |= pp ? 16 : 4;
            r[raw / 4] |= pp ? 32 : 4096;
        } else if (data & (pp ? 64 : 3)) {
            gpu_start(g, page, data);
        }
    } else {
        r[reg / 4] = data;
    }
    gpu_interrupt(g, page);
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
#ifdef LUMO_SX7A_488
    g->jobs.room = gpu_room;
    g->jobs.run = gpu_run;
    g->jobs.finish = gpu_done;
    g->jobs.opaque = g;
    gpu_jobs_init(&g->jobs);
#endif
    memory_region_init_io(&g->io, owner, &gpu_ops, g, "sx7.gpu", 0x10000);
    memory_region_add_subregion(get_system_memory(), UTGARD_BASE, &g->io);
}

#endif
