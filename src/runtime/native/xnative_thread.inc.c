/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_thread.inc.c - Joining the body of a Thread
 *
 * KEY CONCEPT:
 *   A Thread is a pinned task whose body never suspends. Its joiner blocks
 *   its own thread instead of suspending, so a join works where a task may
 *   not wait: in a cleanup, in a function that must not suspend, or on the
 *   root before any scheduler drive. The joiner announces a blocking call,
 *   which lets the monitor hand its processor to other runners, the body's
 *   own included, and sleeps on the core's joined condition. Every finished
 *   thread wakes all joiners under the scheduler lock, after DONE, and each
 *   joiner looks at its own thread again. A fault wakes them too: the thread
 *   may be one that could not start, and the execution is failing anyway.
 */

/* Under the scheduler lock, after the thread published DONE. */
static void sched_thread_finished(XrtScheduler *s) {
    sched_signal(s->core, &s->core->joined, true);
}

/* The record of a live Thread handle, or NULL. */
static XrtTask *thread_of(XrtScheduler *s, XrtTaskHandle id) {
    XrtTask *t = s ? task_of(s, id) : NULL;
    return t && t->thread && atomic_load_explicit(&t->owners, memory_order_relaxed) ? t : NULL;
}

static XrtManagedStatus sched_thread_wait(XrtScheduler *s, XrtTaskHandle id, uint32_t source) {
    XrtTask *t = thread_of(s, id);
    if (!t) return XRT_MANAGED_ARGUMENT;
    if (atomic_load_explicit(&t->state, memory_order_acquire) == TASK_DONE) return XRT_MANAGED_OK;
    XrtBlockingCall call = {.operation = "Thread.join", .policy = XRT_BLOCKING_EAGER, .source_id = source};
    xrt_blocking_enter(&call);
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtManagedStatus status = XRT_MANAGED_OK;
    while (atomic_load_explicit(&t->state, memory_order_acquire) != TASK_DONE) {
        status = atomic_load_explicit(&s->fault, memory_order_relaxed);
        if (status != XRT_MANAGED_OK) break;
        sched_wait(m, &m->joined, 0);
    }
    xrt_core_unlock(m);
    xrt_blocking_leave(&call);
    return status;
}
