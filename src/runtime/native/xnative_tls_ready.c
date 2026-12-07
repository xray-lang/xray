/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_tls_ready.h"
#include "xnative_managed.h"
#include "xnative_task_record.h"
#include "base/xchecks.h"
#include "base/xsigned_rc.h"
#include "os/os_net_readiness.h"
#include "os/os_time.h"
#include <limits.h>

struct XrtTlsReadiness {
    XrtTlsReadiness *next;
    XrtTlsPoller *poller;
    XrtExternalWait wait;
    XrtManagedHeader *guard;
    xr_socket_t descriptor;
    uint64_t deadline;
    short events;
    atomic_uint references;
    atomic_bool cancelled;
    bool notified;
    XrOsTlsStatus result;
};

struct XrtTlsPoller {
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    xr_thread_t thread;
    xr_mutex_t lock;
    xr_cond_t retired;
    XrtTlsReadiness *pending;
    XrOsNetWake wake;
    atomic_size_t live;
    bool closing;
};

static void ready_release(void *context) {
    XrtTlsReadiness *ready = context;
    if (atomic_fetch_sub_explicit(&ready->references, 1u, memory_order_acq_rel) != 1u) return;
    XrtTlsPoller *poller = ready->poller;
    xrt_managed_metadata_free(poller->billing, ready, sizeof(*ready));
    atomic_fetch_sub_explicit(&poller->live, 1, memory_order_release);
}

XR_FUNC void xrt_tls_ready_cancel(XrtTlsReadiness *ready) {
    if (ready && !atomic_exchange_explicit(&ready->cancelled, true, memory_order_acq_rel))
        XR_CHECK(xr_os_net_wake_signal(&ready->poller->wake), "the TLS readiness owner can be woken");
}

static bool ready_revoke(void *context) {
    XrtTlsReadiness *ready = context;
    /* A recalled root continuation keeps its original registration. Its
     * provider wakeup can still reach the root after scheduler handback. */
    XrtTask *task = ready->wait.park.task;
    if (task && !task->root_continuation) xrt_tls_ready_cancel(ready);
    return false;
}

static void ready_retire(void *context) {
    XrtTlsReadiness *ready = context;
    XrtTlsPoller *poller = ready->poller;
    xrt_tls_ready_cancel(ready);
    xr_mutex_lock(&poller->lock);
    while (!ready->notified) xr_cond_wait(&poller->retired, &poller->lock);
    xr_mutex_unlock(&poller->lock);
}

/* Neither the descriptor nor its readiness request may be reused until
 * the producer drops it from the watched set and leaves scheduler delivery. */
static void ready_notify(XrtTlsReadiness *ready) {
    XrtTlsPoller *poller = ready->poller;
    xrt_managed_drop(ready->guard);
    ready->guard = NULL;
    xrt_sched_external_complete(&ready->wait);
    xr_mutex_lock(&poller->lock);
    ready->notified = true;
    xr_cond_broadcast(&poller->retired);
    xr_mutex_unlock(&poller->lock);
}

static XrtTlsReadiness *ready_collect(XrtTlsPoller *poller, XrtTlsReadiness *snapshot,
    XrOsNetPollFd *fds, XrOsTlsStatus failure, uint64_t now) {
    XrtTlsReadiness *done = NULL;
    size_t index = 1;
    for (XrtTlsReadiness **link = &poller->pending; *link;) {
        XrtTlsReadiness *ready = *link;
        short events = 0;
        const bool watched = ready == snapshot;
        if (watched) {
            if (fds) events = fds[index++].revents;
            snapshot = snapshot->next;
        }
        XrOsTlsStatus status;
        if (poller->closing || atomic_load_explicit(&ready->cancelled, memory_order_acquire))
            status = XR_OS_TLS_CANCELLED;
        else if (now >= ready->deadline) status = XR_OS_TLS_TIMEOUT;
        else if (watched && failure != XR_OS_TLS_PREPARED) status = failure;
        else if (events & POLLNVAL) status = XR_OS_TLS_IO;
        else if (events) status = XR_OS_TLS_PREPARED;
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

/* A single execution thread multiplexes the entire set without touching
 * SSL state. Tasks own every provider step and the provider result. */
static void *ready_worker(void *context) {
    XrtTlsPoller *poller = context;
    XrOsNetPollFd local[16], *fds = local;
    size_t capacity = sizeof(local) / sizeof(*local);
    for (;;) {
        xr_mutex_lock(&poller->lock);
        XrtTlsReadiness *snapshot = poller->pending;
        bool closing = poller->closing;
        size_t count = 1;
        uint64_t deadline = UINT64_MAX;
        for (XrtTlsReadiness *watch = snapshot; watch; watch = watch->next) {
            ++count;
            if (watch->deadline < deadline) deadline = watch->deadline;
        }
        xr_mutex_unlock(&poller->lock);

        XrOsTlsStatus failure = XR_OS_TLS_PREPARED;
        if (count > capacity) {
            void *larger = NULL;
            XrtManagedStatus allocated = count > SIZE_MAX / sizeof(*fds) ? XRT_MANAGED_OVERFLOW :
                xrt_managed_metadata_allocate(poller->billing, count * sizeof(*fds), &larger);
            if (allocated == XRT_MANAGED_OK) {
                if (fds != local) xrt_managed_metadata_free(poller->billing, fds, capacity * sizeof(*fds));
                fds = larger;
                capacity = count;
            } else failure = xrt_tls_ready_failure(allocated);
        }
        int observed = -1;
        if (!closing && failure == XR_OS_TLS_PREPARED) {
            fds[0] = (XrOsNetPollFd){.fd=poller->wake.reader,.events=XR_OS_NET_POLL_READ};
            size_t index = 1;
            for (XrtTlsReadiness *watch = snapshot; watch; watch = watch->next)
                fds[index++] = (XrOsNetPollFd){.fd=watch->descriptor,.events=watch->events};
            const uint64_t now = xr_time_monotonic_ms(), duration = deadline > now ? deadline - now : 0;
            observed = xr_os_net_poll(fds, count, duration > INT_MAX ? INT_MAX : (int)duration);
            if (observed < 0) failure = XR_OS_TLS_IO;
            else if (observed > 0 && fds[0].revents)
                XR_CHECK(xr_os_net_wake_drain(&poller->wake), "the TLS readiness signal remains live");
        }
        xr_mutex_lock(&poller->lock);
        XrtTlsReadiness *done = ready_collect(poller, snapshot, observed >= 0 ? fds : NULL, failure,
            xr_time_monotonic_ms());
        xr_mutex_unlock(&poller->lock);
        while (done) {
            XrtTlsReadiness *ready = done;
            done = ready->next;
            ready_notify(ready);
        }
        if (closing) break;
    }
    if (fds != local) xrt_managed_metadata_free(poller->billing, fds, capacity * sizeof(*fds));
    return NULL;
}

XR_FUNC XrtManagedStatus xrt_tls_poller_new(XrtScheduler *scheduler, XrtBillingOwner *billing,
    XrtTlsPoller **empty) {
    if (!scheduler || scheduler != xrt_execution_tasks() || !billing || !empty || *empty)
        return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtTlsPoller), &memory);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) {
        xrt_managed_metadata_free(billing, memory, sizeof(XrtTlsPoller));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtTlsPoller *poller = memory;
    *poller = (XrtTlsPoller){.scheduler=scheduler,.billing=billing,.wake=XR_OS_NET_WAKE_EMPTY};
    atomic_init(&poller->live, 0);
    xr_mutex_init(&poller->lock);
    xr_cond_init(&poller->retired);
    if (!xr_os_net_wake_open(&poller->wake) || !xr_thread_create(&poller->thread, ready_worker, poller)) {
        xr_os_net_wake_close(&poller->wake);
        xr_cond_destroy(&poller->retired);
        xr_mutex_destroy(&poller->lock);
        xrt_managed_metadata_free(billing, poller, sizeof(*poller));
        xrt_billing_owner_drop(billing);
        return XRT_MANAGED_OOM;
    }
    *empty = poller;
    return XRT_MANAGED_OK;
}

XR_FUNC void xrt_tls_poller_drop(XrtTlsPoller **owned) {
    if (!owned || !*owned) return;
    XrtTlsPoller *poller = *owned;
    *owned = NULL;
    XR_CHECK(!atomic_load_explicit(&poller->live, memory_order_acquire),
        "release TLS waits before the execution's readiness owner");
    xr_mutex_lock(&poller->lock);
    poller->closing = true;
    xr_mutex_unlock(&poller->lock);
    XR_CHECK(xr_os_net_wake_signal(&poller->wake), "the readiness owner is still live at shutdown");
    XR_CHECK(xr_thread_join(poller->thread, NULL) == 0, "join readiness before dropping its execution");
    xr_os_net_wake_close(&poller->wake);
    xr_cond_destroy(&poller->retired);
    xr_mutex_destroy(&poller->lock);
    XrtBillingOwner *billing = poller->billing;
    xrt_managed_metadata_free(billing, poller, sizeof(*poller));
    xrt_billing_owner_drop(billing);
}

XR_FUNC bool xrt_tls_poller_matches(const XrtTlsPoller *poller, XrtScheduler *scheduler, XrtBillingOwner *billing) {
    return poller && poller->scheduler == scheduler && poller->billing == billing;
}

XR_FUNC XrtManagedStatus xrt_tls_poller_for_execution(XrtScheduler *scheduler, XrtBillingOwner *billing,
    XrtTlsPoller **empty) {
    if (!empty || *empty || !scheduler || scheduler != xrt_execution_tasks() || !scheduler->core || !billing)
        return XRT_MANAGED_ARGUMENT;
    xrt_sched_lock(scheduler);
    XrtTlsPoller *poller = scheduler->tls_poller;
    xrt_sched_unlock(scheduler);
    if (!poller) {
        XrtTlsPoller *created = NULL;
        XrtManagedStatus status = xrt_tls_poller_new(scheduler, billing, &created);
        if (status != XRT_MANAGED_OK) return status;
        xrt_sched_lock(scheduler);
        if (!scheduler->tls_poller) {
            scheduler->tls_poller = created;
            created = NULL;
        }
        poller = scheduler->tls_poller;
        xrt_sched_unlock(scheduler);
        xrt_tls_poller_drop(&created);
    }
    if (!xrt_tls_poller_matches(poller, scheduler, billing)) return XRT_MANAGED_ARGUMENT;
    *empty = poller;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_tls_ready_arm(XrtTlsPoller *poller, XrtManagedHeader *guard,
    xr_socket_t descriptor, XrOsTlsStatus want,
    uint64_t deadline, XrtTlsReadiness **empty) {
    if (!poller || poller->scheduler != xrt_execution_tasks() || !guard || !guard->ops ||
            guard->ops->billing != poller->billing ||
            descriptor == XR_INVALID_SOCKET || !deadline || !empty || *empty ||
            (want != XR_OS_TLS_WANT_READ && want != XR_OS_TLS_WANT_WRITE)) return XRT_MANAGED_ARGUMENT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(poller->billing, sizeof(XrtTlsReadiness), &memory);
    if (status != XRT_MANAGED_OK) return status;
    /* The task exclusively uses the TLS stream. Its poller pin is an
     * independent lifetime owner that may retire on the polling thread. */
    if (!xr_signed_rc_retain_published_leaf(&guard->references)) {
        xrt_managed_metadata_free(poller->billing, memory, sizeof(XrtTlsReadiness));
        return XRT_MANAGED_REFCOUNT;
    }
    XrtTlsReadiness *ready = memory;
    *ready = (XrtTlsReadiness){.poller=poller,.guard=guard,.descriptor=descriptor,.deadline=deadline,
        .events=want == XR_OS_TLS_WANT_READ ? XR_OS_NET_POLL_READ : XR_OS_NET_POLL_WRITE};
    atomic_init(&ready->references, 2);
    atomic_init(&ready->cancelled, false);
    xrt_sched_lock(poller->scheduler);
    status = xrt_sched_external_arm(poller->scheduler, ready_revoke, ready_retire, ready, &ready->wait);
    if (status == XRT_MANAGED_OK) ready->wait.release = ready_release;
    xrt_sched_unlock(poller->scheduler);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(poller->billing, ready, sizeof(*ready));
        xrt_managed_drop(guard);
        return status;
    }
    atomic_fetch_add_explicit(&poller->live, 1, memory_order_relaxed);
    xr_mutex_lock(&poller->lock);
    ready->next = poller->pending;
    poller->pending = ready;
    xr_mutex_unlock(&poller->lock);
    XR_CHECK(xr_os_net_wake_signal(&poller->wake), "publish a new TLS readiness registration");
    *empty = ready;
    return XRT_MANAGED_OK;
}

XR_FUNC bool xrt_tls_ready_take(XrtTlsReadiness **owned, XrOsTlsStatus *out) {
    if (!owned || !*owned || !out) return false;
    XrtTlsReadiness *ready = *owned;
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

XR_FUNC void xrt_tls_ready_abandon(XrtTlsReadiness **owned) {
    if (!owned || !*owned) return;
    XrtTlsReadiness *ready = *owned;
    xrt_sched_external_forget_receiver(&ready->wait);
    xrt_tls_ready_cancel(ready);
    *owned = NULL;
    ready_release(ready);
}
