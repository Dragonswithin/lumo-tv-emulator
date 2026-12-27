/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Runs the M60-D1's Mali jobs on a host thread of their own.
 *
 * The GPU works beside the ARM cores and raises an interrupt when a job
 * ends. The model needs up to a second of host time for a pass. Drawing it
 * inside the register write that starts it would stop the board's
 * interrupts and devices for that long. The standby controller waits 52
 * guest ms for an answer, then the next message overwrites the first, and
 * a remote key is lost.
 *
 * gpu_jobs_start() copies what a job needs and returns. One worker runs the
 * jobs one at a time, pixel jobs first, in the order they were started. A
 * geometry job waits until `room` reports space for its pass, which only
 * pixel jobs make. `room` and `run` execute on the worker without QEMU's
 * global lock. They may use guest memory and state that only the GPU
 * touches, never a register. `finish` executes in the main loop. It and
 * all other functions here need the global lock, so the lock below is the
 * only one that the worker ever waits for.
 *
 * The guest's GPU is slower than the model. `run` leaves the job's time on
 * the TV in `ns` (lumo-gpu-time.h), and `finish` waits until that much of
 * the guest's virtual clock has passed since the start command.
 *
 * A core holds one job until `finish` has seen it. gpu_jobs_settle() ends
 * that job for a reset, because the driver reuses its memory afterwards.
 * The worker ends with the process. lumo-utgard.h owns the registers, and
 * lumo-sx7.c includes QEMU's thread headers. */
#ifndef LUMO_GPU_JOBS_H
#define LUMO_GPU_JOBS_H

enum { SX7_GEOMETRY, SX7_PIXEL, SX7_CORES = SX7_PIXEL + 4 };

/* The driver starts the pixel jobs of a finished geometry job at once. If
 * none has arrived after this many host ms, `run` has to make room. */
#define SX7_ROOM_MS 1000

typedef struct {
    uint32_t command, root;           /* start command and page directory */
    uint32_t registers[256];
    uint64_t start, ns;               /* virtual time of the start, and how long it takes */
    bool paging, completed;
} SX7GpuJob;

typedef enum { SX7_JOB_NONE, SX7_JOB_WAITING, SX7_JOB_RUNNING, SX7_JOB_DONE } SX7JobState;

typedef struct {
    QemuThread thread;
    QemuMutex lock;                   /* guards states, orders and stop */
    QemuCond wake, idle;
    struct {
        SX7JobState state;
        uint64_t order;
        SX7GpuJob job;                /* the worker's while it waits or runs */
    } core[SX7_CORES];
    uint64_t starts;
    bool stop;
    QEMUBH *deliver;
    QEMUTimer *due;                   /* the next finished job that still waits */
    Notifier exit;
    bool (*room)(void *opaque, const SX7GpuJob *job);
    bool (*run)(void *opaque, unsigned core, SX7GpuJob *job);
    void (*finish)(void *opaque, unsigned core, const SX7GpuJob *job, uint64_t late);
    void *opaque;
} SX7GpuJobs;

/* The core whose job is next, or SX7_CORES. */
static unsigned gpu_jobs_next(const SX7GpuJobs *q)
{
    unsigned next = SX7_CORES;
    for (unsigned i = SX7_PIXEL; i < SX7_CORES; ++i) {
        if (q->core[i].state == SX7_JOB_WAITING &&
            (next == SX7_CORES || q->core[i].order < q->core[next].order)) {
            next = i;
        }
    }
    return next == SX7_CORES && q->core[SX7_GEOMETRY].state == SX7_JOB_WAITING ? SX7_GEOMETRY : next;
}

static void *gpu_jobs_worker(void *opaque)
{
    SX7GpuJobs *q = opaque;
    bool late = false;
    rcu_register_thread();
    qemu_mutex_lock(&q->lock);
    while (!q->stop) {
        unsigned core = gpu_jobs_next(q);
        if (core == SX7_CORES) {
            qemu_cond_wait(&q->wake, &q->lock);
            continue;
        }
        if (core == SX7_GEOMETRY && !late && !q->room(q->opaque, &q->core[core].job)) {
            late = !qemu_cond_timedwait(&q->wake, &q->lock, SX7_ROOM_MS);
            continue;
        }
        late = false;
        SX7GpuJob *job = &q->core[core].job;
        q->core[core].state = SX7_JOB_RUNNING;
        qemu_mutex_unlock(&q->lock);
        job->completed = q->run(q->opaque, core, job);
        qemu_mutex_lock(&q->lock);
        q->core[core].state = SX7_JOB_DONE;
        qemu_cond_broadcast(&q->idle);
        qemu_bh_schedule(q->deliver);
    }
    qemu_mutex_unlock(&q->lock);
    rcu_unregister_thread();
    return NULL;
}

static void gpu_jobs_deliver(void *opaque)
{
    SX7GpuJobs *q = opaque;
    uint64_t now = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL), next = UINT64_MAX;
    for (unsigned i = 0; i < SX7_CORES; ++i) {
        const SX7GpuJob *job = &q->core[i].job;
        qemu_mutex_lock(&q->lock);
        bool done = q->core[i].state == SX7_JOB_DONE;
        uint64_t due = done ? job->start + job->ns : 0;
        if (done && due > now) {
            next = due < next ? due : next;
            done = false;
        }
        if (done) {
            q->core[i].state = SX7_JOB_NONE;
        }
        qemu_mutex_unlock(&q->lock);
        if (done) {
            q->finish(q->opaque, i, job, now - due);
        }
    }
    if (next != UINT64_MAX) {
        timer_mod(q->due, next);
    }
}

/* False if the core still has a job, which its driver never lets happen. */
static bool gpu_jobs_start(SX7GpuJobs *q, unsigned core, const SX7GpuJob *job)
{
    qemu_mutex_lock(&q->lock);
    bool free = q->core[core].state == SX7_JOB_NONE;
    if (free) {
        q->core[core].job = *job;
        q->core[core].job.start = qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
        q->core[core].order = ++q->starts;
        q->core[core].state = SX7_JOB_WAITING;
        qemu_cond_signal(&q->wake);
    }
    qemu_mutex_unlock(&q->lock);
    return free;
}

/* Returns once the core's job cannot touch guest memory any more. A pixel
 * job still runs, because its pass counts on it. A geometry job that has
 * not begun leaves nothing behind. */
static void gpu_jobs_settle(SX7GpuJobs *q, unsigned core)
{
    qemu_mutex_lock(&q->lock);
    while (q->core[core].state == SX7_JOB_RUNNING ||
           (q->core[core].state == SX7_JOB_WAITING && core != SX7_GEOMETRY)) {
        qemu_cond_wait(&q->idle, &q->lock);
    }
    q->core[core].state = SX7_JOB_NONE;
    qemu_mutex_unlock(&q->lock);
}

static void gpu_jobs_exit(Notifier *notifier, void *data)
{
    SX7GpuJobs *q = container_of(notifier, SX7GpuJobs, exit);
    (void)data;
    qemu_mutex_lock(&q->lock);
    q->stop = true;
    qemu_cond_signal(&q->wake);
    qemu_mutex_unlock(&q->lock);
    qemu_thread_join(&q->thread);
}

/* The caller sets the callbacks and `opaque` first and clears the rest. */
static void gpu_jobs_init(SX7GpuJobs *q)
{
    qemu_mutex_init(&q->lock);
    qemu_cond_init(&q->wake);
    qemu_cond_init(&q->idle);
    q->deliver = qemu_bh_new(gpu_jobs_deliver, q);
    q->due = timer_new_ns(QEMU_CLOCK_VIRTUAL, gpu_jobs_deliver, q);
    qemu_thread_create(&q->thread, "sx7-gpu", gpu_jobs_worker, q, QEMU_THREAD_JOINABLE);
    q->exit.notify = gpu_jobs_exit;
    qemu_add_exit_notifier(&q->exit);
}
#endif
