/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_monitor.inc.c - Foreign calls, the monitor and the exhaustion report
 */

/* A foreign call keeps its thread and its task, and its serial turn, if
 * any, passes on. A call that may block costs its runner two stores of its
 * own counter; the monitor gives the runner's processor to another thread
 * only once the call has lasted. A call declared to block gives it up at
 * once. Either way the runner takes a processor back before it returns to
 * guest code. A thread that holds no processor of this execution, inside
 * a call or not, runs no guest code of it meanwhile. */
XR_FUNC void xrt_blocking_enter(void *context) {
    XrtBlockingCall *call = context;
    XrtScheduler *s = xrt_execution_tasks();
    if (!s || s->disposing) return;
    XR_CHECK(call && !call->core, "the host observer supplies a fresh call token");
    XrtSchedCore *m = s->core;
    XrtRunner *self = sched_runner(s);
    call->core = m;
    call->serial = serial_held;
    sched_release_serial(m);
    if (!self || !self->proc) return;
    call->runner = self;
    atomic_store_explicit(&self->call_source, call->source_id, memory_order_relaxed);
    atomic_store_explicit(&self->call_operation, call->operation ? call->operation : "host call",
        memory_order_release);
    /* A call with nothing else to run needs no monitor yet. */
    if (XR_UNLIKELY(!m->monitor_started) && m->loaned &&
        (!queue_empty(&self->proc->queue) || sched_work_visible(s) || xrt_sched_timer_pending(s))) {
        xrt_core_lock(m);
        sched_ensure_monitor(s);
        xrt_core_unlock(m);
    }
    if (call->policy != XRT_BLOCKING_EXTERN_EAGER) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed);
        XR_DCHECK(!(calls & 1u), "foreign calls on one runner do not nest");
        atomic_store_explicit(&self->calls, calls + 1u, memory_order_release);
        return;
    }
    call->eager = true;
    xrt_core_lock(m);
    ++m->calls_out;
    (void)sched_give_proc(s, self);
    xrt_core_unlock(m);
}

XR_FUNC void xrt_blocking_leave(void *context) {
    XrtBlockingCall *call = context;
    XrtSchedCore *m = call->core;
    if (!m) return;
    XrtRunner *self = call->runner;
    bool lost = call->eager;
    if (self) {
        if (!lost) {
            uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed) & ~SCHED_CALL_RETAKEN;
            uint32_t next = (calls + 1u) & ~SCHED_CALL_RETAKEN;
            lost = (atomic_exchange_explicit(&self->calls, next, memory_order_acq_rel) & SCHED_CALL_RETAKEN) != 0;
        }
        atomic_store_explicit(&self->call_operation, NULL, memory_order_release);
    }
    if (XR_UNLIKELY(lost || atomic_load_explicit(&m->terminating, memory_order_acquire))) {
        xrt_core_lock(m);
        /* The exhaustion report reads the calls in flight; the process ends. */
        while (atomic_load_explicit(&m->terminating, memory_order_acquire)) sched_wait(m, &m->report, 0);
        if (lost) {
            --m->calls_out;
            self->proc = NULL;
            (void)sched_reclaim_proc(self->scheduler, self);
        }
        xrt_core_unlock(m);
    }
    call->core = NULL;
    call->runner = NULL;
    call->eager = false;
    if (call->serial) {
        call->serial = false;
        sched_acquire_serial(m);
    }
}

/* ---- the monitor --------------------------------------------------- */

typedef struct XrtBlockingReportRow {
    const char *operation;
    const XrtSourceLocation *location;
} XrtBlockingReportRow;

static int sched_report_order(const void *left, const void *right) {
    const XrtBlockingReportRow *a = left, *b = right;
    int name = strcmp(a->operation, b->operation);
    if (name) return name;
    const XrtSourceLocation *x = a->location, *y = b->location;
    if (!x || !y) return (x != NULL) - (y != NULL);
    size_t length = x->path_length < y->path_length ? x->path_length : y->path_length;
    int path = memcmp(x->path, y->path, length);
    if (path) return path;
    if (x->path_length != y->path_length) return x->path_length < y->path_length ? -1 : 1;
    if (x->line != y->line) return x->line < y->line ? -1 : 1;
    return (x->column > y->column) - (x->column < y->column);
}

static void sched_report_group(const XrtBlockingReportRow *row, size_t count) {
    char number[64];
    int length = snprintf(number, sizeof(number), "  %zu stopped in ", count);
    if (length > 0 && (size_t)length < sizeof(number)) (void)xrt_io_write(2, number, (size_t)length);
    (void)xrt_io_write(2, row->operation, strlen(row->operation));
    const XrtSourceLocation *source = row->location;
    if (source) {
        (void)xrt_io_write(2, " at ", 4);
        xrt_diagnostic_write_escaped(source->path, source->path_length);
        length = snprintf(number, sizeof(number), ":%" PRIu32 ":%" PRIu32, source->line, source->column);
        if (length > 0 && (size_t)length < sizeof(number)) (void)xrt_io_write(2, number, (size_t)length);
    }
    (void)xrt_io_write(2, "\n", 1);
}
static void count_waiting(XrtScheduler *s, XrtTask *task, void *context) {
    TaskState state = atomic_load_explicit(&task->state, memory_order_relaxed);
    *(size_t *)context += (state == TASK_QUEUED || state == TASK_PARKED) &&
        task != atomic_load_explicit(&s->root_task, memory_order_relaxed);
}

/* Copies the calls in flight and the waiting tasks under the lock, then
 * writes without it: a full stderr pipe must not hold the monitor, which
 * keeps the exit deadline. */
static void *sched_reporter(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    size_t capacity = m->started;
    XrtBlockingReportRow *rows = xr_malloc(capacity * sizeof(*rows));
    if (!rows) xr_proc_self_abort(EXIT_FAILURE);
    const XrtSourceMap *map = m->loaned ? &m->loan.map : NULL;
    size_t used = 0;
    for (XrtRunner *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        const char *operation = atomic_load_explicit(&w->call_operation, memory_order_acquire);
        if (!operation || used == capacity) continue;
        uint32_t source = atomic_load_explicit(&w->call_source, memory_order_relaxed);
        rows[used++] = (XrtBlockingReportRow){.operation=operation,
            .location=map && source && source <= map->count ? &map->locations[source - 1] : NULL};
    }
    size_t waiting = 0;
    live_each(s, count_waiting, &waiting);
    unsigned limit = sched_limit(s);
    xrt_core_unlock(m);
    char message[224];
    int length = snprintf(message, sizeof(message),
        "[Fatal] E%04d: blocking call thread limit exhausted (%zu blocked, %zu tasks waiting, limit %u)\n",
        XR_ERR_CORO_BLOCKING_EXHAUSTED, used, waiting, limit);
    if (length > 0 && (size_t)length < sizeof(message)) (void)xrt_io_write(2, message, (size_t)length);
    qsort(rows, used, sizeof(*rows), sched_report_order);
    for (size_t first = 0; first < used;) {
        size_t end = first + 1;
        while (end < used && sched_report_order(rows + first, rows + end) == 0) ++end;
        sched_report_group(rows + first, end - first);
        first = end;
    }
    xr_proc_self_abort(EXIT_FAILURE);
}

/* Under the lock: every returning call now stops, a reporter writes the
 * calls in flight, and the process ends by the deadline whatever happens to
 * the report. No embedding entry point selects this policy. */
static XR_NORET void sched_exhausted(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    atomic_store_explicit(&m->terminating, true, memory_order_seq_cst);
    uint64_t started = xr_time_monotonic_ns();
    xr_thread_t reporter;
    if (xr_thread_create(&reporter, sched_reporter, s)) {
        for (;;) {
            uint64_t now = xr_time_monotonic_ns();
            if (now < started || now - started >= SCHED_REPORT_NS) break;
            sched_wait(m, &m->monitor, SCHED_REPORT_NS - (now - started));
        }
    }
    xr_proc_self_abort(EXIT_FAILURE);
}

/* Under the lock. Queued work that finds no thread for a free processor
 * raises the thread limit once it has stalled long enough; at the maximum
 * it ends the process after the exhaustion delay when the execution asks
 * for that. Returns how soon the monitor must look again, or 0. */
static uint64_t sched_capacity(XrtScheduler *s, bool demand) {
    XrtSchedCore *m = s->core;
    bool starved = demand && m->free_procs && m->spares <= m->spare_wakes &&
        atomic_load_explicit(&m->free_count, memory_order_relaxed) >
            atomic_load_explicit(&m->wanted, memory_order_relaxed) &&
        m->started >= m->proc_count + sched_limit(s);
    if (!starved) {
        m->saturated_since = 0;
        return 0;
    }
    uint64_t now = xr_time_monotonic_ns();
    if (!now) return SCHED_MONITOR_MAX_NS;
    if (!m->saturated_since || now < m->saturated_since) m->saturated_since = now;
    uint64_t elapsed = now - m->saturated_since;
    XrtBlockingLimits limits = sched_limits(s->blocking_limits);
    if (m->limit < limits.maximum) {
        if (elapsed < limits.stalled_ns) return limits.stalled_ns - elapsed;
        unsigned room = limits.maximum - m->limit;
        m->limit += limits.increment < room ? limits.increment : room;
        m->saturated_since = 0;
        while (sched_work_visible(s) && sched_start_proc(s)) {}
        return SCHED_MONITOR_MIN_NS;
    }
    if (!s->exit_on_blocking_exhaustion) return 0;
    if (elapsed >= limits.exhausted_ns) sched_exhausted(s);
    return limits.exhausted_ns - elapsed;
}

/* Gives the processor of each runner stuck in one foreign call since the
 * last sample to another thread, while work or a returning thread waits
 * for it. Returns true while such calls are open and wanted. */
static bool sched_monitor_tick(XrtScheduler *s, uint64_t *hint, bool *any_open) {
    XrtSchedCore *m = s->core;
    bool halted = m->failed || sched_halted(s);
    bool busy = !atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed);
    bool wanted = sched_proc_wanted(m);
    bool visible = !halted && (sched_work_visible(s) || xrt_sched_timer_pending(s));
    bool calling = false;
    *any_open = false;
    unsigned retaken = 0;
    for (XrtRunner *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        uint32_t calls = atomic_load_explicit(&w->calls, memory_order_acquire);
        bool open = (calls & 1u) && !(calls & SCHED_CALL_RETAKEN);
        bool demand = open && (wanted || (busy && (visible || (!halted && !queue_empty(&w->proc->queue)))));
        if (demand && calls == w->seen &&
            atomic_compare_exchange_strong_explicit(&w->calls, &calls, calls | SCHED_CALL_RETAKEN,
                memory_order_acq_rel, memory_order_relaxed)) {
            sched_release_proc(m, w->proc);
            ++m->calls_out;
            ++retaken;
            calls |= SCHED_CALL_RETAKEN;
            demand = false;
        }
        calling = calling || demand;
        *any_open = *any_open || (open && !(calls & SCHED_CALL_RETAKEN));
        w->seen = calls;
    }
    while (retaken-- && sched_start_proc(s)) {}
    *hint = sched_capacity(s, busy && visible);
    return calling;
}

static void *sched_monitor(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    while (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        uint64_t hint = 0;
        bool open = false;
        bool hot = sched_monitor_tick(s, &hint, &open);
        uint64_t sleep = m->monitor_sleep_ns;
        m->monitor_sleep_ns = hot ? SCHED_MONITOR_MIN_NS :
            sleep >= SCHED_MONITOR_MAX_NS / 2 ? SCHED_MONITOR_MAX_NS : sleep * 2;
        uint64_t wait = hint && hint < m->monitor_sleep_ns ? hint : m->monitor_sleep_ns;
        atomic_store_explicit(&m->monitor_sleep, (wait > 4 * SCHED_MONITOR_MIN_NS ? SCHED_MONITOR_DEEP : 0u) |
            (open ? SCHED_MONITOR_CALLS : 0u), memory_order_relaxed);
        sched_wait(m, &m->monitor, wait);
    }
    xrt_core_unlock(m);
    return NULL;
}
