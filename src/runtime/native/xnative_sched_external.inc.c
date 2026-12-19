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
    XRT_PROVEN(s && s->core && revoke && retire && wait && !wait->scheduler,
        "an external producer arms an empty wait with its revoke and retire");
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    XrtTaskPark park = {0};
    /* A closing core accepts no new producer. */
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (!atomic_load_explicit(&m->closing, memory_order_relaxed)) {
        status = m->external_waits == SIZE_MAX ? XRT_MANAGED_LIMIT :
            xrt_sched_park_arm(s, revoke, context, &park);
    }
    if (status == XRT_MANAGED_OK) {
        sched_leave_solo(m);
        *wait = (XrtExternalWait){.next=m->owned_external_waits, .scheduler=s, .park=park,
            .retire=retire, .context=context, .pending=true};
        m->owned_external_waits = wait;
        ++m->external_waits;
    }
    xrt_core_unlock(m);
    return status;
}

static void external_delivered(XrtScheduler *scheduler, XrtExternalWait *wait, bool wake) {
    if (!wait->pending) return;
    wait->pending = false;
    external_wait_end(scheduler, &wait->park, wake && wait->park.epoch);
}

XR_FUNC void xrt_sched_external_complete(void *context) {
    XrtExternalWait *wait = context;
    XrtScheduler *scheduler = wait->scheduler;
    XrtSchedCore *core = scheduler->core;
    xrt_core_lock(core);
    const bool wake = !atomic_load_explicit(&core->closing, memory_order_relaxed);
    external_delivered(scheduler, wait, wake);
    xrt_core_unlock(core);
}

XR_FUNC bool xrt_sched_external_delivered(const XrtExternalWait *wait) {
    if (!wait || !wait->scheduler) return false;
    XrtSchedCore *core = wait->scheduler->core;
    xrt_core_lock(core);
    const bool delivered = !wait->pending;
    xrt_core_unlock(core);
    return delivered;
}

XR_FUNC void xrt_sched_external_forget_receiver(XrtExternalWait *wait) {
    if (!wait || !wait->scheduler) return;
    XrtSchedCore *core = wait->scheduler->core;
    xrt_core_lock(core);
    wait->park = (XrtTaskPark){0};
    xrt_core_unlock(core);
}

XR_FUNC void xrt_sched_external_release(XrtExternalWait *wait) {
    if (!wait || !wait->scheduler) return;
    XrtScheduler *scheduler = wait->scheduler;
    XrtSchedCore *m = scheduler->core;
    xrt_core_lock(m);
    XrtExternalWait **link = &m->owned_external_waits;
    while (*link && *link != wait) link = &(*link)->next;
    XR_CHECK(*link == wait, "only a registered external wait is released");
    *link = wait->next;
    external_delivered(scheduler, wait, false);
    XrtTaskFrameDrop release = wait->release;
    void *context = wait->context;
    *wait = (XrtExternalWait){0};
    xrt_core_unlock(m);
    if (release) release(context);
}

/* Runners have left, and closing prevents a producer from enqueuing work.
 * Keep the shared lock and core until every detached producer has joined. */
static void external_retire(XrtScheduler *scheduler) {
    XrtSchedCore *m = scheduler->core;
    xrt_core_lock(m);
    while (m->owned_external_waits) {
        XrtExternalWait *wait = m->owned_external_waits;
        m->owned_external_waits = wait->next;
        external_delivered(scheduler, wait, false);
        XrtTaskFrameDrop release = wait->release;
        void *context = wait->context;
        xrt_core_unlock(m);
        wait->retire(context);
        *wait = (XrtExternalWait){0};
        if (release) release(context);
        xrt_core_lock(m);
    }
    xrt_core_unlock(m);
}
