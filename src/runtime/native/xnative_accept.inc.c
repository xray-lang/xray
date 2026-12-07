/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_accept.inc.c - Billed accept requests and scheduler withdrawal
 */
typedef enum AcceptState { ACCEPT_WAITING, ACCEPT_DONE, ACCEPT_REVOKED } AcceptState;

typedef struct XrtAcceptRequest {
    XrtListenerAccept accept;
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    const XrtValuePlan *connection_plan;
    XrtHostNullableSlots output;
    XrtTaskPark park;
    _Atomic(unsigned) references;
    AcceptState state;
} XrtAcceptRequest;

typedef struct XrtAcceptShard {
    struct XrtAcceptShard *next;
    XrtScheduler *scheduler;
    XrOsAcceptPoller poller;
    xr_thread_t worker;
    XrtAcceptRequest *requests[XR_OS_ACCEPT_BATCH];
    size_t count;
    bool closing, finished;
} XrtAcceptShard;

static void accept_request_drop(XrtAcceptRequest *request) {
    if (atomic_fetch_sub_explicit(&request->references, 1u, memory_order_acq_rel) != 1u) return;
    XrtBillingOwner *billing = request->billing;
    xrt_listener_accept_drop(&request->accept);
    xrt_value_plan_drop((XrtValuePlan *)request->connection_plan);
    xrt_managed_metadata_free(billing, request, sizeof(*request));
    xrt_billing_owner_drop(billing);
}

static bool accept_withdraw(XrtAcceptRequest *request, bool wake) {
    if (request->state != ACCEPT_WAITING) return false;
    request->state = ACCEPT_REVOKED;
    xrt_listener_accept_cancel(&request->accept);
    external_wait_end(request->scheduler, &request->park, wake);
    return true;
}

static bool accept_revoke(void *context) {
    return accept_withdraw(context, true);
}

static void accept_done(XrtAcceptShard *shard, XrtAcceptRequest *request) {
    XrtScheduler *s = shard->scheduler;
    xrt_sched_lock(s);
    size_t index = 0;
    while (index < shard->count && shard->requests[index] != request) ++index;
    XR_CHECK(index < shard->count, "a provider retires one registered accept");
    --shard->count;
    for (; index < shard->count; ++index) shard->requests[index] = shard->requests[index + 1];
    if (request->state == ACCEPT_WAITING) {
        request->state = ACCEPT_DONE;
        bool wake = !atomic_load_explicit(&s->core->closing, memory_order_relaxed);
        external_wait_end(s, &request->park, wake);
    }
    xrt_sched_unlock(s);
    accept_request_drop(request);
}

static int accept_batch_delay(XrtAcceptRequest *const *requests, size_t count, uint64_t now) {
    uint64_t first = 0;
    for (size_t i = 0; i < count; ++i) {
        uint64_t deadline = requests[i]->accept.deadline_ms;
        if (deadline && (!first || deadline < first)) first = deadline;
    }
    if (!first) return -1;
    uint64_t remaining = first > now ? first - now : 0;
    return remaining > (uint64_t)INT_MAX ? INT_MAX : (int)remaining;
}

static void accept_fail_shard(XrtAcceptShard *shard, XrOsAcceptResult failure) {
    XrtScheduler *s = shard->scheduler;
    xrt_sched_lock(s);
    shard->closing = true;
    size_t count = shard->count;
    XrtAcceptRequest *requests[XR_OS_ACCEPT_BATCH];
    for (size_t i = 0; i < count; ++i) requests[i] = shard->requests[i];
    xrt_sched_unlock(s);
    for (size_t i = 0; i < count; ++i) {
        xrt_listener_accept_step(&requests[i]->accept, failure);
        accept_done(shard, requests[i]);
    }
}

static void accept_worker_finished(XrtAcceptShard *shard) {
    XrtScheduler *s = shard->scheduler;
    xr_os_accept_poller_close(&shard->poller);
    xrt_sched_lock(s);
    XR_CHECK(shard->closing && !shard->count, "an accept worker closes after its last request");
    shard->finished = true;
    xrt_sched_unlock(s);
}

static void *accept_worker(void *context) {
    XrtAcceptShard *shard = context;
    XrtScheduler *s = shard->scheduler;
    XrtAcceptRequest *requests[XR_OS_ACCEPT_BATCH];
    XrOsAcceptKey keys[XR_OS_ACCEPT_BATCH];
    for (;;) {
        xrt_sched_lock(s);
        size_t count = shard->count;
        if (shard->closing && !count) {
            xrt_sched_unlock(s);
            break;
        }
        /* Changes to this snapshot and wake writes share the scheduler hold.
         * A later addition always leaves a pending wake. */
        XR_CHECK(xr_os_accept_poller_clear(&shard->poller), "a live provider owns its control event");
        for (size_t i = 0; i < count; ++i) {
            requests[i] = shard->requests[i];
            keys[i] = xrt_listener_accept_key(&requests[i]->accept);
        }
        xrt_sched_unlock(s);

        uint32_t ready;
        int delay = accept_batch_delay(requests, count, xr_time_monotonic_ms());
        XrOsAcceptResult observed = xr_os_accept_poller_wait(&shard->poller, keys, count, delay, &ready);
        if (observed.status == XR_ACCEPT_IO) {
            accept_fail_shard(shard, observed);
            break;
        }
        uint64_t now = xr_time_monotonic_ms();
        for (size_t i = 0; i < count; ++i) {
            XrtAcceptRequest *request = requests[i];
            uint64_t deadline = request->accept.deadline_ms;
            if ((ready & (UINT32_C(1) << i)) || (deadline && deadline <= now)) {
                xrt_listener_accept_step(&request->accept, observed);
                if (request->accept.result.status != XR_ACCEPT_PENDING) accept_done(shard, request);
            }
        }
    }
    accept_worker_finished(shard);
    return NULL;
}

static XrtManagedStatus accept_shard_get(XrtScheduler *s, XrtAcceptShard **output) {
    for (XrtAcceptShard *shard = s->core->acceptors; shard; shard = shard->next) {
        if (shard->closing || shard->count == XR_OS_ACCEPT_BATCH) continue;
        *output = shard;
        return XRT_MANAGED_OK;
    }
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing, sizeof(XrtAcceptShard), &memory);
    if (status != XRT_MANAGED_OK) return status;
    XrtAcceptShard *shard = memory;
    *shard = (XrtAcceptShard){.scheduler=s,.next=s->core->acceptors};
    if (!xr_os_accept_poller_open(&shard->poller)) {
        xrt_managed_metadata_free(s->billing, shard, sizeof(*shard));
        return XRT_MANAGED_OOM;
    }
    sched_leave_solo(s->core);
    if (!xr_thread_create(&shard->worker, accept_worker, shard)) {
        xr_os_accept_poller_close(&shard->poller);
        xrt_managed_metadata_free(s->billing, shard, sizeof(*shard));
        return XRT_MANAGED_OOM;
    }
    s->core->acceptors = shard;
    *output = shard;
    return XRT_MANAGED_OK;
}

static void accept_service_close(XrtSchedCore *core) {
    for (XrtAcceptShard *shard = core->acceptors; shard; shard = shard->next) {
        if (shard->closing) continue;
        shard->closing = true;
        for (size_t i = 0; i < shard->count; ++i) (void)accept_withdraw(shard->requests[i], false);
        XR_CHECK(xr_os_accept_poller_wake(&shard->poller), "closing wakes the accept provider");
    }
}

static void accept_join_shards(XrtScheduler *s, XrtAcceptShard *shard) {
    while (shard) {
        XrtAcceptShard *next = shard->next;
        XR_CHECK(xr_thread_join(shard->worker, NULL) == 0, "retire accept before its execution");
        xrt_managed_metadata_free(s->billing, shard, sizeof(*shard));
        shard = next;
    }
}

static void accept_service_join(XrtScheduler *s) {
    XrtAcceptShard *shards = s->core->acceptors;
    s->core->acceptors = NULL;
    accept_join_shards(s, shards);
}

static XrtAcceptShard *accept_take_finished(XrtSchedCore *core) {
    XrtAcceptShard *finished = NULL;
    XrtAcceptShard **link = &core->acceptors;
    while (*link) {
        XrtAcceptShard *shard = *link;
        if (shard->finished) {
            *link = shard->next;
            shard->next = finished;
            finished = shard;
        } else link = &shard->next;
    }
    return finished;
}

static XrtManagedStatus accept_output(const XrtHostNullableSlots *output, const XrtValuePlan *expected,
    XrtHostNullablePlaces *places) {
    XrtValueRoot *values = xrt_value_root_active();
    XrtManagedRoot *root = values ? xrt_native_values_existing_root(values) : NULL;
    if (!root) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = xrt_host_nullable_prepare(output, root, places);
    if (status == XRT_MANAGED_OK && places->current && !xrt_class_backing_matches(places->current, expected))
        return XRT_MANAGED_ARGUMENT;
    return status;
}

static XrtManagedStatus accept_publish(XrtAcceptRequest *request, XrOsAcceptResult *output) {
    XrtHostNullablePlaces places;
    XrtManagedStatus status = accept_output(&request->output, request->connection_plan, &places);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *peer = NULL;
    XrOsAcceptResult result = {0};
    status = xrt_listener_accept_take(&request->accept, &result, &peer);
    if (status == XRT_MANAGED_OK) {
        if (peer) status = xrt_managed_slot_adopt(request->output.frame, request->output.temporary, &peer);
        if (status == XRT_MANAGED_OK) {
            status = xrt_host_nullable_publish(&places, result.status == XR_ACCEPT_OK);
            if (status != XRT_MANAGED_OK && result.status == XR_ACCEPT_OK)
                (void)xrt_managed_slot_drop(request->output.frame, request->output.temporary);
        }
        if (status == XRT_MANAGED_OK) *output = result;
    }
    xrt_managed_drop(peer);
    return status;
}

static XrtManagedStatus accept_register(XrtAcceptRequest *request, XrtAcceptWait *wait) {
    XrtScheduler *s = request->scheduler;
    xrt_sched_lock(s);
    XrtAcceptShard *finished = accept_take_finished(s->core);
    XrtManagedStatus status = XRT_MANAGED_CLOSED;
    if (!s->disposing && !atomic_load_explicit(&s->core->closing, memory_order_relaxed)) {
        /* Shards serve the execution; request storage and socket obligations
         * belong to the active actor, which may have its own billed root. */
        status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
        XrtAcceptShard *shard = NULL;
        if (status == XRT_MANAGED_OK) status = accept_shard_get(s, &shard);
        if (status == XRT_MANAGED_OK) status = xrt_sched_park_arm(s, accept_revoke, request, &request->park);
        if (status == XRT_MANAGED_OK) {
            wait->request = request;
            wait->ready = XRT_TASK_PARKED;
            ++s->core->external_waits;
            atomic_store_explicit(&request->references, 2u, memory_order_relaxed);
            shard->requests[shard->count++] = request;
            XR_CHECK(xr_os_accept_poller_wake(&shard->poller), "registered accept wakes its provider");
        }
    }
    xrt_sched_unlock(s);
    accept_join_shards(s, finished);
    return status;
}

XR_FUNC XrtManagedStatus xrt_native_accept_begin(const XrtNativeAcceptCall *call, XrtAcceptWait *wait,
    XrOsAcceptResult *output) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtValueRoot *values = xrt_value_root_active();
    if (!call || !s || !values || values->implicit || !wait || wait->request || wait->ready || !output ||
        !xrt_connect_socket_binding_matches(call->connection) ||
        !xrt_listener_matches(call->listener, call->listener_plan)) return XRT_MANAGED_ARGUMENT;
    XrtHostNullablePlaces places;
    XrtManagedStatus status = accept_output(&call->output, call->connection.plan, &places);
    XrtBillingOwner *billing = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_native_values_prepare(values, &billing);
    if (status != XRT_MANAGED_OK) return status;
    if (call->connection.ops->billing != billing || call->listener->ops->billing != billing) return XRT_MANAGED_ARGUMENT;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, sizeof(XrtAcceptRequest), &memory);
    if (status != XRT_MANAGED_OK || !xrt_value_plan_retain((XrtValuePlan *)call->connection.plan)) {
        if (memory) xrt_managed_metadata_free(billing, memory, sizeof(XrtAcceptRequest));
        xrt_billing_owner_drop(billing);
        return status == XRT_MANAGED_OK ? XRT_MANAGED_REFCOUNT : status;
    }
    XrtAcceptRequest *request = memory;
    *request = (XrtAcceptRequest){.scheduler=s,.billing=billing,.connection_plan=call->connection.plan,
        .output=call->output};
    atomic_init(&request->references, 1u);
    status = xrt_listener_accept_start(call->listener, call->listener_plan, call->connection,
        call->deadline_ms, &request->accept);
    if (status == XRT_MANAGED_OK && request->accept.result.status == XR_ACCEPT_PENDING) {
        status = accept_register(request, wait);
        if (status == XRT_MANAGED_OK) {
            *output = (XrOsAcceptResult){XR_ACCEPT_PENDING, 0};
            return status;
        }
    } else if (status == XRT_MANAGED_OK) status = accept_publish(request, output);
    accept_request_drop(request);
    return status;
}

XR_FUNC XrtManagedStatus xrt_native_accept_finish(XrtAcceptWait *wait, XrOsAcceptResult *output) {
    if (!wait || !wait->request || wait->ready != XRT_TASK_PARKED || !output ||
        wait->request->scheduler != xrt_execution_tasks()) return XRT_MANAGED_ARGUMENT;
    XrtAcceptRequest *request = wait->request;
    xrt_sched_lock(request->scheduler);
    bool done = request->state == ACCEPT_DONE;
    xrt_sched_unlock(request->scheduler);
    if (!done) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = accept_publish(request, output);
    *wait = (XrtAcceptWait){0};
    accept_request_drop(request);
    return status;
}

XRAY_API XrtManagedStatus xrt_native_net_accept_park(const XrtAcceptWait *wait, XrtManagedRoot *root,
    XrtManagedFrame *active, XrtManagedFrame **parked, const XrtManagedFrameCapture *managed, size_t managed_count,
    const XrtAcceptTaskCapture *tasks, size_t task_count) {
    if (!wait || !wait->request || wait->ready != XRT_TASK_PARKED || !active || (!tasks && task_count))
        return XRT_MANAGED_ARGUMENT;
    XrtScheduler *scheduler = wait->request->scheduler;
    if (scheduler != xrt_execution_tasks() || wait->request->accept.root != root ||
        wait->request->output.frame != active) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = XRT_MANAGED_OK;
    size_t acquired = 0;
    for (; acquired < task_count; ++acquired) {
        XrtAcceptTaskCapture task = tasks[acquired];
        if (!task.held) status = xrt_sched_retain(scheduler, task.borrowed);
        else if (task.held != task.borrowed) status = XRT_MANAGED_ARGUMENT;
        if (status != XRT_MANAGED_OK) break;
    }
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_frame_park_captures(root, active, parked, managed, managed_count);
    if (status != XRT_MANAGED_OK)
        while (acquired) {
            XrtAcceptTaskCapture task = tasks[--acquired];
            if (!task.held) {
                XrtManagedStatus retired = xrt_sched_unwind_release(scheduler, task.borrowed);
                XR_CHECK(retired == XRT_MANAGED_OK, "a rejected frame releases the Task capture it retained");
            }
        }
    return status;
}

XRAY_API void xrt_native_accept_drop(XrtAcceptWait *wait) {
    if (!wait || !wait->request) return;
    XrtAcceptRequest *request = wait->request;
    xrt_sched_lock(request->scheduler);
    (void)accept_revoke(request);
    xrt_sched_unlock(request->scheduler);
    *wait = (XrtAcceptWait){0};
    accept_request_drop(request);
}
