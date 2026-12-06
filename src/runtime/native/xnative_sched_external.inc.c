/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License.
 *
 * xnative_sched_external.inc.c - Owned external producers of parked wakeups
 */
XR_FUNC XrtManagedStatus xrt_sched_external_arm(XrtScheduler *s, XrtParkRevoke revoke,
    XrtTaskFrameDrop retire, void *context, XrtExternalWait *wait) {
    if (!s || !s->core || !revoke || !retire || !wait || wait->scheduler) return XRT_MANAGED_ARGUMENT;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtTaskPark park = {0};
    XrtManagedStatus status = XRT_MANAGED_ARGUMENT;
    if (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        status = m->external_pending == SIZE_MAX ? XRT_MANAGED_LIMIT :
            xrt_sched_park_arm(s, revoke, context, &park);
    }
    if (status == XRT_MANAGED_OK) {
        sched_leave_solo(m);
        *wait = (XrtExternalWait){.next=m->external_waits, .scheduler=s, .park=park,
            .retire=retire, .context=context, .pending=true};
        m->external_waits = wait;
        ++m->external_pending;
    }
    xrt_core_unlock(m);
    return status;
}

static void external_delivered(XrtSchedCore *m, XrtExternalWait *wait) {
    if (!wait->pending) return;
    XR_CHECK(m->external_pending, "an external wait was counted before publication");
    --m->external_pending;
    wait->pending = false;
}

XR_FUNC void xrt_sched_external_complete(void *context) {
    XrtExternalWait *wait = context;
    XrtScheduler *s = wait->scheduler;
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    if (wait->pending) {
        external_delivered(m, wait);
        if (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
            XrtTaskPark park = wait->park;
            if (park.task) park_wake(s, park.task, park.epoch);
            else root_unpark_locked(s, park.epoch);
        }
    }
    xrt_core_unlock(m);
}

XR_FUNC void xrt_sched_external_release(XrtExternalWait *wait) {
    if (!wait || !wait->scheduler) return;
    XrtSchedCore *m = wait->scheduler->core;
    xrt_core_lock(m);
    XrtExternalWait **link = &m->external_waits;
    while (*link && *link != wait) link = &(*link)->next;
    XR_CHECK(*link == wait, "only a registered external wait is released");
    *link = wait->next;
    external_delivered(m, wait);
    *wait = (XrtExternalWait){0};
    xrt_core_unlock(m);
}

/* Runners have left, and closing prevents a producer from enqueuing work.
 * Keep the shared lock and core until every detached producer has joined. */
static void external_retire(XrtSchedCore *m) {
    xrt_core_lock(m);
    while (m->external_waits) {
        XrtExternalWait *wait = m->external_waits;
        m->external_waits = wait->next;
        external_delivered(m, wait);
        xrt_core_unlock(m);
        wait->retire(wait->context);
        *wait = (XrtExternalWait){0};
        xrt_core_lock(m);
    }
    xrt_core_unlock(m);
}
