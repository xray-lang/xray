/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_start.inc.c - Starting threads on a system that may refuse them
 *
 * KEY CONCEPT:
 *   A system limits the threads of a process, a user or a container, and no
 *   program can know the limit beforehand. A refusal may pass as soon as
 *   another thread ends, so the first one fails nothing.
 *   Ordinary tasks need no thread of their own: the entry thread runs them
 *   when no worker can be started. A service of the runtime, such as the one
 *   that looks names up, and a pinned task do need one. They wait in a list
 *   until an attempt succeeds, and what they serve waits with them.
 *   The monitor makes an attempt every SCHED_RETRY_NS. It may itself be the
 *   thread that the system refuses. The execution is then unwatched: an idle
 *   thread waits no longer than until the next attempt and does the work of
 *   the monitor in between, and a thread that is about to block for a peer
 *   does so first if no idle one is left.
 *   A program that needs a thread and makes no progress while attempts fail
 *   for the exhaustion delay ends with a report of what is waiting. In a host
 *   the attempts go on, since its process is not ours to end.
 */

/* Under the lock: a service cannot go on without the thread it waits for. The
 * spare ones come last in the list. */
static bool sched_service_needed(const XrtSchedCore *m) {
    return m->services_owed && !m->services_owed->spare;
}

/* Under the lock. */
static void sched_refused(XrtSchedCore *m, int error) {
    uint64_t now = xr_time_monotonic_ns();
    m->refused_ns = now ? now : 1u;
    m->refused_error = error;
    ++m->refusals;
}

/* Under the lock: every thread of the execution starts here. */
static bool sched_thread_start(XrtSchedCore *m, xr_thread_t *thread, xr_thread_fn run, void *context, size_t stack) {
    XR_DCHECK(xrt_core_lock_held(m), "threads start under the scheduler lock");
    sched_leave_solo(m);
    int error = xr_thread_start(thread, run, context, stack);
    if (XR_LIKELY(!error)) m->refused_ns = 0;
    else sched_refused(m, error);
    return !error;
}

/* Under the lock: the next attempt is not due yet. A failed one costs the
 * system a stack, and a busy producer would make one for each task. */
static bool sched_refused_lately(const XrtSchedCore *m) {
    return XR_UNLIKELY(m->refused_ns) && xr_time_monotonic_ns() - m->refused_ns < SCHED_RETRY_NS;
}

/* Under the lock: there is work for a monitor and the system refuses its
 * thread. Every idle thread looks at how long it may wait from now on. */
static void sched_unwatched(XrtSchedCore *m) {
    if (atomic_load_explicit(&m->unwatched, memory_order_relaxed)) return;
    atomic_store_explicit(&m->unwatched, true, memory_order_seq_cst);
    sched_signal(m, &m->spare, true);
    sched_signal(m, &m->returning, true);
    sched_signal(m, &m->joined, true);
    xr_mutex_lock(&m->idle_lock);
    for (XrtRunner *w = m->idle_workers; w; w = w->idle_next) xr_cond_signal(&w->wake);
    xr_mutex_unlock(&m->idle_lock);
    sched_kick_entry(m);
}

/* How long an idle thread may wait, where 0 is until something wakes it. */
static uint64_t sched_idle_ns(const XrtSchedCore *m, uint64_t wait) {
    if (XR_LIKELY(!atomic_load_explicit(&m->unwatched, memory_order_seq_cst))) return wait;
    return wait && wait < SCHED_RETRY_NS ? wait : SCHED_RETRY_NS;
}

/* Under the lock. Only a bound execution lends its thread state to others;
 * without that loan every task runs on the entry thread. A service that
 * waits for its thread comes first. */
static void sched_ensure_monitor(XrtScheduler *s) {
    XrtSchedCore *m = s->core;
    if (m->monitor_started || !m->loaned || atomic_load_explicit(&m->closing, memory_order_relaxed)) return;
    m->monitor_sleep_ns = SCHED_MONITOR_MAX_NS;
    bool started = !sched_service_needed(m) && !sched_refused_lately(m) &&
        sched_thread_start(m, &m->monitor_thread, sched_monitor, s, 0);
    m->monitor_started = started;
    m->monitor_refused = !started;
    if (XR_UNLIKELY(!started)) sched_unwatched(m);
    else atomic_store_explicit(&m->unwatched, false, memory_order_relaxed);
}

/* Under the lock. */
static bool sched_service_launch(XrtSchedCore *m, XrtServiceThread *t) {
    t->started = sched_thread_start(m, &t->thread, t->run, t->context, 0);
    if (t->started) ++m->service_threads;
    return t->started;
}

/* Under the lock, when a thread is owed: the monitor or an idle thread looks
 * at once. */
static void sched_owed(XrtSchedCore *m) {
    if (m->monitor_started) sched_monitor_request(m);
    else sched_unwatched(m);
}

XR_FUNC void xrt_sched_service_start(XrtScheduler *s, XrtServiceThread *t, xr_thread_fn run, void *context,
    const char *purpose, bool spare) {
    XrtSchedCore *m = s->core;
    XR_DCHECK(xrt_core_lock_held(m), "a service starts under the scheduler lock");
    *t = (XrtServiceThread){.run=run, .context=context, .purpose=purpose, .spare=spare};
    if (!m->services_owed && !sched_refused_lately(m) && !runner_on_pinned(s) && sched_service_launch(m, t)) return;
    XrtServiceThread **link = &m->services_owed;
    while (*link && (spare || !(*link)->spare)) link = &(*link)->next;
    t->next = *link;
    *link = t;
    sched_owed(m);
}

XR_FUNC void xrt_sched_service_join(XrtScheduler *s, XrtServiceThread *t) {
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    for (XrtServiceThread **link = &m->services_owed; *link; link = &(*link)->next) {
        if (*link != t) continue;
        *link = t->next;
        break;
    }
    bool started = t->started;
    if (started) --m->service_threads;
    xrt_core_unlock(m);
    if (started) XR_CHECK(xr_thread_join(t->thread, NULL) == 0, "a closed service ends its thread");
    else (void)t->run(t->context);
}

XR_FUNC void xrt_sched_service_leave(XrtScheduler *s, const XrtServiceThread *t) {
    XR_CHECK(t->started, "a process leaves a running thread behind");
    xrt_core_lock(s->core);
    --s->core->service_threads;
    xrt_core_unlock(s->core);
    xr_thread_detach(t->thread);
}
