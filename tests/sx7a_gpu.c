/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Checks of the Mali-400 registers in lumo-utgard.h and, on the M60-D1, of
 * the worker thread in lumo-gpu-jobs.h.
 *
 * This program plays the ARM and QEMU's main loop. It starts, acknowledges
 * and resets cores in the order of the stock driver. The worker is a real
 * thread that stops at a gate before each job, so every overlap below is
 * certain. Short stand-ins replace QEMU's memory, interrupt, thread, timer
 * and bottom-half calls. The virtual clock is a variable that jumps to the
 * next interrupt, or stands still while takes_time() looks at the delay.
 * Most jobs clear an image of 64 x 16 pixels, one tile for each pixel
 * processor. One draws a triangle from sx7a_jobs.h. The SX7B build runs only
 * the parts without overlap. No GPU or firmware is involved. */
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef LUMO_SX7A_488
#include "sx7a_jobs.h"
#endif

#define HOST_BIG_ENDIAN 0
#define LOG_UNIMP 1
#define LOG_GUEST_ERROR 2
#define DEVICE_LITTLE_ENDIAN 1
#define g_new0(type, n) ((type *)calloc(n, sizeof(type)))
#define qatomic_set(p, v) __atomic_store_n(p, v, __ATOMIC_RELAXED)

typedef uint64_t hwaddr;
typedef unsigned qemu_irq;
typedef struct { int unused; } Object, MemoryRegion;
typedef struct { MemoryRegion *ram; } MachineState;
typedef struct {
    uint64_t (*read)(void *, hwaddr, unsigned);
    void (*write)(void *, hwaddr, uint64_t, unsigned);
    int endianness;
    struct { unsigned min_access_size, max_access_size; } impl;
} MemoryRegionOps;

/* The first page stays empty. A drawn frame has a page directory of its own. */
enum {
    DIRECTORY = 4096, PAGES = 8192, COMMANDS = 12288, STREAMS = 16384, IMAGES = 20480, FRAMES = 8,
    DRAWN = 65536
};
static uint32_t dram[(DRAWN + 49152) / 4];
static _Alignas(uint64_t) uint8_t video[0x93000];
uint8_t *sx7b_observation_page = video;
static pthread_t arm;
static bool level[96];
static unsigned warnings, faults;
static const MemoryRegionOps *bus;
static void *device;
static MemoryRegion memory, sysmem;
static MachineState machine = {&memory};

#define MACHINE(owner) ((void)(owner), &machine)
#define warn_report(...) ((void)++warnings)
#define qemu_log_mask(mask, ...) do { if ((mask) == LOG_GUEST_ERROR) { ++faults; } } while (0)

static uint32_t ldl_le_p(const void *p)
{
    return __atomic_load_n((const uint32_t *)p, __ATOMIC_RELAXED);
}

static void stl_le_p(void *p, uint32_t value)
{
    __atomic_store_n((uint32_t *)p, value, __ATOMIC_RELAXED);
}

static void qemu_set_irq(qemu_irq line, int value)
{
    assert(line >= 36 && line <= 94 && pthread_equal(pthread_self(), arm));
    level[line] = value;
}

static void *memory_region_get_ram_ptr(MemoryRegion *region)
{
    assert(region == &memory);
    return dram;
}

static MemoryRegion *get_system_memory(void)
{
    return &sysmem;
}

static void memory_region_init_io(MemoryRegion *io, Object *owner, const MemoryRegionOps *ops,
                                  void *opaque, const char *name, uint64_t size)
{
    assert(io && owner && name && size == 0x10000);
    bus = ops;
    device = opaque;
}

static void memory_region_add_subregion(MemoryRegion *parent, hwaddr base, MemoryRegion *io)
{
    assert(parent == &sysmem && base == 0xf6020000 && io);
}

#ifdef LUMO_SX7A_488
enum { QEMU_THREAD_JOINABLE };
typedef struct { pthread_mutex_t m; } QemuMutex;
typedef struct { pthread_cond_t c; } QemuCond;
typedef struct { pthread_t t; } QemuThread;
typedef struct { void (*call)(void *); void *opaque; atomic_bool scheduled; } QEMUBH;
typedef struct { void (*call)(void *); void *opaque; int64_t due; bool set; } QEMUTimer;
enum { QEMU_CLOCK_VIRTUAL = 1 };
typedef struct Notifier { void (*notify)(struct Notifier *, void *); } Notifier;
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))

static QEMUBH bottom_half;
/* The virtual clock jumps to the timer unless a test has stopped it. */
static QEMUTimer timer;
static _Atomic int64_t virtual_ns;
static bool stopped;
static Notifier *at_exit;
/* How often the ARM waited in a reset, and the worker for a job or room. */
static atomic_uint asleep, idle, crowded;
static atomic_bool room_expires;

static uint32_t sx7_get(uint8_t *page, uint32_t at, unsigned size)
{
    assert(size == 4 && at >= 0x6300 && at < 0x6300 + 17 * 4);
    return ldl_le_p(page + at);
}

static void sx7_put(uint8_t *page, uint32_t at, unsigned size, uint32_t value)
{
    assert(size == 4 && at >= 0x6300 && at < 0x6300 + 17 * 4);
    stl_le_p(page + at, value);
}

static void qemu_mutex_init(QemuMutex *lock)
{
    pthread_mutex_init(&lock->m, NULL);
}

static void qemu_mutex_lock(QemuMutex *lock)
{
    pthread_mutex_lock(&lock->m);
}

static void qemu_mutex_unlock(QemuMutex *lock)
{
    pthread_mutex_unlock(&lock->m);
}

static void qemu_cond_init(QemuCond *cond)
{
    pthread_cond_init(&cond->c, NULL);
}

static void qemu_cond_signal(QemuCond *cond)
{
    pthread_cond_signal(&cond->c);
}

static void qemu_cond_broadcast(QemuCond *cond)
{
    pthread_cond_broadcast(&cond->c);
}

static void qemu_cond_wait(QemuCond *cond, QemuMutex *lock)
{
    ++*(pthread_equal(pthread_self(), arm) ? &asleep : &idle);
    pthread_cond_wait(&cond->c, &lock->m);
}

/* Time passes only when a test says so. */
static bool qemu_cond_timedwait(QemuCond *cond, QemuMutex *lock, int ms)
{
    assert(ms >= 100 && ms <= 5000 && !pthread_equal(pthread_self(), arm));
    if (atomic_exchange(&room_expires, false)) {
        return false;
    }
    ++crowded;
    pthread_cond_wait(&cond->c, &lock->m);
    return true;
}

static void qemu_thread_create(QemuThread *thread, const char *name, void *(*call)(void *),
                               void *opaque, int mode)
{
    assert(name && strlen(name) < 16 && mode == QEMU_THREAD_JOINABLE);
    pthread_create(&thread->t, NULL, call, opaque);
}

static void qemu_thread_join(QemuThread *thread)
{
    pthread_join(thread->t, NULL);
}

static QEMUBH *qemu_bh_new(void (*call)(void *), void *opaque)
{
    bottom_half.call = call;
    bottom_half.opaque = opaque;
    return &bottom_half;
}

static void qemu_bh_schedule(QEMUBH *bh)
{
    bh->scheduled = true;
}

static int64_t qemu_clock_get_ns(int clock)
{
    assert(clock == QEMU_CLOCK_VIRTUAL);
    return virtual_ns;
}

static QEMUTimer *timer_new_ns(int clock, void (*call)(void *), void *opaque)
{
    assert(clock == QEMU_CLOCK_VIRTUAL);
    timer = (QEMUTimer){call, opaque, 0, false};
    return &timer;
}

static void timer_mod(QEMUTimer *t, int64_t due)
{
    assert(t == &timer && due > virtual_ns && pthread_equal(pthread_self(), arm));
    t->due = due;
    t->set = true;
}

static void qemu_add_exit_notifier(Notifier *notifier)
{
    at_exit = notifier;
}

static atomic_int readers;

static void rcu_register_thread(void)
{
    ++readers;
}

static void rcu_unregister_thread(void)
{
    --readers;
}
#endif

#include "../hardware/lumo-utgard.h"

enum { GP_COMMAND = 0x20, GP_RAW = 0x24, GP_STATUS = 0x68, PP_STATUS = 8, PP_COMMAND = 12, PP_RAW = 0x20 };
static const unsigned pp_line[] = {36, 38, 43, 93};

static uint32_t get(unsigned page, unsigned reg)
{
    return bus->read(device, page * 4096 + reg, 4);
}

static void put(unsigned page, unsigned reg, uint32_t value)
{
    bus->write(device, page * 4096 + reg, value, 4);
}

/* Every frame has a command list, tile lists and an image of its own. */
static uint32_t list_of(unsigned frame)
{
    return COMMANDS + 256 * frame;
}

static void write_frame(unsigned frame)
{
    const uint32_t words[] = {
        512, 0x1000010b, 0, 0x1000010c, 3 << 24, 0x10000109, 4, 0x30000000,
        list_of(frame) + 128, 0x28000003, 0, 0x10000107, 0x42800000, 0x10000108,
        0, 0x10000105, 0x41800000, 0x10000106, 0x3000, 0x10000103, 0x4000, 0x10000104, 0, 0x50000000
    };
    memcpy(dram + list_of(frame) / 4, words, sizeof(words));
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t tiles = 0x8000 + 1024 * frame + 32 * i;
        dram[list_of(frame) / 4 + 32 + i] = tiles;
        const uint32_t stream[] = {0, 0xb8000000 | i, 0xe0000002 | tiles >> 3, 0xb0000000, 0, 0xbc000000};
        memcpy(dram + (STREAMS + 256 * frame + 32 * i) / 4, stream, sizeof(stream));
    }
}

static void start_geometry(unsigned frame)
{
    const uint32_t regs[] = {0x7000, 0x7000, list_of(frame), list_of(frame) + 96, 0x3000, 0x4000};
    for (unsigned i = 0; i < 6; ++i) {
        put(0, 4 * i, regs[i]);
    }
    put(0, GP_COMMAND, 16);
    put(0, GP_COMMAND, 2);
}

static void start_pixels(unsigned frame, unsigned core, unsigned tile, uint32_t color)
{
#ifdef LUMO_SX7A_488
    /* Tests name the color in framebuffer order. Encode the PP clear. */
    color = sx7_swap_rb(color);
#endif
    unsigned regs = 8 + 2 * core;
    const uint32_t unit[] = {2, IMAGES + 4096 * frame, 3, 0, 0, 32};
    put(regs, 0, STREAMS + 256 * frame + 32 * tile);
    for (unsigned i = 6; i < 10; ++i) {
        put(regs, 4 * i, color);
    }
    for (unsigned i = 0; i < 6; ++i) {
        put(regs, 0x100 + 4 * i, unit[i]);
    }
    put(regs + 1, PP_COMMAND, 64);
}

/* The color of one tile of a frame's image. */
static uint32_t image(unsigned frame, unsigned tile)
{
    const uint32_t *pixels = dram + (IMAGES + 4096 * frame) / 4 + 16 * tile;
    for (unsigned i = 0; i < 256; ++i) {
        assert(ldl_le_p(pixels + i / 16 * 64 + i % 16) == ldl_le_p(pixels));
    }
    return ldl_le_p(pixels);
}

/* Prepare a core that was just reset for its next job. */
static void rearm_geometry(void)
{
    assert(!level[40] && get(0, GP_RAW) == 1 << 19 && !get(0, GP_STATUS));
    put(0, GP_RAW + 4, ~0u);
    put(0, GP_RAW + 8, 0x706e47);
}

static void rearm_pixels(unsigned core)
{
    unsigned page = 9 + 2 * core;
    assert(!level[pp_line[core]] && get(page, PP_RAW) == 1 << 12 && !get(page, PP_STATUS));
    put(page, PP_RAW + 4, ~0u);
    put(page, PP_RAW + 8, 0xf19);
}

/* What the driver does after an interrupt, with the state it relies on. */
static void end_geometry(uint32_t raw)
{
    assert(level[40] && get(0, GP_RAW) == raw && !(get(0, GP_STATUS) & 10));
    put(0, GP_COMMAND, 0x400);
    rearm_geometry();
}

static void end_pixels(unsigned core, uint32_t raw)
{
    unsigned page = 9 + 2 * core;
    assert(level[pp_line[core]] && get(page, PP_RAW) == raw && !(get(page, PP_STATUS) & 1));
    put(page, PP_COMMAND, 0x80);
    rearm_pixels(core);
}

static void power_up(void)
{
    static Object owner;
    static qemu_irq lines[64];
    for (unsigned i = 0; i < 64; ++i) {
        lines[i] = i + 32;
    }
    dram[DIRECTORY / 4] = PAGES | 1;
    for (unsigned page = 3; page < DRAWN / 4096; ++page) {
        dram[PAGES / 4 + page] = page * 4096 | 7;
    }
    for (unsigned frame = 0; frame < FRAMES; ++frame) {
        write_frame(frame);
    }
    gpu_init(&owner, lines);
    for (unsigned mmu = 3; mmu < 8; ++mmu) {
        put(mmu, 0, DIRECTORY);
        put(mmu, 8, 0);
    }
    rearm_geometry();
    for (unsigned core = 0; core < 4; ++core) {
        rearm_pixels(core);
    }
}

#ifdef LUMO_SX7A_488
#define PIXELS (((1u << SX7_CORES) - 1) & ~(1u << SX7_GEOMETRY))
#define ALL (PIXELS | 1u << SX7_GEOMETRY)

static sem_t gate;
static atomic_uint arrived;
static unsigned order[8], runs;

static bool gated_run(void *opaque, unsigned core, SX7GpuJob *job)
{
    assert(!pthread_equal(pthread_self(), arm) && readers == 1);
    ++arrived;
    while (sem_wait(&gate)) {}
    order[runs++ % 8] = core;
    return gpu_run(opaque, core, job);
}

static void allow(unsigned jobs)
{
    while (jobs--) {
        sem_post(&gate);
    }
}

/* Wait until the worker stands at the gate with its nth job. */
static void reach(unsigned n)
{
    while (arrived < n) {
        sched_yield();
    }
    assert(arrived == n);
}

static SX7JobState state(unsigned core)
{
    SX7GpuJobs *q = &((SX7GPU *)device)->jobs;
    qemu_mutex_lock(&q->lock);
    SX7JobState now = q->core[core].state;
    qemu_mutex_unlock(&q->lock);
    return now;
}

static void main_loop(void)
{
    if (atomic_exchange(&bottom_half.scheduled, false)) {
        bottom_half.call(bottom_half.opaque);
    }
    if (timer.set && (!stopped || virtual_ns >= timer.due)) {
        virtual_ns = virtual_ns > timer.due ? virtual_ns : timer.due;
        timer.set = false;
        timer.call(timer.opaque);
    }
}

/* Run the main loop until these cores have reported their jobs. */
static void deliver(unsigned cores)
{
    for (unsigned i = 0; i < SX7_CORES; ++i) {
        while ((cores >> i & 1) && state(i) != SX7_JOB_NONE) {
            sched_yield();
            main_loop();
        }
    }
}

static uint32_t counter(unsigned index)
{
    return sx7_get(video, 0x6300 + 4 * index, 4);
}

static uint32_t rejected(SX7Stage stage)
{
    return counter(6 + stage);
}

static void draw_geometry(unsigned frame)
{
    start_geometry(frame);
    allow(1);
    deliver(ALL);
    end_geometry(2);
}

/* Draw the last tiles of a frame, each on the core of the same number. */
static void draw_tiles(unsigned frame, unsigned first, uint32_t color)
{
    uint32_t count = counter(0);
    uint64_t *writes = (uint64_t *)(video + SX7A_GPU_WRITES);
    uint64_t before = __atomic_load_n(writes, __ATOMIC_RELAXED);
    for (unsigned i = first; i < 4; ++i) {
        start_pixels(frame, i, i, color);
    }
    allow(4 - first);
    deliver(PIXELS);
    for (unsigned i = first; i < 4; ++i) {
        end_pixels(i, 1);
        assert(image(frame, i) == color);
    }
    assert(counter(0) == count + 1);
    assert(__atomic_load_n(writes, __ATOMIC_RELAXED) - before == (4 - first) * 1024);
}

/* The ARM goes on while a core works. Registers written for the next job
 * do not change the one that has begun. */
static void beside_the_arm(void)
{
    start_geometry(0);
    reach(1);
    main_loop();
    assert(get(0, GP_STATUS) == 8 && !get(0, GP_RAW) && !level[40]);
    for (unsigned i = 0; i < 6; ++i) {
        put(0, 4 * i, 0);
    }
    put(3, 0, 0);
    allow(1);
    deliver(ALL);
    assert(get(0, 0x84) == list_of(0) + 96 && !get(0, 0x80));
    end_geometry(2);
    put(3, 0, DIRECTORY);

    for (unsigned core = 0; core < 4; ++core) {
        start_pixels(0, core, 3 - core, 0xff102030);
        for (unsigned i = 0; i < 256; ++i) {
            put(8 + 2 * core, 4 * i, 0x55555555);
        }
    }
    reach(2);
    main_loop();
    for (unsigned core = 0; core < 4; ++core) {
        assert(get(9 + 2 * core, PP_STATUS) == 1 && !get(9 + 2 * core, PP_RAW));
        assert(!level[pp_line[core]] && !image(0, core));
    }
    allow(1);
    deliver(1u << SX7_PIXEL);
    end_pixels(0, 1);
    assert(!level[38] && image(0, 3) == 0xff102030);
    allow(3);
    deliver(ALL);
    for (unsigned core = 1; core < 4; ++core) {
        end_pixels(core, 1);
        assert(image(0, 3 - core) == 0xff102030);
    }
    assert(!warnings && !faults);
}

/* A frame with a triangle, compared with the one that sx7a_jobs.h drew. */
static void drawn_frame(void)
{
    enum { STREAM = 40960, OUTPUT = 45056 };
    begin(1);
    vertex(0, 0, 0, 0, 0.5f, 1);
    vertex(0, 1, 12, 0, 0.5f, 1);
    vertex(0, 2, 0, 12, 0.5f, 1);
    shade(true);
    assert(arrays(4, 3, 1, 0) && lit() > 40 && at(2, 2) != at(15, 15));
    const uint32_t stream[] = {0, 0xb8000000, 0xe0000002 | LIST >> 3, 0xb0000000, 0, 0xbc000000};
    memcpy(ram + STREAM / 4, stream, sizeof(stream));
    memcpy(dram + DRAWN / 4, ram, sizeof(ram));
    dram[(DRAWN + ROOT) / 4] += DRAWN;
    for (unsigned page = 3; page < sizeof(ram) / 4096; ++page) {
        dram[(DRAWN + TABLE) / 4 + page] += DRAWN;
    }

    unsigned n = arrived;
    uint32_t passes = counter(1), shapes = counter(2) + counter(3);
    put(3, 0, DRAWN + ROOT);
    put(4, 0, DRAWN + ROOT);
    for (unsigned i = 0; i < 6; ++i) {
        put(0, 4 * i, gp_regs[i]);
    }
    put(0, GP_COMMAND, 3);
    reach(n + 1);
    assert(get(0, GP_STATUS) == 10);
    allow(1);
    deliver(ALL);
    assert(get(0, 0x80) == gp_regs[1] && get(0, 0x84) == gp_regs[3]);
    end_geometry(3);
    const uint32_t frame[] = {STREAM, 0, 0, 0, 0x123456, 0x5a, 0xff000000, 0xff000000, 0xff000000, 0xff000000};
    const uint32_t unit[] = {2, OUTPUT, 3, 0, 0, 8};
    for (unsigned i = 0; i < 10; ++i) {
        put(8, 4 * i, frame[i]);
    }
    for (unsigned i = 0; i < 6; ++i) {
        put(8, 0x100 + 4 * i, unit[i]);
    }
    put(9, PP_COMMAND, 64);
    allow(1);
    deliver(ALL);
    end_pixels(0, 1);
    assert(!memcmp(dram + (DRAWN + OUTPUT) / 4, pass.pixels, 1024));
    assert(counter(1) == passes + 1 && counter(2) + counter(3) > shapes);
    put(3, 0, DIRECTORY);
    put(4, 0, DIRECTORY);
}

/* The interrupt waits until the TV would have finished the job, however
 * early the host has. A host that takes longer is counted. */
static void takes_time(void)
{
    uint64_t *report = (uint64_t *)(video + GPU_TIME_PAGE), before[7];
    memcpy(before, report, sizeof(before));
    unsigned n = arrived;
    int64_t begin = virtual_ns;
    stopped = true;
    start_geometry(4);
    reach(n + 1);
    allow(1);
    while (state(SX7_GEOMETRY) != SX7_JOB_DONE) {
        sched_yield();
    }
    while (!timer.set) {
        main_loop();
    }
    int64_t due = timer.due;
    assert(due - begin >= 10000 && due - begin < 1000000);
    virtual_ns = due - 1;
    main_loop();
    assert(!level[40] && get(0, GP_STATUS) == 8);
    virtual_ns = due;
    main_loop();
    end_geometry(2);
    assert(report[0] + report[2] == before[0] + before[2] + 1 && report[5] == before[5]);

    n = arrived;
    start_pixels(4, 0, 0, 5);
    reach(n + 1);
    virtual_ns += 50000000;             /* the host needs 50 ms */
    allow(1);
    deliver(ALL);
    end_pixels(0, 1);
    assert(report[5] == before[5] + 1 && report[6] > 49000000 && report[6] < 50000000);
    stopped = false;
    draw_tiles(4, 1, 5);
}

/* A second start changes nothing until the ARM has seen the first end. */
static void busy_core(void)
{
    unsigned n = arrived;
    start_geometry(1);
    reach(n + 1);
    put(0, GP_COMMAND, 3);
    assert(faults == 1 && get(0, GP_STATUS) == 8);
    allow(1);
    deliver(ALL);
    end_geometry(2);
    faults = 0;
    n = arrived;
    start_pixels(1, 0, 0, 1);
    reach(n + 1);
    start_pixels(1, 0, 1, 2);
    assert(faults == 1);
    allow(1);
    while (state(SX7_PIXEL) != SX7_JOB_DONE) {
        sched_yield();
    }
    start_pixels(1, 0, 1, 3);
    assert(faults == 2);
    deliver(ALL);
    end_pixels(0, 1);
    assert(image(1, 0) == 1 && !image(1, 1) && arrived == n + 1);
    draw_tiles(1, 1, 1);
    faults = 0;
}

/* Pixel jobs make room for geometry jobs, so they overtake them. */
static void pixels_first(void)
{
    draw_geometry(2);
    unsigned n = arrived, first = runs;
    start_pixels(2, 2, 2, 7);
    reach(n + 1);
    start_geometry(3);
    start_pixels(2, 3, 3, 7);
    start_pixels(2, 0, 0, 7);
    start_pixels(2, 1, 1, 7);
    allow(5);
    deliver(ALL);
    const unsigned expected[] = {SX7_PIXEL + 2, SX7_PIXEL + 3, SX7_PIXEL, SX7_PIXEL + 1, SX7_GEOMETRY};
    for (unsigned i = 0; i < 5; ++i) {
        assert(order[(first + i) % 8] == expected[i]);
    }
    end_geometry(2);
    for (unsigned core = 0; core < 4; ++core) {
        end_pixels(core, 1);
    }
    draw_tiles(3, 0, 8);
}

/* Let the worker go on once the ARM sleeps in a reset. */
static void *open_gate(void *opaque)
{
    const unsigned *plan = opaque;
    while (asleep == plan[0]) {
        sched_yield();
    }
    allow(plan[1]);
    return NULL;
}

/* A reset that has to wait for the core's job, the nth from now to end. */
static void slow_reset(unsigned page, unsigned reg, uint32_t command, unsigned n)
{
    pthread_t helper;
    unsigned plan[] = {asleep, n};
    pthread_create(&helper, NULL, open_gate, plan);
    put(page, reg, command);
    assert(asleep > plan[0]);
    pthread_join(helper, NULL);
}

/* After a reset the driver frees the memory of the job. The model must be
 * done with it by then, and no interrupt may follow. */
static void resets(void)
{
    for (unsigned hard = 0; hard < 2; ++hard) {
        draw_geometry(4);
        unsigned n = arrived;
        start_pixels(4, 0, 0, 9 + hard);
        reach(n + 1);
        slow_reset(9, PP_COMMAND, hard ? 0x20 : 0x80, 1);
        assert(image(4, 0) == 9 + hard);
        rearm_pixels(0);
        /* The main loop learns of the end only now, during the next job. */
        start_pixels(4, 0, 1, 9 + hard);
        reach(n + 2);
        assert(bottom_half.scheduled);
        main_loop();
        assert(get(9, PP_STATUS) == 1 && !get(9, PP_RAW) && !level[36]);
        /* A pixel job that only waits still ends its part of the pass. */
        start_pixels(4, 1, 2, 9 + hard);
        slow_reset(11, PP_COMMAND, 0x20, 2);
        rearm_pixels(1);
        deliver(ALL);
        end_pixels(0, 1);
        assert(!level[38] && image(4, 2) == 9 + hard);
        draw_tiles(4, 3, 9 + hard);

        n = arrived;
        start_geometry(4);
        reach(n + 1);
        slow_reset(0, GP_COMMAND, hard ? 0x20 : 0x400, 1);
        main_loop();
        rearm_geometry();
        draw_tiles(4, 0, 0);
    }

    /* A geometry job that only waits is dropped, and so is an unseen end. */
    draw_geometry(5);
    unsigned n = arrived, before = asleep;
    start_pixels(5, 0, 0, 11);
    reach(n + 1);
    start_geometry(6);
    put(0, GP_COMMAND, 0x400);
    rearm_geometry();
    allow(1);
    while (state(SX7_PIXEL) != SX7_JOB_DONE) {
        sched_yield();
    }
    put(9, PP_COMMAND, 0x80);
    main_loop();
    rearm_pixels(0);
    assert(asleep == before && arrived == n + 1);
    draw_tiles(5, 1, 11);
    start_pixels(6, 0, 0, 12);
    allow(1);
    deliver(ALL);
    end_pixels(0, 16);
    assert(rejected(SX7_STAGE_BATCH) == 1 && warnings == 1);
}

/* Four passes can wait for their pixel jobs. */
static void crowd(void)
{
    for (unsigned frame = 0; frame < SX7_PENDING; ++frame) {
        draw_geometry(frame);
    }
    unsigned n = arrived, waits = crowded;
    start_geometry(4);
    while (crowded == waits) {
        sched_yield();
    }
    allow(5);
    for (unsigned i = 0; i < 4; ++i) {
        assert(state(SX7_GEOMETRY) == SX7_JOB_WAITING);
        start_pixels(1, i, i, 13);
        deliver(PIXELS);
        end_pixels(i, 1);
    }
    deliver(ALL);
    end_geometry(2);
    assert(arrived == n + 5);

    /* The list of a cancelled frame needs no more room. */
    waits = crowded;
    draw_geometry(2);
    assert(crowded == waits);

    /* Without any pixel job, the oldest pass is given up. That is frame 0.
     * Frame 2 has just begun again. */
    room_expires = true;
    draw_geometry(5);
    room_expires = true;
    draw_geometry(6);
    assert(crowded == waits && !room_expires && rejected(SX7_STAGE_BATCH) == 1);
    static const uint8_t lost[] = {0, 3}, kept[] = {4, 2, 5, 6};
    for (unsigned i = 0; i < 2; ++i) {
        start_pixels(lost[i], 0, 0, 14);
        allow(1);
        deliver(ALL);
        end_pixels(0, 16);
        assert(rejected(SX7_STAGE_BATCH) == 2 + i && image(lost[i], 0) != 14);
    }
    for (unsigned i = 0; i < 4; ++i) {
        draw_tiles(kept[i], 0, 14);
    }
}

/* The log gets one line, however many jobs fail. */
static void rejections(void)
{
    put(3, 8, 1);
    start_geometry(0);
    put(3, 8, 0);
    put(4, 8, 1);
    start_pixels(0, 0, 0, 1);
    put(4, 8, 0);
    allow(2);
    deliver(ALL);
    end_geometry(2048);
    end_pixels(0, 16);
    assert(rejected(SX7_STAGE_MMU) == 2 && warnings == 1);

    /* A job without a usable list waits for no room and takes none away,
     * not even from the oldest pass. */
    for (unsigned frame = 0; frame < SX7_PENDING; ++frame) {
        draw_geometry(frame);
    }
    for (unsigned frame = 1; frame < SX7_PENDING; ++frame) {
        draw_tiles(frame, 0, 16);
    }
    unsigned waits = crowded, lost = rejected(SX7_STAGE_BATCH);
    dram[list_of(5) / 4 + 8] ^= 1;
    start_geometry(5);
    allow(1);
    deliver(ALL);
    dram[list_of(5) / 4 + 8] ^= 1;
    end_geometry(2048);
    assert(crowded == waits && rejected(SX7_STAGE_BATCH) == lost + 1);
    draw_tiles(0, 0, 16);
}

/* The driver starts each job as soon as it can. */
static void many_frames(void)
{
    enum { COUNT = 400 };
    unsigned begun = 0, ready = 0, next[4] = {0}, done[4] = {0};
    bool shaping = false, filling[4] = {false};
    uint32_t passes = counter(0);
    allow(5 * COUNT);
    for (unsigned oldest = 0; oldest < COUNT;) {
        main_loop();
        if (level[40]) {
            end_geometry(2);
            shaping = false;
            ++ready;
        }
        if (!shaping && begun < COUNT && begun < oldest + FRAMES) {
            start_geometry(begun++ % FRAMES);
            shaping = true;
        }
        oldest = COUNT;
        for (unsigned i = 0; i < 4; ++i) {
            if (level[pp_line[i]]) {
                end_pixels(i, 1);
                filling[i] = false;
                assert(image(done[i]++ % FRAMES, i) == next[i]);
            }
            if (!filling[i] && next[i] < ready) {
                start_pixels(next[i] % FRAMES, i, i, next[i] + 1);
                filling[i] = true;
                ++next[i];
            }
            oldest = done[i] < oldest ? done[i] : oldest;
        }
        sched_yield();
    }
    assert(counter(0) == passes + COUNT && !faults);
}

static void *open_at_exit(void *opaque)
{
    SX7GpuJobs *q = opaque;
    for (bool stop = false; !stop;) {
        sched_yield();
        qemu_mutex_lock(&q->lock);
        stop = q->stop;
        qemu_mutex_unlock(&q->lock);
    }
    allow(5);
    return NULL;
}

/* The worker ends the job that it has begun and starts no other. */
static void leave(void)
{
    pthread_t helper;
    draw_geometry(7);
    unsigned n = arrived;
    start_pixels(7, 0, 0, 15);
    start_pixels(7, 1, 1, 15);
    reach(n + 1);
    pthread_create(&helper, NULL, open_at_exit, &((SX7GPU *)device)->jobs);
    at_exit->notify(at_exit, NULL);
    pthread_join(helper, NULL);
    assert(arrived == n + 1 && image(7, 0) == 15 && image(7, 1) != 15);
    assert(state(SX7_PIXEL + 1) == SX7_JOB_WAITING && !readers);

    free(device);
    unsigned before = idle;
    power_up();                         /* another one, which has nothing to do */
    while (idle == before) {
        sched_yield();
    }
    at_exit->notify(at_exit, NULL);
    assert(!readers);
}
#else
/* The SX7B board ends each job inside the register write. */
static void at_once(void)
{
    start_geometry(0);
    assert(get(0, 0x84) == list_of(0) + 96);
    end_geometry(2);
    for (unsigned core = 0; core < 4; ++core) {
        start_pixels(0, core, core, 0xff102030);
        end_pixels(core, 1);
        assert(image(0, core) == 0xff102030);
    }
    start_pixels(0, 0, 0, 1);
    end_pixels(0, 16);
    put(3, 8, 1);
    start_geometry(0);
    end_geometry(2048);
    assert(image(0, 0) == 0xff102030 && warnings == 1 && !faults);
}
#endif

int main(void)
{
    alarm(60);                          /* a lost job would wait forever */
    arm = pthread_self();
    power_up();
#ifdef LUMO_SX7A_488
    sem_init(&gate, 0, 0);
    ((SX7GPU *)device)->jobs.run = gated_run;
    beside_the_arm();
    drawn_frame();
    takes_time();
    busy_core();
    pixels_first();
    resets();
    crowd();
    rejections();
    many_frames();
    leave();
#else
    at_once();
#endif
    return 0;
}
