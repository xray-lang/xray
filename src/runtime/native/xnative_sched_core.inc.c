/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_core.inc.c - Processors, run queues and the threads that run them
 *
 * KEY CONCEPT:
 *   An execution has N processors: the right to run guest code. A thread
 *   runs guest code only while it holds one. Each processor owns a run
 *   queue: a ring that only its holder pushes to and pops from, plus a slot
 *   for the task its holder woke last. Idle runners steal half of another
 *   ring at a time. The entry thread is runner 0 and starts holding
 *   processor 0; with one processor no other thread starts until a foreign
 *   call blocks. Ready tasks move through the queues without the scheduler
 *   lock, and a task that finishes with nobody watching completes with one
 *   compare-and-swap. Task records come a slab at a time, and a free one
 *   rests in the cache of the processor that retired it. The lock guards
 *   the shared queue and every cold path.
 *   A thread entering a foreign call gives its processor away, at once or
 *   once the call lasts, and takes one back before it runs guest code
 *   again; meanwhile another thread runs the queued tasks. A root that
 *   never needs the entry thread becomes an ordinary task, its root
 *   continuation, at its first wait; any other root stays on the entry
 *   thread. With one processor and no main domain the entry runs every
 *   task; otherwise it runs only the root and main-domain tasks and lends
 *   its processor out whenever it has none of those to run.
 *   Work that can run on one thread only never waits for another task's
 *   step to end. The entry of a program that uses its main domain, and the
 *   thread of each pinned task, therefore hold a processor made for them
 *   alone: a dedicated one, beyond the N, which no other thread takes. It
 *   carries no ordinary task, so its holder queues those in the shared
 *   queue. It counts as live only while its thread runs. No
 *   thread starts on a pinned thread, whose foreign code may have changed
 *   what a new thread inherits: the monitor starts it instead.
 */

enum { SCHED_TIMER_POLL_NS = 1000000 };
/* The monitor samples twice this far apart before it calls a foreign call
 * long, and backs off to the maximum while nothing can be retaken. A
 * foreign call does not wake it: like Go's sysmon, it finds a long call
 * within its own period, so a short call costs no signal. */
enum { SCHED_MONITOR_MIN_NS = 20000, SCHED_MONITOR_MAX_NS = 10000000 };
enum { SCHED_MONITOR_DEEP = 1u, SCHED_MONITOR_CALLS = 2u, SCHED_MONITOR_PARKED = 4u };
/* A step that has run this long without yielding is a long computation:
 * while work waits and no processor is free, the monitor puts one more
 * processor into circulation for it, at most one per base processor. */
#define SCHED_LONG_NS UINT64_C(10000000)
/* How long a step that passes checkpoints keeps its processor before one of
 * them yields it to the timers and tasks that wait. */
#define SCHED_TURN_NS UINT64_C(1000000)
/* A core whose processor count follows the CPU limit has the monitor read
 * the limit again this often. */
#define SCHED_QUOTA_NS UINT64_C(1000000000)
/* A task still running this long after its cancellation was requested is
 * reported once, with where it started. */
#define SCHED_CANCEL_REPORT_NS UINT64_C(100000000)
enum { SCHED_CANCEL_WATCH = 8 };
enum { SCHED_QUEUE_SLOTS = 256 };
/* Scheduler metadata up to SCHED_META_CLASSES * 16 bytes (frames, wait
 * records) is cached per processor by 16-byte class while it stays
 * charged to the billing owner, whose lock it then rarely takes. Address
 * sanitizer builds free every block, so a stale use is still caught. */
enum { SCHED_META_CLASS_BYTES = 16, SCHED_META_CLASSES = 32, SCHED_META_CACHE_LIMIT = 64 };
/* Billing credit a processor takes at a time and keeps at most. */
enum { SCHED_META_CREDIT = 16384 };
#if defined(__SANITIZE_ADDRESS__)
#define SCHED_META_CACHED 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SCHED_META_CACHED 0
#endif
#endif
#ifndef SCHED_META_CACHED
#define SCHED_META_CACHED 1
#endif
/* A runner looks at the shared queue and the timers once in this many turns
 * even while its own queue has work. */
enum { SCHED_SHARED_TURNS = 61 };
/* A runner takes its slot this many times in a row while its ring waits. */
enum { SCHED_SLOT_RUNS = 64 };
/* A runner that finds no work keeps looking this long before it sleeps,
 * pausing between looks up to the backoff: every look reads other
 * runners' queue lines, and a producer pays for each reader. */
enum { SCHED_SPIN_NS = 50000, SCHED_SPIN_BACKOFF_NS = 2000 };
/* A thief whose last theft took fewer than the batch waits this long before
 * it looks again, so that a producer's queue fills between looks: each look
 * costs the producer the cache lines it reads, and a fuller queue gives the
 * next look more to take. */
enum { SCHED_STEAL_BATCH = 8, SCHED_STEAL_PACE_NS = 2000 };
/* A thief leaves another runner's slot alone this long, so that a runner
 * about to block can still run the task it just woke. Go waits 3 us; a
 * channel element costs about three times as much here, and a runner that
 * drains a 64-element buffer must finish before its peer is taken. */
enum { SCHED_SLOT_GRACE_NS = 10000 };
enum { SCHED_STEAL_ROUNDS = 4 };
/* Threads beyond the processors exist only for foreign calls that block.
 * Their number starts at the initial limit and grows by the increment up to
 * the maximum while queued work finds no thread for that long. */
enum { SCHED_THREAD_LIMIT = 2048, SCHED_THREAD_MAX_LIMIT = 8192 };
#define SCHED_STALL_NS UINT64_C(100000000)
/* While the system refuses threads, one attempt is made in this time. */
#define SCHED_RETRY_NS UINT64_C(10000000)
#define SCHED_EXHAUSTED_NS UINT64_C(1000000000)
/* Enough for the report on a busy machine. Only a pipe that nobody reads needs all of it. */
#define SCHED_REPORT_NS UINT64_C(3000000000)
/* A worker's call counter is odd inside a foreign call. The monitor marks a
 * long call retaken and gives the worker's processor away. */
#define SCHED_CALL_RETAKEN UINT32_C(0x80000000)

/* Head and tail sit on separate cache lines whatever the base alignment. */
typedef struct XrtRunQueue {
    _Atomic(uint32_t) head;
    uint8_t head_line[124];
    _Atomic(uint32_t) tail;
    /* Holder only: slot tasks taken in a row, and the head as last read.
     * Thieves only advance the head, so a stale copy understates room. */
    uint32_t slot_runs, head_seen;
    XrtTask *_Atomic slot;
    uint8_t tail_line[108];
    XrtTask *_Atomic ring[SCHED_QUEUE_SLOTS];
} XrtRunQueue;

typedef struct XrtProc {
    /* Unused on a dedicated processor. */
    XrtRunQueue queue;
    /* Keeps the holder's fields below off the ring's last line, which
     * thieves read, and, at the end, off the next processor's head, which
     * thieves write. */
    uint8_t queue_end[XRT_LINE_BYTES];
    struct XrtProc *next_free;
    /* Set on a dedicated processor, with the next one of the core's list
     * and its timer wheel, which the base processors keep apart. */
    bool dedicated;
    struct XrtProc *next_dedicated;
    XrtTimerWheel *_Atomic wheel;
    /* Suspensions counted while a thread held this processor; only the
     * holder writes it. */
    _Atomic(uint64_t) suspensions;
    /* Free task records, linked through next: only the holder takes and
     * returns them, anyone may read the count. */
    XrtTask *records;
    _Atomic(uint32_t) record_count;
    /* Cached metadata blocks by class, linked through their first word;
     * only the holder takes and returns them. */
    void *meta[SCHED_META_CLASSES];
    uint8_t meta_count[SCHED_META_CLASSES];
    /* Billing on this processor: credit for new blocks, charged to the
     * owner already, and the counts and references not yet added to it. */
    XrtBillingLedger ledger;
    uint8_t proc_end[XRT_LINE_BYTES];
    /* Frames made while a thread held this processor; another thread
     * that frees one takes the guard, so the list has a line of its own. */
    XrtFrameList frames;
    uint8_t frames_end[XRT_LINE_BYTES];
} XrtProc;

typedef struct XrtRunner {
    xr_thread_t thread;
    struct XrtRunner *next;
    XrtScheduler *scheduler;
    /* Changed only by this runner's thread, under the lock. The monitor
     * gives away the processor of a call it retakes; the runner drops its
     * stale pointer when the call returns. */
    XrtProc *proc;
    /* The dedicated processor of this thread, taken and put back at once
     * and never waited for: a pinned runner's, or the entry's once the
     * program uses its main domain. */
    XrtProc *own;
    /* The ledger of proc while this thread runs with it outside a foreign
     * call, else none; the thread's billing source names this field. */
    XrtBillingLedger *ledger;
    _Atomic(uint32_t) calls;
    /* The foreign call in flight on this thread, for the exhaustion report. */
    const char *_Atomic call_operation;
    _Atomic(uint32_t) call_source;
    /* The monitor's previous sample, read and written under the lock. */
    uint32_t seen;
    /* Odd while this runner runs guest code: a task step, or the root's own
     * code on the entry. The monitor notes when it last saw it change. */
    _Atomic(uint32_t) steps;
    /* The id of the task whose step runs, 0 between steps. */
    _Atomic(uint32_t) task_id;
    /* What the program-alive report shows of the latest task this runner
     * ran, written as it names the task: its name, and its start source with
     * the name's length above bit 32 and RUNNER_TASK_FOREGROUND above that. */
    const char *_Atomic task_name;
    _Atomic(uint64_t) task_label;
    uint32_t steps_seen;
    uint64_t steps_since;
    bool long_counted;
    /* Set by the monitor when it added a processor for the current step;
     * the runner takes it back when the step ends. */
    _Atomic(bool) long_held;
    /* Under the idle lock: listed while it sleeps holding a processor, and
     * woken by a producer that counts it as a spinner. */
    struct XrtRunner *idle_next;
    xr_cond_t wake;
    bool idle, woken;
    /* Only this runner's thread uses these. stole counts the tasks its last
     * theft took, 0 once a search found nothing. */
    bool spinning, entry;
    /* The step whose turn the last checkpoint measured, and since when. */
    uint32_t turn_step;
    uint64_t turn_since;
    /* Under the lock: a worker that gave its processor back from its own
     * loop and has yet to wait as a spare. */
    bool parking;
    uint32_t turn, stole;
    /* The position in its random stream; only its own thread draws. */
    uint64_t random;
    /* A worker's own frame chain and host query slot; the entry thread
     * uses the root's. */
    XrtManagedRoot *frames;
    XrOsFileMetadataOwner metadata;
    /* A pinned runner runs only its own task, which it keeps a reference
     * to, and ends with it. Under the lock: its task, whether that task is
     * ready, and whether the thread has ended and waits for the monitor to
     * join it; while it has its task, the next such runner. */
    bool pinned, pinned_ready, pinned_ended;
    XrtTask *pinned_task;
    struct XrtRunner *pinned_next;
} XrtRunner;

struct XrtMainHost;

struct XrtSchedCore {
    /* First, for the inline holds. */
    XrtSchedHold hold;
    xr_lock_t lock;
    _Atomic(uint64_t) owner;
    /* Parked spare threads wait on spare, threads that want a processor
     * back on returning, the monitor on monitor, the exhaustion report on
     * report and the joiners of a Thread on joined, each under events, a
     * leaf mutex its signallers also take. */
    xr_mutex_t events;
    xr_cond_t spare, returning, monitor, report, joined;
    xr_thread_t monitor_thread;
    uint64_t monitor_sleep_ns;
    uint64_t host_asked_ns; /* When the monitor last asked the host. */
    /* Hosted registrations that can still deliver an external wake. */
    size_t external_waits;
    struct XrtResolveService *resolver;
    struct XrtConnectService *connect;
    struct XrtAcceptShard *acceptors;
    /* proc_count base processors, then as many overflow ones while there
     * are two or more. proc_quota base processors circulate, all of them
     * unless the count follows a CPU limit that allows fewer. An overflow
     * processor circulates only while a long computation holds a base one;
     * proc_live counts every processor circulating. */
    XrtProc *procs;
    unsigned proc_count, proc_total, proc_quota;
    _Atomic(unsigned) proc_live;
    /* Overflow processors out of circulation, under the lock, and how many
     * circulating ones their holders should retire at their next turn. */
    XrtProc *overflow_spare;
    unsigned overflow_live, overflow_peak;
    _Atomic(unsigned) overflow_excess;
    /* Likewise for the CPU limit: base processors it keeps out of
     * circulation, under the lock, and how many circulating ones their
     * holders should withhold at their next turn. The monitor last read the
     * limit at quota_read_ns. */
    _Atomic(unsigned) quota_excess;
    XrtProc *quota_spare;
    uint64_t quota_read_ns;
    /* Steps the monitor found running past SCHED_LONG_NS, counted once each. */
    uint64_t long_steps;
    /* Under the lock: running tasks whose cancellation was requested, copied
     * when it was, so the monitor reads no record; and those it found still
     * in that same step, which it reports outside the lock. A step is named
     * by its runner and the runner's odd step count. */
    struct XrtCancelWatch {
        uint32_t id, source, name_length, step;
        const char *name;
        const XrtRunner *runner;
        uint64_t since;
    } cancel_watch[SCHED_CANCEL_WATCH], cancel_reports[SCHED_CANCEL_WATCH];
    unsigned cancel_watched, cancel_reported;
    /* Each processor's timer wheel, made by its first timer; kept apart
     * from the processors, whose lines their holders write. */
    XrtTimerWheel *_Atomic *wheels;
    /* Every dedicated processor made, read anywhere and only added to: its
     * records, frames and timers stay valid until the core goes. Under the
     * lock: those whose thread has ended, for the next one to use, and how
     * many are held by a running thread. proc_live counts the latter too. */
    XrtProc *_Atomic dedicated;
    XrtProc *dedicated_spare;
    unsigned dedicated_live;
    /* Processors no thread holds, under the lock; the count is a hint. */
    XrtProc *free_procs;
    _Atomic(unsigned) free_count;
    /* Threads waiting to take a processor back, under the lock. They come
     * before spares, and a runner hands its processor over at its next
     * scheduling point while they outnumber the free ones. */
    _Atomic(unsigned) wanted;
    /* Tasks in the shared queue: written under the lock, read anywhere. */
    _Atomic(unsigned) shared;
    /* Each queue entry is one borrowing batch, independent of Task records. */
    struct XrtBatch *batch_first, *batch_last;
    _Atomic(bool) batch_ready;
    /* Sleeping runners keep their processor. A producer wakes one only when
     * nobody spins; a spinner that finds work wakes the next. */
    xr_mutex_t idle_lock;
    XrtRunner *idle_workers;
    _Atomic(unsigned) idle, spinning;
    /* Runners stop claiming while halt is set; it follows failed and an
     * unobserved panic. */
    _Atomic(bool) halt, closing, terminating;
    /* The hold has left solo, so a thread from outside may take the lock. */
    _Atomic(bool) threaded;
    /* The entry thread's wait. A kick sets entry_kick and, while the entry
     * sleeps, signals it under the idle lock. While entry_quiet is set the
     * sleeping entry also wants to hear when a runner goes idle, to test
     * whether the execution is still. */
    _Atomic(bool) entry_kick, entry_sleeping, entry_quiet;
    /* SCHED_MONITOR_DEEP while the monitor sleeps long: a thread that
     * wants its processor back wakes it. SCHED_MONITOR_CALLS while its
     * latest sample saw a call in flight or an eager call opened after it:
     * only then may a call hold queued work up, and only then does a
     * producer that finds every processor busy wake it.
     * SCHED_MONITOR_PARKED, with DEEP, while it
     * sleeps without a timeout because no running thread holds a
     * processor: the first runner to leave idle or take a processor wakes
     * it, and nothing else does. */
    _Atomic(uint8_t) monitor_sleep;
    _Atomic(uint64_t) monitor_rounds;
    XrtExecutionLoan loan;
    /* Runner 0: the thread that started the execution, which runs its root. */
    XrtRunner entry;
    uint64_t entry_thread;
    const XrtTask *entry_until;
    /* A producer outside the scheduler can wake a parked task or root.
     * Keep its registration through producer retirement, even after wake. */
    XrtExternalWait *owned_external_waits;
    XrtRunner *workers;
    struct XrtMainHost *host;
    XrtExecutionFailure failure;
    uint64_t saturated_since;
    /* Threads started, the entry included, and those in a foreign call
     * without a processor. The thread limit beyond the processors is 0
     * until the first start reads the execution's limits. Spares wait for a
     * processor, and spare_wakes of them were woken to take one. Parking
     * workers gave their processor back and are on their way to the pool,
     * where they look for a free one before they wait. */
    unsigned started, streams, calls_out, spares, spare_wakes, parking, limit;
    bool loaned, failed;
    /* Under the lock; a call that opens reads it without. */
    _Atomic(bool) monitor_started;
    /* Pinned runners, under the lock: their threads, which the thread limit
     * does not count; how many have a ready task; those whose thread the
     * monitor still has to start; how many ended and await its join; and
     * worker starts that a pinned thread left to it. The runners that have
     * a task are listed apart, so a task record needs no room for one. */
    unsigned pinned_threads, pinned_ready, pinned_ended, starts_owed;
    XrtRunner *pinned_starting, *pinned_live;
    /* What a system that refuses threads leaves to do, under the lock: the
     * services without a thread, those with one, and the last refusal, which
     * is forgotten once a thread starts. Attempts fail without any progress
     * since stuck_refusals of them, while the runners stood at stuck_mark. */
    XrtServiceThread *services_owed;
    unsigned service_threads;
    uint64_t refused_ns, refusals, stuck_refusals, stuck_mark;
    /* The system's number, or 0 if memory for the thread ran out first. */
    int refused_error;
    bool monitor_refused, stuck, ending_refused;
    /* Calls that do not begin before a monitor starts. */
    unsigned calls_held;
    /* When an idle thread last did the work of a monitor that cannot start. */
    uint64_t stood_in_ns;
    /* There is work for a monitor and the system refuses its thread. */
    _Atomic(bool) unwatched;
};
_Static_assert(offsetof(XrtSchedCore, hold) == 0, "the inline holds find the hold state at the core");

static void sched_kick_entry(XrtSchedCore *);
static void *sched_monitor(void *context);
static void sched_monitor_request(XrtSchedCore *);
static bool runner_on_pinned(const XrtScheduler *);

/* A provider owns a park only until its event is delivered or withdrawn.
 * An entry that sleeps until the execution is still counts the registration.
 * A woken receiver reports through the runner that goes idle after it. An
 * event that wakes nobody, because its receiver left or was woken before,
 * has no such runner and tells the entry itself. */
static void external_wait_end(XrtScheduler *s, XrtTaskPark *registered, bool wake) {
    XrtSchedCore *m = s->core;
    XR_CHECK(xrt_core_lock_held(m) && m->external_waits, "an external registration retires under the core hold");
    XrtTaskPark park = *registered;
    *registered = (XrtTaskPark){0};
    --m->external_waits;
    if (wake && xrt_sched_unpark(s, park)) return;
    if (!m->external_waits && atomic_load_explicit(&m->entry_quiet, memory_order_seq_cst)) sched_kick_entry(m);
}

/* Walks every processor from NULL: the base and overflow ones, then the
 * dedicated ones. */
static XR_AINLINE XrtProc *sched_proc_next(const XrtSchedCore *m, XrtProc *p) {
    if (p && p->dedicated) return p->next_dedicated;
    XrtProc *next = p ? p + 1 : m->procs;
    return next < m->procs + m->proc_total ? next : atomic_load_explicit(&m->dedicated, memory_order_acquire);
}

/* The runner holds its dedicated processor. */
static XR_AINLINE bool runner_dedicated(const XrtRunner *self) {
    return self->own && self->proc == self->own;
}

static XR_THREAD_LOCAL XrtRunner *runner_self;
static void main_host_post(XrtSchedCore *);

static void sched_lock_word(XrtSchedCore *m) {
    xr_lock_acquire(&m->lock);
}

static void sched_unlock_word(XrtSchedCore *m) {
    xr_lock_release(&m->lock);
}

XR_FUNC void xrt_core_lock_slow(XrtSchedCore *m) {
    if (XR_LIKELY(m->hold.solo)) {
        XR_CHECK(m->hold.depth < UINT32_MAX, "scheduler lock nesting stays bounded");
        ++m->hold.depth;
        return;
    }
    uint64_t self = xr_thread_current_id();
    if (atomic_load_explicit(&m->owner, memory_order_relaxed) == self) {
        XR_CHECK(m->hold.depth < UINT32_MAX, "scheduler lock nesting stays bounded");
        ++m->hold.depth;
        return;
    }
    sched_lock_word(m);
    atomic_store_explicit(&m->owner, self, memory_order_relaxed);
    m->hold.depth = 1;
}

XR_FUNC void xrt_core_unlock_slow(XrtSchedCore *m) {
    XR_DCHECK(xrt_core_lock_held(m) && m->hold.depth, "only the holder releases the scheduler lock");
    if (--m->hold.depth) return;
    bool post = m->hold.post_owed;
    m->hold.post_owed = false;
    if (XR_UNLIKELY(!m->hold.solo)) {
        atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
        sched_unlock_word(m);
    }
    if (XR_UNLIKELY(post)) main_host_post(m);
}

XR_FUNC bool xrt_core_lock_held(const XrtSchedCore *m) {
    if (!m) return false;
    return m->hold.solo ? m->hold.depth != 0 : atomic_load_explicit(&m->owner, memory_order_relaxed) == xr_thread_current_id();
}

/* Under the lock, before another thread of the scheduler starts: the solo hold
 * takes the lock word, which nobody else can hold yet. */
static void sched_leave_solo(XrtSchedCore *m) {
    if (!m->hold.solo) return;
    XR_CHECK(m->hold.depth, "a thread starts under the scheduler lock");
    XR_CHECK(xr_lock_try_acquire(&m->lock), "nobody holds the lock of a solo runtime");
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->hold.solo = false;
    atomic_store_explicit(&m->threaded, true, memory_order_seq_cst);
}

/* Called only at a failure landing on the thread that unwound. */
XR_FUNC void xrt_sched_lock_unwind(XrtScheduler *s, uint32_t depth) {
    XrtSchedCore *m = s ? s->core : NULL;
    if (!xrt_core_lock_held(m)) {
        XR_CHECK(!depth, "a landing never loses the scheduler hold it entered with");
        return;
    }
    XR_CHECK(m->hold.depth >= depth, "a landing never regains a released scheduler hold");
    if (m->hold.depth == depth) return;
    m->hold.depth = depth ? depth : 1;
    if (!depth) xrt_core_unlock(m);
}

/* The caller holds the lock exactly once; the wait releases it completely.
 * The waiter takes events before it lets the lock go, and a waker changes
 * the awaited state under the lock and signals under events, so no wakeup
 * falls between the waiter's check and its sleep. Callers wait in loops:
 * a post this thread owes the host loop goes out instead of the wait. */
static void sched_wait(XrtSchedCore *m, xr_cond_t *cond, uint64_t timeout_ns) {
    XR_CHECK(m->hold.depth == 1, "a runner waits only at its outermost scheduler hold");
    XR_CHECK(!m->hold.solo, "a solo runtime has no thread to wait for");
    if (XR_UNLIKELY(m->hold.post_owed)) {
        xrt_core_unlock(m);
        xrt_core_lock(m);
        return;
    }
    xr_mutex_lock(&m->events);
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    m->hold.depth = 0;
    sched_unlock_word(m);
    if (timeout_ns) (void)xr_cond_wait_for_ns(cond, &m->events, timeout_ns);
    else xr_cond_wait(cond, &m->events);
    xr_mutex_unlock(&m->events);
    sched_lock_word(m);
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->hold.depth = 1;
}

static void sched_signal(XrtSchedCore *m, xr_cond_t *cond, bool all) {
    xr_mutex_lock(&m->events);
    if (all) xr_cond_broadcast(cond);
    else xr_cond_signal(cond);
    xr_mutex_unlock(&m->events);
}

/* Wakes a monitor whose sleep state holds every bit of want. Clearing DEEP
 * first lets one waker signal. */
static void sched_wake_monitor(XrtSchedCore *m, uint8_t want) {
    if ((atomic_load_explicit(&m->monitor_sleep, memory_order_relaxed) & want) != want) return;
    if (atomic_fetch_and_explicit(&m->monitor_sleep, (uint8_t)~SCHED_MONITOR_DEEP, memory_order_relaxed) &
            SCHED_MONITOR_DEEP)
        sched_signal(m, &m->monitor, false);
}

/* After a runner left idle or took a processor: a parked monitor looks
 * again. The seq_cst load pairs with the monitor's park, which stores the
 * bit before it reads the idle and free counts. */
static void sched_unpark_monitor(XrtSchedCore *m) {
    if (XR_LIKELY(!(atomic_load_explicit(&m->monitor_sleep, memory_order_seq_cst) & SCHED_MONITOR_PARKED))) return;
    if (atomic_fetch_and_explicit(&m->monitor_sleep, (uint8_t)~(SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP),
            memory_order_seq_cst) & SCHED_MONITOR_PARKED)
        sched_signal(m, &m->monitor, false);
}

static void sched_pause_ns(uint64_t ns) {
    uint64_t start = xr_time_monotonic_ns();
    do {
        for (unsigned i = 0; i < 16; ++i) XR_CPU_PAUSE();
    } while (xr_time_monotonic_ns() - start < ns);
}
