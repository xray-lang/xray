/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_monitor.inc.c - Foreign calls, the monitor and the reports that end a program
 */

/* Under the scheduler lock. The runner and the monitor may both notice
 * a queued peer, and the monitor can race the call's return. Only the
 * thread that marks the open call can put the processor back in play. */
static bool sched_retake_call(XrtSchedCore *m, XrtRunner *runner, uint32_t *calls) {
    uint32_t retaken = *calls | SCHED_CALL_RETAKEN;
    if (!atomic_compare_exchange_strong_explicit(&runner->calls, calls, retaken,
            memory_order_acq_rel, memory_order_relaxed)) return false;
    *calls = retaken;
    sched_release_proc(m, runner->proc);
    ++m->calls_out;
    return true;
}

/* A runner other than SELF that is not in a foreign call: when it has nothing
 * to run it does the work of a monitor that cannot start. The entry of a
 * program with a foreign main loop sleeps there, and a pinned thread starts
 * no other. */
static bool sched_other_looks(const XrtSchedCore *m, const XrtRunner *self) {
    for (const XrtRunner *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        if (w == self || w->pinned || (w == &m->entry && m->host)) continue;
        if (!(atomic_load_explicit(&w->calls, memory_order_acquire) & 1u)) return true;
    }
    return false;
}

/* Under the lock: something waits that only another thread can bring on once
 * this one blocks. */
static bool sched_left_behind(XrtScheduler *s, const XrtRunner *self) {
    XrtSchedCore *m = s->core;
    if (sched_service_needed(m)) return true;
    return m->loaned && (m->external_waits || m->pinned_starting || xrt_sched_timer_pending(s) ||
        (self->proc && !queue_empty(&self->proc->queue)) || sched_ordinary_queued(s));
}

/* Under the outermost hold: this thread is about to block, in a call that may
 * wait for a peer or in a foreign main loop, the system refuses the monitor
 * and every other runner blocks already. Nobody would be left to run what
 * becomes ready, which may be the peer. So it does the work of the monitor
 * until a thread starts. Two threads that come here at once see each other's
 * open call. */
static void sched_hold(XrtScheduler *s, XrtRunner *self) {
    XrtSchedCore *m = s->core;
    ++m->calls_held;
    while (!m->monitor_started && sched_claimable(s) && !atomic_load_explicit(&m->closing, memory_order_relaxed) &&
        !sched_other_looks(m, self) && sched_left_behind(s, self)) {
        sched_stand_in(s);
        if (!m->monitor_started) sched_wait(m, &m->returning, SCHED_RETRY_NS);
    }
    --m->calls_held;
}

/* A foreign call keeps its thread and its task. The monitor gives the
 * processor to another thread once the call has lasted a sample while
 * something waits for it: a thread returning for a processor, or work while
 * every runner is busy. The monitor may sleep through a call that may
 * block. For an eager call it looks within its shortest period once
 * something waits: woken here if something waits already, and by the
 * producer that finds every runner busy later. The runner takes a
 * processor back before it returns to guest code. A thread that holds no
 * processor of this execution, inside a call or not, runs no guest code of
 * it meanwhile. */
XR_FUNC void xrt_blocking_enter(void *context) {
    XrtBlockingCall *call = context;
    XrtScheduler *s = xrt_execution_tasks();
    /* A synchronous program without a core has no processor to lend.
     * Leave the token empty, as for a call outside an execution. */
    if (!s || s->disposing || !s->core) return;
    XR_CHECK(call && !call->core, "the host observer supplies a fresh call token");
    XrtSchedCore *m = s->core;
    XrtRunner *self = sched_runner(s);
    call->core = m;
    if (!self || !self->proc) return;
    call->runner = self;
    atomic_store_explicit(&self->call_source, call->source_id, memory_order_relaxed);
    atomic_store_explicit(&self->call_operation, call->operation ? call->operation : "host call",
        memory_order_release);
    bool eager = call->policy != XRT_BLOCKING_MAY;
    /* A call that may block with nothing else to run needs no monitor yet;
     * an eager one needs it for whatever comes to wait during the call. */
    const bool watched = atomic_load_explicit(&m->monitor_started, memory_order_relaxed);
    if (XR_UNLIKELY(!watched) && m->loaned && (eager || !queue_empty(&self->proc->queue) ||
            sched_work_visible(s) || xrt_sched_timer_pending(s))) {
        xrt_core_lock(m);
        sched_ensure_monitor(s);
        xrt_core_unlock(m);
    }
    uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed);
    XR_DCHECK(!(calls & 1u), "foreign calls on one runner do not nest");
    atomic_store_explicit(&self->calls, calls + 1u, memory_order_release);
    runner_ledger_sync(self);
    /* Nothing waits for a dedicated processor. */
    if (!eager || runner_dedicated(self)) return;
    /* Pairs with the fence of a producer that finds every runner busy:
     * either this sees its work or it sees SCHED_MONITOR_CALLS, which a
     * monitor that sampled before the call opened did not set. Work in this
     * queue while a runner idles or spins only needs that runner to come
     * for it. */
    atomic_thread_fence(memory_order_seq_cst);
    if (!(atomic_load_explicit(&m->monitor_sleep, memory_order_relaxed) & SCHED_MONITOR_CALLS))
        atomic_fetch_or_explicit(&m->monitor_sleep, SCHED_MONITOR_CALLS, memory_order_relaxed);
    bool queued = !queue_empty(&self->proc->queue);
    bool busy = !atomic_load_explicit(&m->idle, memory_order_relaxed) &&
        !atomic_load_explicit(&m->spinning, memory_order_relaxed);
    /* An empty pipe may depend on this very queue. Do not make the peer
     * wait for two monitor samples when no other runner can take it.
     * A short extern still gets the usual sampling interval. */
    if (call->policy == XRT_BLOCKING_PEER && busy && queued && m->loaned) {
        xrt_core_lock(m);
        uint32_t open = calls + 1u;
        if (!m->failed && !sched_halted(s) && !atomic_load_explicit(&m->closing, memory_order_relaxed) &&
            sched_retake_call(m, self, &open)) (void)sched_start_proc(s);
        xrt_core_unlock(m);
    }
    if (sched_proc_wanted(m) || (busy && (queued || sched_work_visible(s))))
        sched_wake_monitor(m, SCHED_MONITOR_DEEP);
    else if (queued)
        sched_wakep(s);
    if (XR_UNLIKELY(atomic_load_explicit(&m->unwatched, memory_order_relaxed)) && call->policy == XRT_BLOCKING_PEER) {
        xrt_core_lock(m);
        sched_hold(s, self);
        xrt_core_unlock(m);
    }
}

XR_FUNC void xrt_blocking_leave(void *context) {
    XrtBlockingCall *call = context;
    XrtSchedCore *m = call->core;
    if (!m) return;
    XrtRunner *self = call->runner;
    bool lost = false;
    if (self) {
        uint32_t calls = atomic_load_explicit(&self->calls, memory_order_relaxed) & ~SCHED_CALL_RETAKEN;
        uint32_t next = (calls + 1u) & ~SCHED_CALL_RETAKEN;
        lost = (atomic_exchange_explicit(&self->calls, next, memory_order_acq_rel) & SCHED_CALL_RETAKEN) != 0;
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
    if (self) runner_ledger_sync(self);
    call->core = NULL;
    call->runner = NULL;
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

/* The services that cannot go on, of which each row names what waits for it,
 * and the pinned tasks that got no thread. */
static void sched_report_owed(const XrtBlockingReportRow *services, size_t count, unsigned pinned) {
    for (size_t at = 0; at < count; ++at) {
        (void)xrt_io_write(2, "  ", 2);
        (void)xrt_io_write(2, services[at].operation, strlen(services[at].operation));
        (void)xrt_io_write(2, " need a thread\n", 15);
    }
    if (!pinned) return;
    char message[64];
    int length = snprintf(message, sizeof(message), "  %u pinned tasks need their own thread\n", pinned);
    if (length > 0 && (size_t)length < sizeof(message)) (void)xrt_io_write(2, message, (size_t)length);
}

/* Copies what the program waits for under the lock, then writes without it. */
static void *sched_reporter(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    size_t capacity = m->started + m->pinned_threads, services = 0;
    for (const XrtServiceThread *t = m->services_owed; t && !t->spare; t = t->next) ++services;
    XrtBlockingReportRow *rows = xr_malloc((capacity + services) * sizeof(*rows));
    if (!rows) xr_proc_self_abort(EXIT_FAILURE);
    services = 0;
    for (const XrtServiceThread *t = m->services_owed; t && !t->spare; t = t->next)
        rows[capacity + services++] = (XrtBlockingReportRow){.operation=t->purpose};
    unsigned pinned = 0;
    for (const XrtRunner *w = m->pinned_starting; w; w = w->next) ++pinned;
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
    unsigned threads = m->started + m->pinned_threads - pinned + m->service_threads + (m->monitor_started ? 1u : 0u);
    const bool refused = m->ending_refused;
    char reason[40] = "out of memory";
    if (m->refused_error) (void)snprintf(reason, sizeof(reason), "system error %d", m->refused_error);
    xrt_core_unlock(m);
    char message[224];
    int length = refused ? snprintf(message, sizeof(message),
        "[Fatal] E%04d: the system refuses to start another thread (%s, %u threads running, "
        "%zu blocked, %zu tasks waiting)\n",
        XR_ERR_CORO_THREAD_REFUSED, reason, threads, used, waiting) : snprintf(message, sizeof(message),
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
    if (refused) sched_report_owed(rows + capacity, services, pinned);
    xr_proc_self_abort(EXIT_FAILURE);
}

/* Under the lock: every returning call now stops, a reporter writes what the
 * program waits for, and the process ends by the deadline whatever happens to
 * the report: a full stderr pipe blocks its writer. So the writer is a thread
 * of its own, or this one under an alarm when the system refuses that thread.
 * No embedding entry point selects this policy. */
static XR_NORET void sched_end_process(XrtScheduler *s, bool refused) {
    XrtSchedCore *m = s->core;
    while (atomic_load_explicit(&m->terminating, memory_order_relaxed)) sched_wait(m, &m->report, 0);
    m->ending_refused = refused;
    atomic_store_explicit(&m->terminating, true, memory_order_seq_cst);
    uint64_t started = xr_time_monotonic_ns();
    xr_thread_t reporter;
    if (!xr_thread_create(&reporter, sched_reporter, s)) {
        xr_proc_self_abort_after(EXIT_FAILURE, SCHED_REPORT_NS / 1000000000u);
        xrt_core_unlock(m);
        (void)sched_reporter(s);
    } else {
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
static uint64_t sched_capacity(XrtScheduler *s, bool demand, bool long_work) {
    XrtSchedCore *m = s->core;
    unsigned free = atomic_load_explicit(&m->free_count, memory_order_relaxed);
    unsigned claimed = atomic_load_explicit(&m->wanted, memory_order_relaxed) + m->spare_wakes + m->parking;
    if ((!demand && !long_work) || free <= claimed) {
        m->saturated_since = 0;
        return 0;
    }
    if (m->spares > m->spare_wakes || sched_can_start_worker(s)) {
        m->saturated_since = 0;
        /* A failed start leaves a free processor after a call is retaken
         * or a long step gets an overflow processor. Neither event repeats
         * when resources become available again. */
        if ((m->calls_out || long_work) && !sched_start_proc(s)) return SCHED_MONITOR_MAX_NS;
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
        /* Waking a spare reserves a processor without removing it from
         * the free list until the monitor drops the lock. */
        for (unsigned left = free - claimed; left && sched_start_proc(s); --left)
            if (!sched_work_visible(s)) break;
        return SCHED_MONITOR_MIN_NS;
    }
    if (!s->owns_process) return 0;
    if (elapsed >= limits.exhausted_ns) sched_end_process(s, false);
    return limits.exhausted_ns - elapsed;
}

/* Under the lock: a watched step that has ended leaves the watch; one still
 * running SCHED_CANCEL_REPORT_NS after its cancellation moves to the
 * reports. Returns how soon to look again, or 0. */
static uint64_t sched_monitor_cancels(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (!m->cancel_watched) return 0;
    uint64_t now = xr_time_monotonic_ns(), next = 0;
    if (!now) return SCHED_MONITOR_MAX_NS;
    for (unsigned at = 0; at < m->cancel_watched;) {
        struct XrtCancelWatch *watch = &m->cancel_watch[at];
        bool running = atomic_load_explicit(&watch->runner->task_id, memory_order_relaxed) == watch->id &&
            atomic_load_explicit(&watch->runner->steps, memory_order_relaxed) == watch->step;
        uint64_t ran = now > watch->since ? now - watch->since : 0;
        if (running && ran < SCHED_CANCEL_REPORT_NS) {
            if (!next || SCHED_CANCEL_REPORT_NS - ran < next) next = SCHED_CANCEL_REPORT_NS - ran;
            ++at;
            continue;
        }
        if (running && m->cancel_reported < SCHED_CANCEL_WATCH) m->cancel_reports[m->cancel_reported++] = *watch;
        m->cancel_watch[at] = m->cancel_watch[--m->cancel_watched];
    }
    return next;
}

/* Outside the lock, so that a full stderr pipe holds no runner up. */
static void sched_report_cancels(XrtScheduler *s, const struct XrtCancelWatch *reports, unsigned count) {
    for (unsigned at = 0; at < count; ++at) {
        char message[96];
        int length = snprintf(message, sizeof(message), "[Warning] task #%" PRIu32, reports[at].id);
        if (length > 0 && (size_t)length < sizeof(message)) (void)xrt_io_write(2, message, (size_t)length);
        if (reports[at].name_length) {
            (void)xrt_io_write(2, " (", 2);
            xrt_diagnostic_write_escaped(reports[at].name, reports[at].name_length);
            (void)xrt_io_write(2, ")", 1);
        }
        length = snprintf(message, sizeof(message), " still runs %" PRIu64 " ms after its cancellation",
            SCHED_CANCEL_REPORT_NS / 1000000u);
        if (length > 0 && (size_t)length < sizeof(message)) (void)xrt_io_write(2, message, (size_t)length);
        report_task_source(s, reports[at].source, ", started at ");
        static const char hint[] = "; call Task.checkpoint() in its loop\n";
        (void)xrt_io_write(2, hint, sizeof(hint) - 1u);
    }
}

/* Under the lock: a runner whose step has lasted SCHED_LONG_NS is a long
 * computation. Wake an idle runner or put a free processor to work on
 * the queue the step holds up. Otherwise, while work waits and no processor
 * is free, one more processor circulates until the step ends, at most one per
 * circulating base processor. A step's start is the first sample that saw it, so a
 * waiting task starts within the threshold and one monitor period. Returns
 * how soon to look again, or 0. */
static uint64_t sched_monitor_long(XrtScheduler *s, bool halted, bool *long_work) {
    XrtSchedCore *m = s->core;
    uint64_t now = 0, next = 0;
    for (XrtRunner *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        uint32_t steps = atomic_load_explicit(&w->steps, memory_order_seq_cst);
        bool held = atomic_load_explicit(&w->long_held, memory_order_seq_cst);
        if (held && steps != w->steps_seen) {
            /* The runner missed the mark as its step ended. */
            if (atomic_exchange_explicit(&w->long_held, false, memory_order_acq_rel)) sched_long_settle(s, true);
            held = false;
        }
        /* Returning from a foreign call restarts the timer within a step,
         * but a step already counted as long is still the same step. */
        if (steps != w->steps_seen) w->long_counted = false;
        if (!(steps & 1u) || !w->proc || (atomic_load_explicit(&w->calls, memory_order_relaxed) & 1u)) {
            w->steps_seen = steps;
            w->steps_since = 0;
            continue;
        }
        if (!now && !(now = xr_time_monotonic_ns())) return SCHED_MONITOR_MAX_NS;
        if (steps != w->steps_seen || !w->steps_since) {
            w->steps_seen = steps;
            w->steps_since = now;
            if (!next || SCHED_LONG_NS < next) next = SCHED_LONG_NS;
            continue;
        }
        uint64_t ran = now - w->steps_since;
        if (ran < SCHED_LONG_NS) {
            if (!next || SCHED_LONG_NS - ran < next) next = SCHED_LONG_NS - ran;
            continue;
        }
        if (!w->long_counted) {
            w->long_counted = true;
            ++m->long_steps;
        }
        /* A dedicated processor holds no ordinary work up. */
        if (halted || runner_dedicated(w)) continue;
        bool queued = !queue_empty(&w->proc->queue);
        if (atomic_load_explicit(&m->idle, memory_order_relaxed)) {
            if (queued) sched_wakep(s);
            continue;
        }
        /* A free processor still needs a thread. Include the next-task
         * slot in the capacity check even if the overflow grant is old. */
        if (atomic_load_explicit(&m->free_count, memory_order_relaxed) >
            atomic_load_explicit(&m->wanted, memory_order_relaxed)) {
            if ((queued || (held && sched_work_visible(s))) &&
                !atomic_load_explicit(&m->spinning, memory_order_relaxed)) *long_work = true;
            continue;
        }
        if (held) continue;
        bool waiting = queued || sched_work_visible(s) || sched_proc_wanted(m);
        if (!waiting || atomic_load_explicit(&m->spinning, memory_order_relaxed) || !m->overflow_spare ||
            m->overflow_live >= m->proc_quota) continue;
        sched_overflow_add(s, w);
    }
    return next;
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
        bool open = (calls & 1u) && !(calls & SCHED_CALL_RETAKEN) && !runner_dedicated(w);
        bool demand = open && (wanted || (busy && (visible || (!halted && !queue_empty(&w->proc->queue)))));
        if (demand && calls == w->seen && sched_retake_call(m, w, &calls)) {
            ++retaken;
            demand = false;
        }
        calling = calling || demand;
        *any_open = *any_open || (open && !(calls & SCHED_CALL_RETAKEN));
        w->seen = calls;
    }
    while (retaken-- && sched_start_proc(s)) {}
    /* A free processor has no holder to run its next-task slot. The
     * ordinary visibility check only looks for shared work and rings. */
    bool demand = busy && visible, recheck = false;
    if (!halted && m->calls_out) {
        for (XrtProc *p = m->free_procs; p && !demand; p = p->next_free) {
            if (queue_empty(&p->queue)) continue;
            if (busy || m->proc_count == 1) demand = true;
            else {
                /* A spinner may already have checked this slot on its
                 * last pass before going idle. Check the handoff again. */
                sched_wakep(s);
                recheck = true;
            }
            break;
        }
    }
    bool long_work = false;
    uint64_t long_hint = sched_monitor_long(s, halted, &long_work);
    *hint = sched_capacity(s, demand, long_work);
    if (recheck) *hint = SCHED_MONITOR_MAX_NS;
    if (long_hint && (!*hint || long_hint < *hint)) *hint = long_hint;
    uint64_t cancel_hint = sched_monitor_cancels(s);
    if (cancel_hint && (!*hint || cancel_hint < *hint)) *hint = cancel_hint;
    /* A runner advances the wheels when it looks for work, and an idle one
     * sleeps until the next deadline. A timer armed on a runner that stays
     * busy after its idle peers went to sleep is advanced here, on time. */
    bool someone_busy = atomic_load_explicit(&m->idle, memory_order_relaxed) +
        atomic_load_explicit(&m->free_count, memory_order_relaxed) <
        atomic_load_explicit(&m->proc_live, memory_order_relaxed);
    if (!halted && someone_busy && xrt_sched_timer_pending(s)) {
        (void)xrt_sched_timer_run(s);
        uint64_t timer_hint = sched_timer_wait_ns(s);
        if (timer_hint && (!*hint || timer_hint < *hint)) *hint = timer_hint;
    }
    return calling;
}

/* Under the lock: a processor is free for ordinary work that waits, and no
 * limit of the execution keeps a thread from it. */
static bool sched_work_unmanned(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    unsigned claimed = atomic_load_explicit(&m->wanted, memory_order_relaxed) + m->spare_wakes + m->parking;
    return m->free_procs && atomic_load_explicit(&m->free_count, memory_order_relaxed) > claimed &&
        sched_can_start_worker(s) && sched_ordinary_queued(s);
}

/* Under the lock: a thread runs code of the program outside a foreign call,
 * or one did since the last look. A thread that only looks for work does not
 * count, since several may take turns with that. */
static bool sched_progressed(XrtSchedCore *m) {
    uint64_t mark = 0;
    bool running = false;
    for (const XrtRunner *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        uint32_t calls = atomic_load_explicit(&w->calls, memory_order_acquire) & ~SCHED_CALL_RETAKEN;
        uint32_t steps = atomic_load_explicit(&w->steps, memory_order_relaxed);
        mark += (uint64_t)calls + steps;
        running = running || ((steps & 1u) && !(calls & 1u));
    }
    bool moved = running || mark != m->stuck_mark;
    m->stuck_mark = mark;
    return moved;
}

/* Under the lock, while the system refuses threads or some are owed: makes
 * the next attempt for ordinary work when it is due, and ends an execution
 * that cannot go on. The entry needs no thread to run ordinary work, so that
 * only waits while the entry is in a foreign call or in a main loop of the
 * host. Attempts that fail for the exhaustion delay without any progress end
 * the process, if the execution owns it. They are counted, since a machine
 * that stands still makes none. Returns how soon to look again, or 0. */
static uint64_t sched_monitor_refusals(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    const bool held = m->calls_held && !m->monitor_started;
    if (XR_LIKELY(!m->refused_ns && !m->services_owed && !m->pinned_starting && !held)) return 0;
    if (!sched_claimable(s) || atomic_load_explicit(&m->closing, memory_order_relaxed)) return 0;
    /* Nobody sleeps until the next deadline on a processor without a thread. */
    if (xrt_sched_timer_pending(s)) (void)xrt_sched_timer_run(s);
    if (sched_work_unmanned(s)) (void)sched_start_proc(s);
    const bool entry_away = (atomic_load_explicit(&m->entry.calls, memory_order_acquire) & 1u) || m->host;
    const bool unmanned = m->refused_ns && sched_work_unmanned(s);
    if (!held && !sched_service_needed(m) && !m->pinned_starting && !(unmanned && entry_away)) {
        m->stuck = false;
        return unmanned || m->services_owed ? SCHED_RETRY_NS : 0;
    }
    if (sched_progressed(m) || !m->stuck) {
        m->stuck = true;
        m->stuck_refusals = m->refusals;
    } else if (s->owns_process &&
        (m->refusals - m->stuck_refusals) * SCHED_RETRY_NS >= sched_limits(s->blocking_limits).exhausted_ns)
        sched_end_process(s, true);
    return SCHED_RETRY_NS;
}

/* Under the lock, with nothing for the monitor to watch: no running thread
 * holds a processor and none wants one back. It parks without a timeout
 * until a runner leaves idle or takes a processor; that runner, not any
 * operation, wakes it. A call in flight keeps its runner off the idle
 * list, so the monitor never parks over one. Returns false, with the
 * bit cleared, when a runner came back before the park or a post to the
 * host loop is owed, which the ordinary wait sends. */
static bool sched_monitor_park(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    atomic_fetch_or_explicit(&m->monitor_sleep, SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP, memory_order_seq_cst);
    unsigned idle = atomic_load_explicit(&m->idle, memory_order_seq_cst);
    unsigned vacant = atomic_load_explicit(&m->free_count, memory_order_seq_cst);
    if (idle + vacant != atomic_load_explicit(&m->proc_live, memory_order_seq_cst) ||
        atomic_load_explicit(&m->wanted, memory_order_seq_cst) ||
        m->hold.post_owed || sched_monitor_owed(m)) {
        atomic_fetch_and_explicit(&m->monitor_sleep, (uint8_t)~(SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP),
            memory_order_relaxed);
        return false;
    }
    XR_CHECK(m->hold.depth == 1, "the monitor parks at its outermost scheduler hold");
    xr_mutex_lock(&m->events);
    atomic_store_explicit(&m->owner, 0, memory_order_relaxed);
    m->hold.depth = 0;
    sched_unlock_word(m);
    while ((atomic_load_explicit(&m->monitor_sleep, memory_order_seq_cst) &
                (SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP)) == (SCHED_MONITOR_PARKED | SCHED_MONITOR_DEEP) &&
            !atomic_load_explicit(&m->closing, memory_order_seq_cst))
        xr_cond_wait(&m->monitor, &m->events);
    xr_mutex_unlock(&m->events);
    sched_lock_word(m);
    atomic_store_explicit(&m->owner, xr_thread_current_id(), memory_order_relaxed);
    m->hold.depth = 1;
    atomic_store_explicit(&m->monitor_sleep, 0u, memory_order_relaxed);
    m->monitor_sleep_ns = SCHED_MONITOR_MIN_NS;
    return true;
}

/* Under the lock, when the count follows the CPU limit: once a second the
 * limit is read again, outside the lock since that may read files, and the
 * base processors in circulation follow it. A parked monitor reads nothing,
 * and reads first when it wakes if a second has passed. */
static void sched_monitor_quota(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    uint64_t now = xr_time_monotonic_ns();
    if (!now || now - m->quota_read_ns < SCHED_QUOTA_NS) return;
    m->quota_read_ns = now;
    xrt_core_unlock(m);
    XrOsCpuLimit cpus = s->cpu_limit();
    xrt_core_lock(m);
    sched_quota_follow(s, cpus);
}

/* Under the lock, when a host controls the execution: looks after it at the
 * monitor's longest period. A task that parks after a look hears of the
 * withdrawal at the next. */
static void sched_monitor_host(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    const uint64_t now = xr_time_monotonic_ns();
    if (!now || now - m->host_asked_ns < SCHED_MONITOR_MAX_NS) return;
    m->host_asked_ns = now;
    if (!sched_withdrawn(s)) return;
    (void)sched_withdraw_waits(s);
    sched_kick_entry(m);
}

/* Under the lock: one look at everything that the monitor is there for. HINT
 * is how soon to look again, or 0, and OPEN whether a foreign call is in
 * flight. Returns whether such a call is wanted back. */
static bool sched_monitor_round(XrtScheduler *s, uint64_t *hint, bool *open) {
    XrtSchedCore *m = s->core;
    atomic_fetch_add_explicit(&m->monitor_rounds, 1u, memory_order_relaxed);
    if (sched_monitor_owed(m)) sched_monitor_owing(s);
    if (s->cpu_limit && m->proc_count >= 2) sched_monitor_quota(s);
    if (m->loan.host_control) sched_monitor_host(s);
    /* An eager call that opens after this sample missed it sets
     * SCHED_MONITOR_CALLS itself, which the sleep of the monitor keeps. */
    atomic_store_explicit(&m->monitor_sleep, 0u, memory_order_seq_cst);
    atomic_thread_fence(memory_order_seq_cst);
    bool hot = sched_monitor_tick(s, hint, open);
    uint64_t retry = sched_monitor_refusals(s);
    if (retry && (!*hint || retry < *hint)) *hint = retry;
    if (m->cancel_reported) {
        struct XrtCancelWatch reports[SCHED_CANCEL_WATCH];
        unsigned count = m->cancel_reported;
        memcpy(reports, m->cancel_reports, count * sizeof(reports[0]));
        m->cancel_reported = 0;
        xrt_core_unlock(m);
        sched_report_cancels(s, reports, count);
        xrt_core_lock(m);
        /* The sample is old now. */
        *hint = SCHED_MONITOR_MIN_NS;
    }
    return hot;
}

/* Under the outermost hold, on a thread that waits: does the work of a
 * monitor that the system refuses, once in SCHED_RETRY_NS whichever thread
 * comes. */
static void sched_stand_in(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (XR_LIKELY(!atomic_load_explicit(&m->unwatched, memory_order_relaxed)) || runner_on_pinned(s)) return;
    uint64_t now = xr_time_monotonic_ns(), hint = 0;
    if (now - m->stood_in_ns < SCHED_RETRY_NS) return;
    m->stood_in_ns = now;
    bool open = false;
    (void)sched_monitor_round(s, &hint, &open);
    if (!m->monitor_refused && !m->services_owed && !m->pinned_starting)
        atomic_store_explicit(&m->unwatched, false, memory_order_relaxed);
}

static void *sched_monitor(void *context) {
    XrtScheduler *s = context;
    XrtSchedCore *m = s->core;
    const bool hosted = m->loan.host_control != NULL;
    xrt_core_lock(m);
    while (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        uint64_t hint = 0;
        bool open = false;
        bool hot = sched_monitor_round(s, &hint, &open);
        if (atomic_load_explicit(&m->closing, memory_order_relaxed)) break;
        if (!hot && !hint && !open && !hosted && sched_monitor_park(s)) continue;
        uint64_t sleep = m->monitor_sleep_ns;
        m->monitor_sleep_ns = hot ? SCHED_MONITOR_MIN_NS :
            sleep >= SCHED_MONITOR_MAX_NS / 2 ? SCHED_MONITOR_MAX_NS : sleep * 2;
        uint64_t wait = hint && hint < m->monitor_sleep_ns ? hint : m->monitor_sleep_ns;
        atomic_fetch_or_explicit(&m->monitor_sleep, (wait > 4 * SCHED_MONITOR_MIN_NS ? SCHED_MONITOR_DEEP : 0u) |
            (open ? SCHED_MONITOR_CALLS : 0u), memory_order_relaxed);
        /* A request made while the lock was let go above is done first. */
        if (sched_monitor_owed(m)) continue;
        sched_wait(m, &m->monitor, wait);
    }
    xrt_core_unlock(m);
    return NULL;
}
