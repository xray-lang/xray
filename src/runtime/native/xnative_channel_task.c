/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_channel_task.h"
#include "base/xchecks.h"
#include "os/os_random.h"
#include "xray_native_channel.h"
#include "xray_native_values.h"
#include "xnative_execution.h"
#include "shared/xerror_codes.h"
#include <limits.h>

typedef struct ChannelPromise ChannelPromise;
struct XrtChannelDeadline {
    XrtSingleScheduler *scheduler;
    XrtTimerEntry timer;
    uint64_t generation;
    unsigned references;
    XrtChannelDeadlineState state;
    ChannelPromise *subscriber;
};
struct ChannelPromise {
    XrtSingleScheduler *scheduler;
    XrtBillingOwner *billing;
    XrtTaskId id;
    unsigned references;
    XrtChannelDeadline *deadline;
    XrtChannelWait *operation;
    XrtChannelSelectWatch *watch;
    bool timed_operation;
    /* Without a promise id the registration parks its step directly. */
    XrtSinglePark park;
};

static void deadline_notify(void *context, XrtTimerEvent event) {
    XrtChannelDeadline *deadline = context;
    XrtChannelResult outcome = XRT_CHANNEL_CANCELLED;
    switch (event) {
    case XRT_TIMER_DUE:
        deadline->state = XRT_CHANNEL_DEADLINE_DUE;
        outcome = XRT_CHANNEL_TIMED_OUT;
        break;
    case XRT_TIMER_CLOCK_FAILED:
        deadline->state = XRT_CHANNEL_DEADLINE_BAD_CLOCK;
        outcome = XRT_CHANNEL_BAD_CLOCK;
        break;
    case XRT_TIMER_SHUTDOWN:
        deadline->state = XRT_CHANNEL_DEADLINE_CANCELLED;
        break;
    }
    ChannelPromise *subscriber = deadline->subscriber;
    if (!subscriber) return;
    if (subscriber->operation) xrt_channel_wait_finish(subscriber->operation, outcome);
    else xrt_channel_select_watch_wake(subscriber->watch);
}
XR_FUNC XrtManagedStatus xrt_channel_deadline_new(XrtSingleScheduler *scheduler, int64_t ms,
    XrtChannelDeadline **empty) {
    if (!scheduler || scheduler->disposing || !scheduler->values || !empty || *empty)
        return XRT_MANAGED_ARGUMENT;
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) return XRT_MANAGED_BOUNDS;
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    void *storage = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(XrtChannelDeadline), &storage);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelDeadline *deadline = storage;
    *deadline = (XrtChannelDeadline){.scheduler=scheduler, .references=1, .state=XRT_CHANNEL_DEADLINE_WAITING};
    status = xrt_single_timer_arm(scheduler, &deadline->timer, ms, deadline_notify, deadline, &deadline->generation);
    if (status == XRT_MANAGED_OK) *empty = deadline;
    else xrt_channel_deadline_drop(deadline);
    return status;
}
XR_FUNC void xrt_channel_deadline_drop(XrtChannelDeadline *deadline) {
    if (!deadline || --deadline->references) return;
    xrt_single_timer_cancel(&deadline->timer, deadline->generation);
    xrt_managed_metadata_free(deadline->scheduler->billing, deadline, sizeof(*deadline));
}

static bool promise_retain(void *context) {
    ChannelPromise *promise = context;
    if (promise->references == UINT_MAX) return false;
    ++promise->references;
    return true;
}
static void promise_drop(void *context) {
    ChannelPromise *promise = context;
    if (--promise->references) return;
    if (promise->deadline) {
        if (promise->deadline->subscriber == promise) promise->deadline->subscriber = NULL;
        xrt_channel_deadline_drop(promise->deadline);
    }
    if (!promise->scheduler->disposing && !promise->id) {
        xrt_single_park_drop(promise->scheduler, promise->park);
    } else if (!promise->scheduler->disposing) {
        xrt_single_close_wait(promise->scheduler,promise->id);
        XrtManagedStatus status = xrt_single_release(promise->scheduler, promise->id);
        XR_CHECK(status == XRT_MANAGED_OK, "channel registration owns its promise");
    }
    if (promise->scheduler->disposing) xrt_managed_metadata_free(promise->billing, promise, sizeof(*promise));
    else xrt_metadata_spare_return(promise->billing, &promise->scheduler->channel_promise, promise, sizeof(*promise));
}
static void promise_ready(void *context) {
    ChannelPromise *promise = context;
    if (promise->deadline) {
        promise->deadline->subscriber = NULL;
        if (promise->timed_operation)
            xrt_single_timer_cancel(&promise->deadline->timer, promise->deadline->generation);
    }
    if (promise->scheduler->disposing) return;
    if (!promise->id) {
        xrt_single_unpark(promise->scheduler, promise->park);
        return;
    }
    XrtManagedStatus status = xrt_single_resolve(promise->scheduler, promise->id, (XrtTaskResult){0});
    XR_CHECK(status == XRT_MANAGED_OK, "a channel operation resolves its promise exactly once");
}
static XrtManagedStatus promise_new(XrtSingleScheduler *scheduler, ChannelPromise **output) {
    XrtTaskId ready = 0;
    XrtManagedStatus status = xrt_single_promise(scheduler, &ready);
    if (status != XRT_MANAGED_OK) return status;
    void *storage = NULL;
    status = xrt_metadata_spare_acquire(scheduler->billing, &scheduler->channel_promise, sizeof(ChannelPromise), &storage);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_single_release(scheduler, ready);
        return status;
    }
    ChannelPromise *promise = storage;
    *promise = (ChannelPromise){.scheduler=scheduler, .billing=scheduler->billing, .id=ready, .references=1};
    *output = promise;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus promise_park(XrtSingleScheduler *scheduler, ChannelPromise **output) {
    XrtSinglePark park = {0};
    XrtManagedStatus status = xrt_single_park(scheduler, &park);
    if (status != XRT_MANAGED_OK) return status;
    void *storage = NULL;
    status = xrt_metadata_spare_acquire(scheduler->billing, &scheduler->channel_promise, sizeof(ChannelPromise), &storage);
    if (status != XRT_MANAGED_OK) {
        xrt_single_park_drop(scheduler, park);
        return status;
    }
    ChannelPromise *promise = storage;
    *promise = (ChannelPromise){.scheduler=scheduler, .billing=scheduler->billing, .references=1, .park=park};
    *output = promise;
    return XRT_MANAGED_OK;
}
static void promise_cancel_wait(void *context) {
    ChannelPromise *promise = context;
    if (promise->operation) (void)xrt_channel_wait_cancel(promise->operation);
    else xrt_channel_select_watch_wake(promise->watch);
}
static XrtChannelWake promise_wake(ChannelPromise *promise) {
    return (XrtChannelWake){.ready=promise_ready, .lease={promise, promise_retain, promise_drop}};
}
static XrtManagedStatus channel_task_wait(XrtSingleScheduler *scheduler, XrtManagedHeader *endpoint,
    const XrtValuePlan *element, const void *message, bool send, const int64_t *ms, XrtChannelTaskWait *empty) {
    if (!scheduler || !empty || empty->operation || empty->ready) return XRT_MANAGED_ARGUMENT;
    XrtChannelDeadline *deadline = NULL;
    XrtManagedStatus status = ms ? xrt_channel_deadline_new(scheduler, *ms, &deadline) : XRT_MANAGED_OK;
    if (status != XRT_MANAGED_OK) return status;
    ChannelPromise *promise = NULL;
    status = promise_new(scheduler, &promise);
    if (status != XRT_MANAGED_OK) { xrt_channel_deadline_drop(deadline); return status; }
    if (deadline) {
        promise->deadline = deadline;
        promise->timed_operation = true;
        deadline->subscriber = promise;
    }
    XrtChannelWake wake = promise_wake(promise);
    XrtChannelWait *operation = NULL;
    status = xrt_channel_wait_deadline(endpoint, send, element, message, wake,
        deadline ? deadline->state : XRT_CHANNEL_DEADLINE_WAITING, &operation);
    promise->operation = operation;
    if (status == XRT_MANAGED_OK) {
        xrt_single_on_wait_cancel(scheduler,promise->id,promise_cancel_wait,promise);
        *empty = (XrtChannelTaskWait){operation, promise->id};
    }
    promise_drop(promise);
    return status;
}
/* Untimed i64 operations park the running step, or the root, directly. The
 * wakeup enqueues it without creating, resolving or retiring a promise task. */
static XrtManagedStatus channel_task_park(XrtSingleScheduler *scheduler, XrtManagedHeader *endpoint,
    const XrtValuePlan *element, const void *message, bool send, XrtChannelI64Wait *empty) {
    ChannelPromise *promise = NULL;
    XrtManagedStatus status = promise_park(scheduler, &promise);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelWait *operation = NULL;
    status = xrt_channel_wait_deadline(endpoint, send, element, message, promise_wake(promise),
        XRT_CHANNEL_DEADLINE_WAITING, &operation);
    promise->operation = operation;
    if (status == XRT_MANAGED_OK) {
        xrt_single_on_park_cancel(scheduler, promise->park, promise_cancel_wait, promise);
        *empty = (XrtChannelI64Wait){operation, XRT_TASK_PARKED};
    }
    promise_drop(promise);
    return status;
}
XR_FUNC XrtManagedStatus xrt_channel_task_send(XrtSingleScheduler *scheduler, XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *message, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, sender, element, message, true, NULL, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_recv(XrtSingleScheduler *scheduler, XrtManagedHeader *receiver,
    const XrtValuePlan *element, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, receiver, element, NULL, false, NULL, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_send_timeout(XrtSingleScheduler *scheduler, XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *message, int64_t ms, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, sender, element, message, true, &ms, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_recv_timeout(XrtSingleScheduler *scheduler, XrtManagedHeader *receiver,
    const XrtValuePlan *element, int64_t ms, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, receiver, element, NULL, false, &ms, empty);
}
XR_FUNC void xrt_channel_task_wait_drop(XrtChannelTaskWait *wait) {
    if (!wait) return;
    XrtChannelWait *operation = wait->operation;
    *wait = (XrtChannelTaskWait){0};
    xrt_channel_wait_drop(operation);
}


XR_FUNC XrtManagedStatus xrt_channel_select_poll_until(XrtChannelSelection *selection,
    XrtChannelDeadline *deadline, uint64_t entropy, XrtChannelWinner *winner) {
    if (!deadline) return XRT_MANAGED_ARGUMENT;
    xrt_single_timer_refresh(deadline->scheduler, &deadline->timer);
    XrtManagedStatus status = xrt_channel_select_deadline(selection, entropy, deadline->state, winner);
    if (status == XRT_MANAGED_OK && winner->choice != XRT_CHANNEL_PENDING && winner->choice != XRT_CHANNEL_REROLL)
        xrt_single_timer_cancel(&deadline->timer, deadline->generation);
    return status;
}
XR_FUNC XrtManagedStatus xrt_channel_task_watch_until(XrtSingleScheduler *scheduler,
    XrtChannelSelection *selection, XrtChannelDeadline *deadline, XrtChannelTaskWatch *empty) {
    if (!scheduler || !empty || empty->registration || empty->ready) return XRT_MANAGED_ARGUMENT;
    ChannelPromise *promise = NULL;
    XrtManagedStatus status = promise_new(scheduler, &promise);
    if (status != XRT_MANAGED_OK) return status;
    if (deadline) {
        if (deadline->scheduler != scheduler || deadline->subscriber || deadline->references == UINT_MAX) {
            promise_drop(promise);
            return XRT_MANAGED_ARGUMENT;
        }
        xrt_single_timer_refresh(scheduler, &deadline->timer);
        ++deadline->references;
        deadline->subscriber = promise;
        promise->deadline = deadline;
    }
    XrtChannelSelectWatch *watch = NULL;
    status = xrt_channel_select_watch_after(selection, promise_wake(promise),
        deadline && deadline->state != XRT_CHANNEL_DEADLINE_WAITING, &watch);
    promise->watch = watch;
    if (status == XRT_MANAGED_OK) {
        xrt_single_on_wait_cancel(scheduler,promise->id,promise_cancel_wait,promise);
        *empty = (XrtChannelTaskWatch){watch, promise->id};
    }
    promise_drop(promise);
    return status;
}
XR_FUNC XrtManagedStatus xrt_channel_task_watch(XrtSingleScheduler *scheduler, XrtChannelSelection *selection,
    XrtChannelTaskWatch *empty) {
    return xrt_channel_task_watch_until(scheduler, selection, NULL, empty);
}
XR_FUNC void xrt_channel_task_watch_drop(XrtChannelTaskWatch *watch) {
    if (!watch) return;
    XrtChannelSelectWatch *registration = watch->registration;
    *watch = (XrtChannelTaskWatch){0};
    xrt_channel_select_watch_drop(registration);
}

typedef struct ChannelWorkerArguments {
    XrtTaskEndpointI64Args arguments;
    XrtBillingOwner *billing;
} ChannelWorkerArguments;

static void drop_channel_worker_arguments(void *context) {
    ChannelWorkerArguments *box = context;
    xrt_managed_drop(box->arguments.endpoint);
    xrt_managed_metadata_free(box->billing, box, sizeof(*box));
}

XRAY_API XrtTaskId xrt_native_task_spawn_endpoint_i64(XrtNativeTaskOwnedStart worker,
    const XrtTaskEndpointI64Args *borrowed, uint32_t source) {
    if (!worker || !borrowed || (!xrt_channel_endpoint_matches(borrowed->endpoint, XRT_VALUE_RECEIVER_I64) &&
        !xrt_channel_endpoint_matches(borrowed->endpoint, XRT_VALUE_SENDER_I64)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    void *storage = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(ChannelWorkerArguments), &storage);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (!xrt_managed_retain(borrowed->endpoint)) {
        xrt_managed_metadata_free(scheduler->billing, storage, sizeof(ChannelWorkerArguments));
        xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, source);
    }
    ChannelWorkerArguments *box = storage;
    *box = (ChannelWorkerArguments){.arguments=*borrowed, .billing=scheduler->billing};
    return xrt_native_task_spawn_owned(worker, box, drop_channel_worker_arguments, source);
}

typedef struct ChannelTaskArguments {
    XrtBillingOwner *billing;
    size_t bytes;
    _Alignas(XrtTaskArgument) uint32_t initialized;
} ChannelTaskArguments;

static void drop_task_arguments(void *context) {
    XrtTaskArgument *values = context;
    ChannelTaskArguments *owner = (ChannelTaskArguments *)values - 1;
    for (uint32_t i = 0; i < owner->initialized; ++i)
        if (values[i].kind != XRT_TASK_ARGUMENT_I64) xrt_managed_drop(values[i].as.endpoint);
    xrt_managed_metadata_free(owner->billing,owner,owner->bytes);
}

XRAY_API XrtTaskId xrt_native_task_spawn_arguments(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *borrowed, uint32_t count, uint32_t source) {
    if (!worker || !count || !borrowed) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    if (sizeof(XrtTaskArgument) > (SIZE_MAX - sizeof(ChannelTaskArguments)) / count)
        xrt_native_managed_failure(XRT_MANAGED_OVERFLOW,source);
    XrtSingleScheduler *s = xrt_execution_tasks();
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values,&s->billing);
    size_t bytes = sizeof(ChannelTaskArguments) + count * sizeof(XrtTaskArgument);
    void *memory = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing,bytes,&memory);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    ChannelTaskArguments *owner = memory;
    *owner = (ChannelTaskArguments){.billing=s->billing,.bytes=bytes};
    XrtTaskArgument *values = (XrtTaskArgument *)(owner + 1);
    for (uint32_t i = 0; i < count; ++i) {
        XrtTaskArgument value = borrowed[i];
        if (value.kind != XRT_TASK_ARGUMENT_I64) {
            if ((value.kind != XRT_TASK_ARGUMENT_SENDER_I64 && value.kind != XRT_TASK_ARGUMENT_RECEIVER_I64) ||
                !xrt_channel_endpoint_matches(value.as.endpoint,
                    value.kind == XRT_TASK_ARGUMENT_SENDER_I64 ? XRT_VALUE_SENDER_I64 : XRT_VALUE_RECEIVER_I64))
                status = XRT_MANAGED_ARGUMENT;
            else if (!xrt_managed_retain(value.as.endpoint)) status = XRT_MANAGED_REFCOUNT;
            if (status != XRT_MANAGED_OK) {
                drop_task_arguments(values);
                xrt_native_managed_failure(status,source);
            }
        }
        values[owner->initialized++] = value;
    }
    return xrt_native_task_spawn_owned(worker,values,drop_task_arguments,source);
}

/* Generated C and the register VM use exactly the same terminal semantics.
 * A send on a closed transmitter panics. Loss of the receiving side cancels
 * the task, including when the sender was already parked. */
static XrtChannelI64Result channel_i64_result(bool sending, XrtChannelResult outcome,
    int64_t value, uint32_t source) {
    switch (outcome) {
    case XRT_CHANNEL_SENT:
        if (sending) return (XrtChannelI64Result){0};
        break;
    case XRT_CHANNEL_VALUE:
        if (!sending) return (XrtChannelI64Result){.value=value};
        break;
    case XRT_CHANNEL_CLOSED:
        if (sending) xrt_typed_panic(XR_ERR_CORO_CHANNEL_CLOSED, source);
        return (XrtChannelI64Result){.tag=3};
    case XRT_CHANNEL_NO_RECEIVERS:
    case XRT_CHANNEL_CANCELLED:
        xrt_value_failure(XR_XIR_VALUE_CANCELLED, source);
    default: break;
    }
    xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
}

static XrtChannelI64Result channel_i64_begin(XrtManagedHeader *endpoint, bool sending,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    if (!empty || empty->operation || empty->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtValuePlan *plan = NULL;
    XrtChannelResult outcome;
    XrtManagedStatus status = xrt_channel_i64_try(endpoint, sending, &value, &plan, &outcome);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (outcome != XRT_CHANNEL_FULL && outcome != XRT_CHANNEL_EMPTY)
        return channel_i64_result(sending, outcome, value, source);
    /* The registration retries under the queue lock before parking. It owns
     * the endpoint and the copied send payload for the entire suspension. */
    status = channel_task_park(xrt_execution_tasks(), endpoint, plan, sending ? &value : NULL, sending, empty);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return (XrtChannelI64Result){0};
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin(XrtManagedHeader *sender,
    int64_t value, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_begin(sender, true, value, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin(XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_begin(receiver, false, 0, empty, source);
}
XRAY_API void xrt_native_channel_i64_wait_drop(XrtChannelI64Wait *wait) {
    if (!wait) return;
    XrtChannelWait *operation = wait->operation;
    *wait = (XrtChannelI64Wait){0};
    xrt_channel_wait_drop(operation);
}
static XrtChannelI64Result channel_i64_finish(XrtChannelI64Wait *wait, bool timed, uint32_t source) {
    if (!wait || !wait->operation || !wait->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    int64_t value = 0;
    bool sending = false, ready = false;
    XrtChannelResult outcome;
    XrtManagedStatus status = xrt_channel_wait_take_i64(wait->operation, &value, &ready, &sending, &outcome);
    xrt_native_channel_i64_wait_drop(wait);
    if (status != XRT_MANAGED_OK || !ready)
        xrt_native_managed_failure(status != XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT, source);
    if (timed) {
        if (outcome == XRT_CHANNEL_TIMED_OUT) return (XrtChannelI64Result){.tag=2};
        if (outcome == XRT_CHANNEL_CLOSED || outcome == XRT_CHANNEL_NO_RECEIVERS) return (XrtChannelI64Result){.tag=3};
        if (outcome == XRT_CHANNEL_BAD_CLOCK) xrt_execution_timer_clock_failure(source);
    }
    return channel_i64_result(sending, outcome, value, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return channel_i64_finish(wait, false, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_timed_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return channel_i64_finish(wait, true, source);
}
static XrtChannelI64Result channel_i64_timeout_begin(XrtManagedHeader *endpoint, bool sending, int64_t value,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    if (!empty || empty->ready || empty->operation) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) xrt_typed_panic(XR_ERR_OVERFLOW, source);
    if (!ms) {
        uint32_t tag = sending ? xrt_native_channel_i64_try_send(endpoint, value, source) :
            xrt_native_channel_i64_try_recv(endpoint, &value, source);
        return (XrtChannelI64Result){.tag=tag == 1 ? 2u : tag, .value=(!sending && !tag) ? value : 0};
    }
    const XrtValuePlan *plan = xrt_channel_endpoint_i64_plan(endpoint,
        sending ? XRT_VALUE_SENDER_I64 : XRT_VALUE_RECEIVER_I64);
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    XrtChannelTaskWait wait = {0};
    XrtManagedStatus status = sending ? xrt_channel_task_send_timeout(scheduler, endpoint, plan, &value, ms, &wait) :
        xrt_channel_task_recv_timeout(scheduler, endpoint, plan, ms, &wait);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    *empty = (XrtChannelI64Wait){wait.operation, wait.ready};
    bool ready = false;
    XrtTaskResult dependency;
    status = xrt_single_poll(scheduler, wait.ready, &ready, &dependency);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_wait_drop(empty);
        xrt_native_managed_failure(status, source);
    }
    return ready ? channel_i64_finish(empty, true, source) : (XrtChannelI64Result){0};
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_timeout_begin(XrtManagedHeader *endpoint, int64_t value,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_timeout_begin(endpoint, true, value, ms, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_timeout_begin(XrtManagedHeader *endpoint,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_timeout_begin(endpoint, false, 0, ms, empty, source);
}

XRAY_API void *xrt_native_channel_i64_spill(size_t size, XrtChannelI64Wait *wait, uint32_t source) {
    if (!wait || !wait->operation || !wait->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    void *frame = NULL;
    XrtManagedStatus status = xrt_single_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_wait_drop(wait);
        xrt_native_managed_failure(status, source);
    }
    return frame;
}

#include "xnative_channel_i64_select.inc.c"

typedef struct ScopeChannelCall {
    XrtManagedHeader *endpoint;
    XrtChannelI64Wait *wait;
    XrtTaskResult dependency;
    int64_t value;
    uint32_t source;
} ScopeChannelCall;

static void scope_channel_send(void *context) {
    ScopeChannelCall *call = context;
    xrt_native_task_checkpoint(call->source);
    (void)xrt_native_channel_i64_send_begin(call->endpoint, call->value, call->wait, call->source);
}
static void scope_channel_resume(void *context) {
    ScopeChannelCall *call = context;
    xrt_native_task_check_result(call->dependency, call->source);
    (void)xrt_native_channel_i64_finish(call->wait, call->source);
}
static void scope_channel_close(void *context) {
    ScopeChannelCall *call = context;
    xrt_native_channel_close(call->endpoint, call->source);
}
XRAY_API bool xrt_native_scope_send(XrtTaskScope *scope, XrtManagedHeader *tx, int64_t value,
    XrtChannelI64Wait *wait, uint32_t source) {
    ScopeChannelCall call = {.endpoint=tx, .wait=wait, .value=value, .source=source};
    if (xrt_native_scope_guard(scope, scope_channel_send, &call)) return true;
    xrt_native_channel_i64_wait_drop(wait);
    return false;
}
XRAY_API bool xrt_native_scope_send_resume(XrtTaskScope *scope, XrtChannelI64Wait *wait,
    XrtTaskResult dependency, uint32_t source) {
    ScopeChannelCall call = {.wait=wait, .dependency=dependency, .source=source};
    if (xrt_native_scope_guard(scope, scope_channel_resume, &call)) return true;
    xrt_native_channel_i64_wait_drop(wait);
    return false;
}
XRAY_API bool xrt_native_scope_close(XrtTaskScope *scope, XrtManagedHeader *endpoint, uint32_t source) {
    ScopeChannelCall call = {.endpoint=endpoint, .source=source};
    return xrt_native_scope_guard(scope, scope_channel_close, &call);
}

typedef struct ScopeArgumentSubmission {
    XrtNativeTaskOwnedStart worker;
    const XrtTaskArgument *arguments;
    uint32_t count, source;
    XrtTaskId child;
} ScopeArgumentSubmission;

XRAY_API void xrt_native_task_drop_managed_argument(void *context) { xrt_managed_drop(context); }
static void scope_spawn_endpoint(void *context) {
    ScopeArgumentSubmission *call = context;
    XrtManagedHeader *endpoint = call->arguments->as.endpoint;
    if (!xrt_managed_retain(endpoint)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT,call->source);
    call->child = xrt_native_task_spawn_owned(call->worker,endpoint,xrt_native_task_drop_managed_argument,call->source);
}
XRAY_API XrtTaskId xrt_native_scope_submit_endpoint(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    XrtManagedHeader *endpoint, uint32_t source) {
    XrtTaskArgument arg = {.as.endpoint=endpoint};
    ScopeArgumentSubmission call = {worker,&arg,1,source,0};
    if (!xrt_native_scope_guard(scope,scope_spawn_endpoint,&call)) return 0;
    xrt_native_scope_member(scope,call.child,source);
    return call.child;
}

static void scope_spawn_arguments(void *context) {
    ScopeArgumentSubmission *call = context;
    call->child = xrt_native_task_spawn_arguments(call->worker,call->arguments,call->count,call->source);
}

XRAY_API XrtTaskId xrt_native_scope_submit_arguments(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source) {
    ScopeArgumentSubmission call = {worker,arguments,count,source,0};
    if (!xrt_native_scope_guard(scope,scope_spawn_arguments,&call)) return 0;
    xrt_native_scope_member(scope,call.child,source);
    return call.child;
}
