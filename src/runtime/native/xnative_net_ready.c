/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_net_ready.h"
#include "xnative_managed.h"
#include "xnative_values.h"
#include "xnative_task_record.h"
#include "base/xchecks.h"
#include "os/os_net_readiness.h"
#include "os/os_time.h"
#include <limits.h>

struct XrtNetReadiness {
    XrtNetReadiness *next;
    XrtNetPoller *poller;
    XrtExternalWait wait;
    XrtNetReadyOwner owner;
    xr_socket_t descriptor;
    uint64_t deadline;
    short events;
    atomic_uint references;
    atomic_bool cancelled;
    bool notified;
    XrtNetReadyStatus result;
};

struct XrtNetPoller {
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    XrtServiceThread thread;
    xr_mutex_t lock;
    xr_cond_t retired;
    XrtNetReadiness *pending;
    XrOsNetWake wake;
    atomic_size_t live;
    bool closing;
    bool execution_shared;
};

static void *ready_worker(void *context);

static void ready_release(void *context) {
    XrtNetReadiness *ready = context;
    if (atomic_fetch_sub_explicit(&ready->references, 1u, memory_order_acq_rel) != 1u) return;
    XrtNetPoller *poller = ready->poller;
    XrtBillingOwner *billing = ready->owner.billing;
    xrt_managed_metadata_free(billing, ready, sizeof(*ready));
    xrt_billing_owner_drop(billing);
    atomic_fetch_sub_explicit(&poller->live, 1, memory_order_release);
}

XR_FUNC void xrt_net_ready_cancel(XrtNetReadiness *ready) {
    if (ready && !atomic_exchange_explicit(&ready->cancelled, true, memory_order_acq_rel))
        XR_CHECK(xr_os_net_wake_signal(&ready->poller->wake), "the socket readiness owner can be woken");
}

static bool ready_revoke(void *context) {
    XrtNetReadiness *ready = context;
    /* A recalled root continuation keeps its original registration. Its
     * provider wakeup can still reach the root after scheduler handback. */
    XrtTask *task = ready->wait.park.task;
    if (task && !task->root_continuation) xrt_net_ready_cancel(ready);
    return false;
}

static void ready_retire(void *context) {
    XrtNetReadiness *ready = context;
    XrtNetPoller *poller = ready->poller;
    xrt_net_ready_cancel(ready);
    xr_mutex_lock(&poller->lock);
    /* The system refused the thread to the end: nobody else delivers. */
    bool alone = !poller->thread.started && !ready->notified;
    poller->closing = poller->closing || alone;
    xr_mutex_unlock(&poller->lock);
    if (alone) (void)ready_worker(poller);
    xr_mutex_lock(&poller->lock);
    while (!ready->notified) xr_cond_wait(&poller->retired, &poller->lock);
    xr_mutex_unlock(&poller->lock);
}

/* Neither the descriptor nor its readiness request may be reused until
 * the producer drops it from the watched set and leaves scheduler delivery. */
static void ready_notify(XrtNetReadiness *ready) {
    XrtNetPoller *poller = ready->poller;
    ready->owner.drop(ready->owner.context);
    xrt_sched_external_complete(&ready->wait);
    xr_mutex_lock(&poller->lock);
    ready->notified = true;
    xr_cond_broadcast(&poller->retired);
    xr_mutex_unlock(&poller->lock);
}

static XrtNetReadiness *ready_collect(XrtNetPoller *poller, XrtNetReadiness *snapshot,
    XrOsNetPollFd *fds, XrtNetReadyStatus failure, uint64_t now) {
    XrtNetReadiness *done = NULL;
    size_t index = 1;
    for (XrtNetReadiness **link = &poller->pending; *link;) {
        XrtNetReadiness *ready = *link;
        short events = 0;
        const bool watched = ready == snapshot;
        if (watched) {
            if (fds) events = fds[index++].revents;
            snapshot = snapshot->next;
        }
        XrtNetReadyStatus status;
        if (poller->closing || atomic_load_explicit(&ready->cancelled, memory_order_acquire))
            status = XRT_NET_READY_CANCELLED;
        else if (now >= ready->deadline) status = XRT_NET_READY_TIMEOUT;
        else if (watched && failure != XRT_NET_READY) status = failure;
        else if (events & POLLNVAL) status = XRT_NET_READY_IO;
        else if (events) status = XRT_NET_READY;
        else {
            link = &ready->next;
            continue;
        }
        ready->result = status;
        *link = ready->next;
        ready->next = done;
        done = ready;
    }
    return done;
}

/* Tasks own each provider step. A single thread multiplexes readiness
 * without accessing provider or guest values. */
static void *ready_worker(void *context) {
    XrtNetPoller *poller = context;
    XrOsNetPollFd local[16], *fds = local;
    size_t capacity = sizeof(local) / sizeof(*local);
    for (;;) {
        xr_mutex_lock(&poller->lock);
        XrtNetReadiness *snapshot = poller->pending;
        bool closing = poller->closing;
        size_t count = 1;
        uint64_t deadline = UINT64_MAX;
        for (XrtNetReadiness *watch = snapshot; watch; watch = watch->next) {
            ++count;
            if (watch->deadline < deadline) deadline = watch->deadline;
        }
        xr_mutex_unlock(&poller->lock);

        XrtNetReadyStatus failure = XRT_NET_READY;
        if (count > capacity) {
            void *larger = NULL;
            XrtManagedStatus allocated = count > SIZE_MAX / sizeof(*fds) ? XRT_MANAGED_OVERFLOW :
                xrt_managed_metadata_allocate(poller->billing, count * sizeof(*fds), &larger);
            if (allocated == XRT_MANAGED_OK) {
                if (fds != local) xrt_managed_metadata_free(poller->billing, fds, capacity * sizeof(*fds));
                fds = larger;
                capacity = count;
            } else {
                switch (allocated) {
                case XRT_MANAGED_OOM: failure = XRT_NET_READY_OOM; break;
                case XRT_MANAGED_LIMIT: failure = XRT_NET_READY_LIMIT; break;
                case XRT_MANAGED_OVERFLOW: failure = XRT_NET_READY_OVERFLOW; break;
                default: failure = XRT_NET_READY_IO; break;
                }
            }
        }
        int observed = -1;
        if (!closing && failure == XRT_NET_READY) {
            fds[0] = (XrOsNetPollFd){.fd=poller->wake.reader,.events=XR_OS_NET_POLL_READ};
            size_t index = 1;
            for (XrtNetReadiness *watch = snapshot; watch; watch = watch->next)
                fds[index++] = (XrOsNetPollFd){.fd=watch->descriptor,.events=watch->events};
            const uint64_t now = xr_time_monotonic_ms(), duration = deadline > now ? deadline - now : 0;
            observed = xr_os_net_poll(fds, count, duration > INT_MAX ? INT_MAX : (int)duration);
            if (observed < 0) failure = XRT_NET_READY_IO;
            else if (observed > 0 && fds[0].revents)
                XR_CHECK(xr_os_net_wake_drain(&poller->wake), "the socket readiness signal remains live");
        }
        xr_mutex_lock(&poller->lock);
        XrtNetReadiness *done = ready_collect(poller, snapshot, observed >= 0 ? fds : NULL, failure,
            xr_time_monotonic_ms());
        xr_mutex_unlock(&poller->lock);
        while (done) {
            XrtNetReadiness *ready = done;
            done = ready->next;
            ready_notify(ready);
        }
        if (closing) break;
    }
    if (fds != local) xrt_managed_metadata_free(poller->billing, fds, capacity * sizeof(*fds));
    return NULL;
}

XR_FUNC XrtManagedStatus xrt_net_poller_new(XrtScheduler *scheduler, XrtBillingOwner *billing,
    XrtNetPoller **empty) {
    XRT_PROVEN(scheduler && scheduler == xrt_execution_tasks() && billing && empty && !*empty,
        "a socket poller is made into an empty output for its own execution");
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtNetPoller), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtNetPoller));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNetPoller *poller = memory;
    *poller = (XrtNetPoller){.scheduler=scheduler,.billing=billing,.wake=XR_OS_NET_WAKE_EMPTY};
    atomic_init(&poller->live, 0);
    xr_mutex_init(&poller->lock);
    xr_cond_init(&poller->retired);
    if (!xr_os_net_wake_open(&poller->wake)) {
        xr_os_net_wake_close(&poller->wake);
        xr_cond_destroy(&poller->retired);
        xr_mutex_destroy(&poller->lock);
        xrt_managed_metadata_free(billing, poller, sizeof(*poller));
        xrt_billing_owner_drop(billing);
        return XRT_MANAGED_OOM;
    }
    xrt_sched_lock(scheduler);
    xrt_sched_service_start(scheduler, &poller->thread, ready_worker, poller, "socket waits", false);
    xrt_sched_unlock(scheduler);
    *empty = poller;
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_net_poller_drop(XrtNetPoller **owned) {
    if (!owned || !*owned) return;
    XrtNetPoller *poller = *owned;
    *owned = NULL;
    XR_CHECK(!atomic_load_explicit(&poller->live, memory_order_acquire),
        "release socket waits before the execution's readiness owner");
    xr_mutex_lock(&poller->lock);
    poller->closing = true;
    xr_mutex_unlock(&poller->lock);
    XR_CHECK(xr_os_net_wake_signal(&poller->wake), "the readiness owner is still live at shutdown");
    xrt_sched_service_join(poller->scheduler, &poller->thread);
    xr_os_net_wake_close(&poller->wake);
    xr_cond_destroy(&poller->retired);
    xr_mutex_destroy(&poller->lock);
    XrtBillingOwner *billing = poller->billing;
    xrt_managed_metadata_free(billing, poller, sizeof(*poller));
    xrt_billing_owner_drop(billing);
}

XR_FUNC bool xrt_net_poller_matches(const XrtNetPoller *poller, XrtScheduler *scheduler, XrtBillingOwner *billing) {
    if (!poller || poller->scheduler != scheduler || !billing) return false;
    return poller->execution_shared ? xrt_native_values_has_billing(xrt_value_root_active(), billing)
                                    : poller->billing == billing;
}

XR_FUNC XrtManagedStatus xrt_net_poller_for_execution(XrtScheduler *scheduler, XrtBillingOwner *billing,
    XrtNetPoller **empty) {
    XRT_PROVEN(empty && !*empty, "a poller lookup writes an empty output");
    if (!scheduler || scheduler != xrt_execution_tasks() || !scheduler->core ||
        !xrt_native_values_has_billing(xrt_value_root_active(), billing))
        return XRT_MANAGED_ARGUMENT;
    xrt_sched_lock(scheduler);
    XrtNetPoller *poller = scheduler->net_poller;
    XrtBillingOwner *infrastructure = scheduler->billing;
    /* Before the first task is created only the execution root can be active. */
    if (!infrastructure && scheduler->values == xrt_value_root_active()) infrastructure = billing;
    xrt_sched_unlock(scheduler);
    if (!poller) {
        XrtNetPoller *created = NULL;
        XrtManagedStatus status = xrt_net_poller_new(scheduler, infrastructure, &created);
        if (status != XRT_MANAGED_OK) return status;
        xrt_sched_lock(scheduler);
        if (!scheduler->net_poller) {
            created->execution_shared = true;
            scheduler->net_poller = created;
            created = NULL;
        }
        poller = scheduler->net_poller;
        xrt_sched_unlock(scheduler);
        xrt_net_poller_drop(&created);
    }
    XRT_PROVEN(xrt_net_poller_matches(poller, scheduler, billing),
        "an execution keeps one socket poller under its own billing");
    *empty = poller;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_net_ready_arm(XrtNetPoller *poller, XrtNetReadyOwner owner,
    xr_socket_t descriptor, bool write, uint64_t deadline, XrtNetReadiness **empty) {
    XRT_PROVEN(empty && !*empty && owner.context && owner.retain && owner.drop,
        "a readiness wait starts empty with a descriptor lease");
    if (!xrt_net_poller_matches(poller, xrt_execution_tasks(), owner.billing) ||
            descriptor == XR_INVALID_SOCKET || !deadline)
        return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(owner.billing, sizeof(XrtNetReadiness), &memory);
    if (status != XRT_MANAGED_OK) return status;
    /* The descriptor lease retires when the provider notifies. The scheduler
     * can hold the registration longer, so it needs its own billing reference. */
    if (!xrt_billing_owner_retain(owner.billing)) {
        xrt_managed_metadata_free(owner.billing, memory, sizeof(XrtNetReadiness));
        return XRT_MANAGED_REFCOUNT;
    }
    if (!owner.retain(owner.context)) {
        xrt_managed_metadata_free(owner.billing, memory, sizeof(XrtNetReadiness));
        xrt_billing_owner_drop(owner.billing);
        return XRT_MANAGED_REFCOUNT;
    }
    XrtNetReadiness *ready = memory;
    *ready = (XrtNetReadiness){.poller=poller,.owner=owner,.descriptor=descriptor,.deadline=deadline,
        .events=write ? XR_OS_NET_POLL_WRITE : XR_OS_NET_POLL_READ};
    atomic_init(&ready->references, 2);
    atomic_init(&ready->cancelled, false);
    xrt_sched_lock(poller->scheduler);
    status = xrt_sched_external_arm(poller->scheduler, ready_revoke, ready_retire, ready, &ready->wait);
    if (status == XRT_MANAGED_OK) ready->wait.release = ready_release;
    xrt_sched_unlock(poller->scheduler);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(owner.billing, ready, sizeof(*ready));
        owner.drop(owner.context);
        xrt_billing_owner_drop(owner.billing);
        return status;
    }
    atomic_fetch_add_explicit(&poller->live, 1, memory_order_relaxed);
    xr_mutex_lock(&poller->lock);
    ready->next = poller->pending;
    poller->pending = ready;
    xr_mutex_unlock(&poller->lock);
    XR_CHECK(xr_os_net_wake_signal(&poller->wake), "publish a new socket readiness registration");
    *empty = ready;
    return XRT_MANAGED_OK;
}

XR_FUNC bool xrt_net_ready_take(XrtNetReadiness **owned, XrtNetReadyStatus *out) {
    if (!owned || !*owned || !out) return false;
    XrtNetReadiness *ready = *owned;
    xr_mutex_lock(&ready->poller->lock);
    const bool notified = ready->notified;
    if (notified) *out = ready->result;
    xr_mutex_unlock(&ready->poller->lock);
    if (notified) {
        xrt_sched_external_release(&ready->wait);
        *owned = NULL;
        ready_release(ready);
    }
    return notified;
}

XR_FUNC void xrt_net_ready_abandon(XrtNetReadiness **owned) {
    if (!owned || !*owned) return;
    XrtNetReadiness *ready = *owned;
    xrt_sched_external_forget_receiver(&ready->wait);
    xrt_net_ready_cancel(ready);
    *owned = NULL;
    ready_release(ready);
}
