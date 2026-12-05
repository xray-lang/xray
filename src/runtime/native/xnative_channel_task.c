/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_channel_task.h"
#include "xnative_task_record.h"
#include "xnative_backing_types.h"
#include "base/xchecks.h"
#include "os/os_random.h"
#include "xray_native_channel.h"
#include "xray_native_values.h"
#include "xnative_execution.h"
#include "shared/xerror_codes.h"
#include <limits.h>

typedef struct ChannelPromise ChannelPromise;
struct XrtChannelDeadline {
    XrtScheduler *scheduler;
    XrtTimerEntry timer;
    uint64_t generation;
    unsigned references;
    XrtChannelDeadlineState state;
    ChannelPromise *subscriber;
};
struct ChannelPromise {
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    XrtTaskHandle id;
    unsigned references;
    XrtChannelDeadline *deadline;
    XrtChannelWait *operation;
    XrtChannelSelectWatch *watch;
    bool timed_operation;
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
/* Deadlines and promises are scheduler records: each entry point takes the
 * scheduler lock, and a channel wake reaches them only after the queue lock
 * is released. */
static XrtManagedStatus deadline_new_locked(XrtScheduler *, int64_t, XrtChannelDeadline **);
XR_FUNC XrtManagedStatus xrt_channel_deadline_new(XrtScheduler *scheduler, int64_t ms,
    XrtChannelDeadline **empty) {
    if (!scheduler || scheduler->disposing || !scheduler->values || !empty || *empty)
        return XRT_MANAGED_ARGUMENT;
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) return XRT_MANAGED_BOUNDS;
    xrt_sched_lock(scheduler);
    XrtManagedStatus status = deadline_new_locked(scheduler,ms,empty);
    xrt_sched_unlock(scheduler);
    return status;
}
static XrtManagedStatus deadline_new_locked(XrtScheduler *scheduler, int64_t ms,
    XrtChannelDeadline **empty) {
    XrtManagedStatus status = scheduler->billing ? XRT_MANAGED_OK :
        xrt_native_values_prepare(scheduler->values, &scheduler->billing);
    void *storage = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_metadata_allocate(scheduler->billing, sizeof(XrtChannelDeadline), &storage);
    if (status != XRT_MANAGED_OK) return status;
    XrtChannelDeadline *deadline = storage;
    *deadline = (XrtChannelDeadline){.scheduler=scheduler, .references=1, .state=XRT_CHANNEL_DEADLINE_WAITING};
    status = xrt_sched_timer_arm(scheduler, &deadline->timer, ms, deadline_notify, deadline, &deadline->generation);
    if (status == XRT_MANAGED_OK) *empty = deadline;
    else xrt_channel_deadline_drop(deadline);
    return status;
}
XR_FUNC void xrt_channel_deadline_drop(XrtChannelDeadline *deadline) {
    if (!deadline) return;
    XrtScheduler *s = deadline->scheduler;
    xrt_sched_lock(s);
    if (!--deadline->references) {
        xrt_sched_timer_cancel(&deadline->timer, deadline->generation);
        xrt_managed_metadata_free(s->billing, deadline, sizeof(*deadline));
    }
    xrt_sched_unlock(s);
}

static bool promise_retain(void *context) {
    ChannelPromise *promise = context;
    XrtScheduler *s = promise->scheduler;
    xrt_sched_lock(s);
    bool retained = promise->references != UINT_MAX;
    if (retained) ++promise->references;
    xrt_sched_unlock(s);
    return retained;
}
static void promise_drop_locked(ChannelPromise *promise);
static void promise_drop(void *context) {
    ChannelPromise *promise = context;
    XrtScheduler *s = promise->scheduler;
    xrt_sched_lock(s);
    promise_drop_locked(promise);
    xrt_sched_unlock(s);
}
static void promise_drop_locked(ChannelPromise *promise) {
    if (--promise->references) return;
    if (promise->deadline) {
        if (promise->deadline->subscriber == promise) promise->deadline->subscriber = NULL;
        xrt_channel_deadline_drop(promise->deadline);
    }
    if (!promise->scheduler->disposing) {
        xrt_sched_close_wait(promise->scheduler,promise->id);
        XrtManagedStatus status = xrt_sched_release(promise->scheduler, promise->id);
        XR_CHECK(status == XRT_MANAGED_OK, "channel registration owns its promise");
    }
    if (promise->scheduler->disposing) xrt_managed_metadata_free(promise->billing, promise, sizeof(*promise));
    else xrt_metadata_spare_return(promise->billing, &promise->scheduler->channel_promise, promise, sizeof(*promise));
}
static void promise_ready_locked(ChannelPromise *promise);
static void promise_ready(void *context) {
    ChannelPromise *promise = context;
    XrtScheduler *s = promise->scheduler;
    xrt_sched_lock(s);
    promise_ready_locked(promise);
    xrt_sched_unlock(s);
}
static void promise_ready_locked(ChannelPromise *promise) {
    if (promise->deadline) {
        promise->deadline->subscriber = NULL;
        if (promise->timed_operation)
            xrt_sched_timer_cancel(&promise->deadline->timer, promise->deadline->generation);
    }
    if (promise->scheduler->disposing) return;
    XrtManagedStatus status = xrt_sched_resolve(promise->scheduler, promise->id, (XrtTaskResult){0});
    XR_CHECK(status == XRT_MANAGED_OK, "a channel operation resolves its promise exactly once");
}
static XrtManagedStatus promise_new(XrtScheduler *scheduler, ChannelPromise **output) {
    XrtTaskHandle ready = 0;
    XrtManagedStatus status = xrt_sched_promise(scheduler, &ready);
    if (status != XRT_MANAGED_OK) return status;
    void *storage = NULL;
    status = xrt_metadata_spare_acquire(scheduler->billing, &scheduler->channel_promise, sizeof(ChannelPromise), &storage);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_sched_release(scheduler, ready);
        return status;
    }
    ChannelPromise *promise = storage;
    *promise = (ChannelPromise){.scheduler=scheduler, .billing=scheduler->billing, .id=ready, .references=1};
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
static XrtManagedStatus channel_task_wait_locked(XrtScheduler *, XrtManagedHeader *,
    const XrtValuePlan *, const void *, bool, const int64_t *, XrtChannelTaskWait *);
static XrtManagedStatus channel_task_wait(XrtScheduler *scheduler, XrtManagedHeader *endpoint,
    const XrtValuePlan *element, const void *message, bool send, const int64_t *ms, XrtChannelTaskWait *empty) {
    if (!scheduler || !empty || empty->operation || empty->ready) return XRT_MANAGED_ARGUMENT;
    xrt_sched_lock(scheduler);
    XrtManagedStatus status = channel_task_wait_locked(scheduler,endpoint,element,message,send,ms,empty);
    xrt_sched_unlock(scheduler);
    return status;
}
static XrtManagedStatus channel_task_wait_locked(XrtScheduler *scheduler, XrtManagedHeader *endpoint,
    const XrtValuePlan *element, const void *message, bool send, const int64_t *ms, XrtChannelTaskWait *empty) {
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
        xrt_sched_on_wait_cancel(scheduler,promise->id,promise_cancel_wait,promise);
        *empty = (XrtChannelTaskWait){operation, promise->id};
    }
    promise_drop(promise);
    return status;
}
XR_FUNC XrtManagedStatus xrt_channel_task_send(XrtScheduler *scheduler, XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *message, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, sender, element, message, true, NULL, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_recv(XrtScheduler *scheduler, XrtManagedHeader *receiver,
    const XrtValuePlan *element, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, receiver, element, NULL, false, NULL, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_send_timeout(XrtScheduler *scheduler, XrtManagedHeader *sender,
    const XrtValuePlan *element, const void *message, int64_t ms, XrtChannelTaskWait *empty) {
    return channel_task_wait(scheduler, sender, element, message, true, &ms, empty);
}
XR_FUNC XrtManagedStatus xrt_channel_task_recv_timeout(XrtScheduler *scheduler, XrtManagedHeader *receiver,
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
    XrtScheduler *s = deadline->scheduler;
    xrt_sched_lock(s);
    xrt_sched_timer_refresh(s, &deadline->timer);
    XrtManagedStatus status = xrt_channel_select_deadline(selection, entropy, deadline->state, winner);
    if (status == XRT_MANAGED_OK && winner->choice != XRT_CHANNEL_PENDING && winner->choice != XRT_CHANNEL_REROLL)
        xrt_sched_timer_cancel(&deadline->timer, deadline->generation);
    xrt_sched_unlock(s);
    return status;
}
static XrtManagedStatus task_watch_locked(XrtScheduler *, XrtChannelSelection *, XrtChannelDeadline *,
    XrtChannelTaskWatch *);
XR_FUNC XrtManagedStatus xrt_channel_task_watch_until(XrtScheduler *scheduler,
    XrtChannelSelection *selection, XrtChannelDeadline *deadline, XrtChannelTaskWatch *empty) {
    if (!scheduler || !empty || empty->registration || empty->ready) return XRT_MANAGED_ARGUMENT;
    xrt_sched_lock(scheduler);
    XrtManagedStatus status = task_watch_locked(scheduler,selection,deadline,empty);
    xrt_sched_unlock(scheduler);
    return status;
}
static XrtManagedStatus task_watch_locked(XrtScheduler *scheduler,
    XrtChannelSelection *selection, XrtChannelDeadline *deadline, XrtChannelTaskWatch *empty) {
    ChannelPromise *promise = NULL;
    XrtManagedStatus status = promise_new(scheduler, &promise);
    if (status != XRT_MANAGED_OK) return status;
    if (deadline) {
        if (deadline->scheduler != scheduler || deadline->subscriber || deadline->references == UINT_MAX) {
            promise_drop(promise);
            return XRT_MANAGED_ARGUMENT;
        }
        xrt_sched_timer_refresh(scheduler, &deadline->timer);
        ++deadline->references;
        deadline->subscriber = promise;
        promise->deadline = deadline;
    }
    XrtChannelSelectWatch *watch = NULL;
    status = xrt_channel_select_watch_after(selection, promise_wake(promise),
        deadline && deadline->state != XRT_CHANNEL_DEADLINE_WAITING, &watch);
    promise->watch = watch;
    if (status == XRT_MANAGED_OK) {
        xrt_sched_on_wait_cancel(scheduler,promise->id,promise_cancel_wait,promise);
        *empty = (XrtChannelTaskWatch){watch, promise->id};
    }
    promise_drop(promise);
    return status;
}
XR_FUNC XrtManagedStatus xrt_channel_task_watch(XrtScheduler *scheduler, XrtChannelSelection *selection,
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

XRAY_API XrtTaskHandle xrt_native_task_spawn_endpoint_i64(XrtNativeTaskOwnedStart worker,
    const XrtTaskEndpointI64Args *borrowed, uint32_t source) {
    if (!worker || !borrowed || (!xrt_channel_endpoint_matches(borrowed->endpoint, XRT_VALUE_RECEIVER_I64) &&
        !xrt_channel_endpoint_matches(borrowed->endpoint, XRT_VALUE_SENDER_I64)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtScheduler *scheduler = xrt_execution_tasks();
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
    if (scheduler->requested_workers > 1) {
        status = xrt_managed_publish(scheduler->billing, box->arguments.endpoint);
        if (status != XRT_MANAGED_OK) {
            drop_channel_worker_arguments(box);
            xrt_native_managed_failure(status, source);
        }
    }
    return xrt_native_task_spawn_owned(worker, box, drop_channel_worker_arguments, source,NULL,0);
}

typedef struct ChannelTaskArguments {
    XrtBillingOwner *billing;
    size_t bytes;
    _Alignas(XrtTaskArgument) uint32_t initialized;
    bool atomic;
} ChannelTaskArguments;
typedef struct AtomicTaskArguments {
    XrtNativeTaskOwnedStart entry;
    XrtSourceMap map;
    XrtExecutionFailure failure;
} AtomicTaskArguments;
_Static_assert(_Alignof(XrtTaskArgument) >= _Alignof(AtomicTaskArguments),
    "atomic execution state follows its aligned argument array");

typedef struct AtomicTaskCall {
    XrtNativeTaskOwnedStart entry;
    XrtTaskArgument *arguments;
    XrtValueRoot values;
    XrtTaskStep step;
} AtomicTaskCall;
static void run_atomic_task(void *context) {
    AtomicTaskCall *call = context;
    call->step = call->entry(call->arguments);
}
static XrtTaskStep enter_atomic_task(void *context) {
    XrtTaskArgument *values = context;
    ChannelTaskArguments *owner = (ChannelTaskArguments *)values - 1;
    AtomicTaskArguments *atomic = (AtomicTaskArguments *)(values + owner->initialized);
    AtomicTaskCall call = {.entry=atomic->entry,.arguments=values};
    if (xrt_execution_atomic_step(&call.values,owner->billing,&atomic->map,run_atomic_task,&call,&atomic->failure))
        return call.step;
    return (XrtTaskStep){.result=xrt_task_failure_result(&atomic->failure)};
}

XR_FUNC void xrt_atomic_task_publish_arguments(void *context) {
    XrtTaskArgument *values = context;
    const ChannelTaskArguments *owner = (const ChannelTaskArguments *)values - 1;
    XR_CHECK(owner->atomic,"only retained atomic arguments are published for another runner");
    for (uint32_t i = 0; i < owner->initialized; ++i)
        if (values[i].kind == XRT_TASK_ARGUMENT_ATOMIC_I64) xrt_native_atomic_i64_publish(values[i].as.managed);
}

static void drop_task_arguments(void *context) {
    XrtTaskArgument *values = context;
    ChannelTaskArguments *owner = (ChannelTaskArguments *)values - 1;
    if (owner->atomic) {
        AtomicTaskArguments *atomic = (AtomicTaskArguments *)(values + owner->initialized);
        xrt_execution_failure_drop(&atomic->failure);
    }
    for (uint32_t i = 0; i < owner->initialized; ++i)
        if (values[i].kind != XRT_TASK_ARGUMENT_I64) xrt_managed_drop(values[i].as.managed);
    xrt_managed_metadata_free(owner->billing,owner,owner->bytes);
}

static bool task_managed_argument_matches(XrtTaskArgument value) {
    switch (value.kind) {
    case XRT_TASK_ARGUMENT_SENDER_I64: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_SENDER_I64);
    case XRT_TASK_ARGUMENT_RECEIVER_I64: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_RECEIVER_I64);
    case XRT_TASK_ARGUMENT_SENDER_STRING: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_SENDER_STRING);
    case XRT_TASK_ARGUMENT_RECEIVER_STRING: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_RECEIVER_STRING);
    case XRT_TASK_ARGUMENT_TASK_LOCAL_KEY: return xrt_class_task_key_backing(value.as.managed);
    case XRT_TASK_ARGUMENT_STRING: return xrt_backing_string_matches(value.as.managed);
    case XRT_TASK_ARGUMENT_ATOMIC_I64: return xrt_native_atomic_matches(value.as.managed, XRT_VALUE_ATOMIC_I64);
    default: return false;
    }
}
typedef enum ArgumentTaskRoute { ARGUMENT_WORKER, ARGUMENT_MAIN, ARGUMENT_ATOMIC } ArgumentTaskRoute;
static XrtTaskHandle spawn_arguments(XrtNativeTaskOwnedStart worker, const XrtTaskArgument *borrowed,
    uint32_t count, uint32_t source, const char *name, uint32_t name_length, ArgumentTaskRoute route,
    XrtTaskScope *scope) {
    if (!worker || !count || !borrowed) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    size_t overhead = sizeof(ChannelTaskArguments) + (route == ARGUMENT_ATOMIC ? sizeof(AtomicTaskArguments) : 0);
    if (sizeof(XrtTaskArgument) > (SIZE_MAX - overhead) / count)
        xrt_native_managed_failure(XRT_MANAGED_OVERFLOW,source);
    if (route == ARGUMENT_ATOMIC) {
        bool atomic = false;
        for (uint32_t i = 0; i < count; ++i) {
            XrtTaskArgumentKind kind = borrowed[i].kind;
            if (kind == XRT_TASK_ARGUMENT_ATOMIC_I64) atomic = true;
            else if (kind != XRT_TASK_ARGUMENT_I64) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
        }
        if (!atomic) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    }
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values,&s->billing);
    size_t bytes = overhead + count * sizeof(XrtTaskArgument);
    void *memory = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing,bytes,&memory);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    ChannelTaskArguments *owner = memory;
    *owner = (ChannelTaskArguments){.billing=s->billing,.bytes=bytes};
    XrtTaskArgument *values = (XrtTaskArgument *)(owner + 1);
    for (uint32_t i = 0; i < count; ++i) {
        XrtTaskArgument value = borrowed[i];
        if (value.kind != XRT_TASK_ARGUMENT_I64) {
            if (!task_managed_argument_matches(value)) status = XRT_MANAGED_ARGUMENT;
            else if (!xrt_managed_retain(value.as.managed)) status = XRT_MANAGED_REFCOUNT;
            if (status != XRT_MANAGED_OK) {
                drop_task_arguments(values);
                xrt_native_managed_failure(status,source);
            }
        }
        values[owner->initialized++] = value;
    }
    if (route == ARGUMENT_ATOMIC) {
        AtomicTaskArguments *atomic = (AtomicTaskArguments *)(values + count);
        XrtExecutionLoan loan = xrt_execution_loan_capture();
        *atomic = (AtomicTaskArguments){.entry=worker,.map=loan.map};
        owner->atomic = true;
        /* Another runner may start the step at once; the atomics it shares
         * with this one leave the local band before it can. */
        if (s->requested_workers > 1) xrt_atomic_task_publish_arguments(values);
        XrtTaskHandle task = 0;
        status = xrt_sched_spawn_atomic_owned(s,enter_atomic_task,values,drop_task_arguments,source,name,name_length,
            &task);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
        return task;
    }
    if (s->requested_workers > 1) {
        XrtManagedPublication publication = {.billing=s->billing};
        for (uint32_t i = 0; i < count; ++i)
            if (values[i].kind != XRT_TASK_ARGUMENT_I64)
                (void)xrt_managed_publication_add(&publication, values[i].as.managed);
        status = xrt_managed_publication_commit(&publication);
        if (status != XRT_MANAGED_OK) {
            drop_task_arguments(values);
            xrt_native_managed_failure(status, source);
        }
    }
    XrtTaskHandle task = 0;
    status = route == ARGUMENT_MAIN ?
        xrt_sched_spawn_main_owned(s,worker,values,drop_task_arguments,0,source,name,name_length,scope,&task) :
        xrt_sched_spawn_owned(s,worker,values,drop_task_arguments,0,source,name,name_length,scope,&task);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    return task;
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_arguments(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments(worker,arguments,count,source,name,name_length,ARGUMENT_WORKER,NULL);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_atomic_arguments(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments(worker,arguments,count,source,name,name_length,ARGUMENT_ATOMIC,NULL);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_arguments(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments(worker,arguments,count,source,name,name_length,ARGUMENT_MAIN,NULL);
}

XRAY_API void xrt_native_channel_i64_wait_drop(XrtChannelI64Wait *wait) {
    if (!wait) return;
    XrtChannelWait *operation = wait->operation;
    *wait = (XrtChannelI64Wait){0};
    xrt_channel_wait_drop(operation);
}
static XrtChannelStringResult channel_string_finish(XrtChannelI64Wait *wait, bool timed, uint32_t source) {
    if (!wait || !wait->operation || !wait->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtChannelStringResult answer = {0};
    bool ready = false, sending = false;
    XrtChannelResult outcome;
    XrtManagedStatus status = xrt_channel_wait_take_string(wait->operation, &answer.value, &ready, &sending, &outcome);
    xrt_native_channel_i64_wait_drop(wait);
    if (status != XRT_MANAGED_OK || !ready)
        xrt_native_managed_failure(status != XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT, source);
    if (timed && outcome == XRT_CHANNEL_TIMED_OUT) answer.tag = 2;
    else if (timed && (outcome == XRT_CHANNEL_CLOSED || outcome == XRT_CHANNEL_NO_RECEIVERS)) answer.tag = 3;
    else if (timed && outcome == XRT_CHANNEL_BAD_CLOCK) xrt_execution_timer_clock_failure(source);
    else answer.tag = (uint32_t)xrt_channel_i64_outcome(sending, outcome, 0, source).tag;
    return answer;
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return channel_string_finish(wait, false, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_timed_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return channel_string_finish(wait, true, source);
}
static XrtChannelStringResult channel_string_begin(XrtScheduler *scheduler, XrtManagedHeader *endpoint,
    bool sending, XrtManagedHeader *value, const int64_t *ms, XrtChannelI64Wait *empty, uint32_t source) {
    if (!scheduler || !empty || empty->operation || empty->ready || (sending && !xrt_backing_string_matches(value)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    const XrtValuePlan *plan = xrt_channel_endpoint_string_plan(endpoint,
        sending ? XRT_VALUE_SENDER_STRING : XRT_VALUE_RECEIVER_STRING);
    if (!plan) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (ms && (*ms < 0 || *ms > XRT_TIMER_MAX_DELAY_MS)) xrt_typed_panic(XR_ERR_OVERFLOW, source);
    if (ms) {
        /* An operation that completes now needs no deadline, promise or
         * wait record. */
        XrtChannelStringResult answer = {0};
        answer.tag = sending ? xrt_native_channel_string_try_send(endpoint, value, source) :
            xrt_native_channel_string_try_recv(endpoint, &answer.value, source);
        if (answer.tag != 1) return answer;
        if (!*ms) {
            answer.tag = 2;
            return answer;
        }
    }
    if (!ms) {
        if (!scheduler->values || scheduler->disposing)
            xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
        if (scheduler->fault != XRT_MANAGED_OK)
            xrt_native_managed_failure(scheduler->fault, source);
        XrtChannelStringResult answer = {0};
        XrtChannelResult outcome;
        XrtManagedStatus status = sending ? xrt_channel_try_send_string(endpoint, value, &outcome) :
            xrt_channel_try_recv(endpoint, plan, &answer.value, &outcome);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
        if (outcome != XRT_CHANNEL_FULL && outcome != XRT_CHANNEL_EMPTY) {
            answer.tag = (uint32_t)xrt_channel_i64_outcome(sending, outcome, 0, source).tag;
            return answer;
        }
        /* Registration retries under the queue lock before it can park. */
    }
    XrtChannelTaskWait wait = {0};
    XrtManagedStatus status = channel_task_wait(scheduler, endpoint, plan, sending ? &value : NULL, sending, ms, &wait);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    *empty = (XrtChannelI64Wait){.operation=wait.operation, .ready=wait.ready,
        .masked=xrt_sched_cancel_masked(scheduler)};
    bool ready = false;
    XrtTaskResult dependency;
    status = xrt_sched_poll(scheduler, wait.ready, &ready, &dependency);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_wait_drop(empty);
        xrt_native_managed_failure(status, source);
    }
    return ready ? channel_string_finish(empty, ms != NULL, source) : (XrtChannelStringResult){0};
}
XR_FUNC XrtChannelStringResult xrt_channel_string_begin(XrtScheduler *scheduler, XrtManagedHeader *endpoint,
    bool sending, XrtManagedHeader *value, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_string_begin(scheduler, endpoint, sending, value, NULL, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_timeout_begin(XrtManagedHeader *endpoint,
    XrtManagedHeader *value, int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_string_begin(xrt_execution_tasks(), endpoint, true, value, &ms, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_timeout_begin(XrtManagedHeader *endpoint,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_string_begin(xrt_execution_tasks(), endpoint, false, NULL, &ms, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_begin(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtManagedHeader *value, XrtChannelI64Wait *empty, uint32_t source) {
    xrt_native_task_checkpoint(source);
    return xrt_channel_string_begin(scheduler, endpoint, true, value, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_begin(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtChannelI64Wait *empty, uint32_t source) {
    xrt_native_task_checkpoint(source);
    return xrt_channel_string_begin(scheduler, endpoint, false, NULL, empty, source);
}

XRAY_API XrtChannelI64Result xrt_native_channel_i64_timed_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return xrt_channel_i64_finish_wait(wait, true, source);
}
static XrtChannelI64Result channel_i64_timeout_begin(XrtManagedHeader *endpoint, bool sending, int64_t value,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    if (!empty || empty->ready || empty->operation) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) xrt_typed_panic(XR_ERR_OVERFLOW, source);
    /* An operation that completes now needs no deadline, promise or wait
     * record. */
    uint32_t tag = sending ? xrt_native_channel_i64_try_send(endpoint, value, source) :
        xrt_native_channel_i64_try_recv(endpoint, &value, source);
    if (tag != 1 || !ms) return (XrtChannelI64Result){.tag=tag == 1 ? 2u : tag, .value=(!sending && !tag) ? value : 0};
    const XrtValuePlan *plan = xrt_channel_endpoint_i64_plan(endpoint,
        sending ? XRT_VALUE_SENDER_I64 : XRT_VALUE_RECEIVER_I64);
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtChannelTaskWait wait = {0};
    XrtManagedStatus status = sending ? xrt_channel_task_send_timeout(scheduler, endpoint, plan, &value, ms, &wait) :
        xrt_channel_task_recv_timeout(scheduler, endpoint, plan, ms, &wait);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    *empty = (XrtChannelI64Wait){.operation=wait.operation, .ready=wait.ready};
    bool ready = false;
    XrtTaskResult dependency;
    status = xrt_sched_poll(scheduler, wait.ready, &ready, &dependency);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_wait_drop(empty);
        xrt_native_managed_failure(status, source);
    }
    return ready ? xrt_channel_i64_finish_wait(empty, true, source) : (XrtChannelI64Result){0};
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
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_wait_drop(wait);
        xrt_native_managed_failure(status, source);
    }
    return frame;
}

#include "xnative_channel_i64_select.inc.c"

typedef struct ScopeChannelCall {
    XrtManagedHeader *endpoint, *text;
    bool string;
    XrtChannelI64Wait *wait;
    XrtTaskResult dependency;
    int64_t value;
    uint32_t source;
} ScopeChannelCall;

static void scope_channel_send(void *context) {
    ScopeChannelCall *call = context;
    if (call->string) {
        (void)xrt_native_channel_string_send_begin(xrt_execution_tasks(), call->endpoint, call->text, call->wait, call->source);
        return;
    }
    xrt_native_task_checkpoint(call->source);
    (void)xrt_native_channel_i64_send_begin(xrt_execution_tasks(), call->endpoint, call->value, call->wait,
        call->source);
}
static void scope_channel_recv_discard(void *context) {
    ScopeChannelCall *call = context;
    xrt_native_task_checkpoint(call->source);
    (void)xrt_native_channel_i64_recv_begin(xrt_execution_tasks(), call->endpoint, call->wait, call->source);
}
static void scope_channel_resume(void *context) {
    ScopeChannelCall *call = context;
    xrt_native_task_check_result(call->dependency, call->source);
    if (call->string) (void)xrt_native_channel_string_finish(call->wait, call->source);
    else (void)xrt_native_channel_i64_finish(call->wait, call->source);
}
/* The channel and scheduler settle ownership before any lexical cleanup.
 * Transport only guest panic and cancellation through this landing. */
static bool channel_send_guard(void (*operation)(void *), ScopeChannelCall *call, XrtChannelSendFailure *out) {
    if (!out) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, call->source);
    *out = (XrtChannelSendFailure){0};
    XrtExecutionFailure failure = {0};
    if (xrt_execution_task_guard(operation, call, &failure)) return false;
    xrt_native_channel_i64_wait_drop(call->wait);
    if (failure.kind == XRT_FAILURE_TYPED_PANIC && failure.detail.panic.code == XR_ERR_CORO_CHANNEL_CLOSED) {
        *out = (XrtChannelSendFailure){.kind=XRT_SEND_CLOSED, .source=failure.detail.panic.source_id};
    } else if (failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED) {
        *out = (XrtChannelSendFailure){.kind=XRT_SEND_CANCELLED, .source=failure.detail.value.source_id,
            .cancel_scope=failure.detail.value.cancel_scope};
    } else {
        xrt_execution_rethrow_take(&failure);
    }
    return true;
}
XRAY_API bool xrt_native_channel_string_send_guard(XrtManagedHeader *sender, XrtManagedHeader *value,
    XrtChannelI64Wait *wait, XrtChannelSendFailure *failure, uint32_t source) {
    ScopeChannelCall call = {.endpoint=sender, .string=true, .text=value, .wait=wait, .source=source};
    return channel_send_guard(scope_channel_send, &call, failure);
}
XRAY_API bool xrt_native_channel_string_send_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelSendFailure *failure, uint32_t source) {
    ScopeChannelCall call = {.string=true, .wait=wait, .dependency=dependency, .source=source};
    return channel_send_guard(scope_channel_resume, &call, failure);
}
XRAY_API bool xrt_native_channel_i64_send_guard(XrtManagedHeader *sender, int64_t value,
    XrtChannelI64Wait *wait, XrtChannelSendFailure *failure, uint32_t source) {
    ScopeChannelCall call = {.endpoint=sender, .value=value, .wait=wait, .source=source};
    return channel_send_guard(scope_channel_send, &call, failure);
}
XRAY_API bool xrt_native_channel_i64_send_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelSendFailure *failure, uint32_t source) {
    ScopeChannelCall call = {.wait=wait, .dependency=dependency, .source=source};
    return channel_send_guard(scope_channel_resume, &call, failure);
}
XRAY_API bool xrt_native_channel_i64_recv_discard_guard(XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, XrtChannelSendFailure *failure, uint32_t source) {
    ScopeChannelCall call = {.endpoint=receiver, .wait=empty, .source=source};
    return channel_send_guard(scope_channel_recv_discard, &call, failure);
}
_Noreturn XRAY_API void xrt_native_channel_send_raise(XrtChannelSendFailure failure) {
    if (failure.kind == XRT_SEND_CLOSED) xrt_typed_panic(XR_ERR_CORO_CHANNEL_CLOSED, failure.source);
    if (failure.kind == XRT_SEND_CANCELLED)
        xrt_value_failure_publish((XrtValueFailure){.status=XR_XIR_VALUE_CANCELLED,
            .source_id=failure.source, .cancel_scope=failure.cancel_scope});
    xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, failure.source);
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
XRAY_API bool xrt_native_scope_string_send(XrtTaskScope *scope, XrtManagedHeader *tx, XrtManagedHeader *value,
    XrtChannelI64Wait *wait, uint32_t source) {
    ScopeChannelCall call = {.endpoint=tx, .string=true, .text=value, .wait=wait, .source=source};
    if (xrt_native_scope_guard(scope, scope_channel_send, &call)) return true;
    xrt_native_channel_i64_wait_drop(wait);
    return false;
}
XRAY_API bool xrt_native_scope_string_send_resume(XrtTaskScope *scope, XrtChannelI64Wait *wait,
    XrtTaskResult dependency, uint32_t source) {
    ScopeChannelCall call = {.string=true, .wait=wait, .dependency=dependency, .source=source};
    if (xrt_native_scope_guard(scope, scope_channel_resume, &call)) return true;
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
    XrtTaskScope *scope;
    XrtNativeTaskOwnedStart worker;
    const XrtTaskArgument *arguments;
    uint32_t count, source;
    XrtTaskHandle child;
    bool affinity_main;
} ScopeArgumentSubmission;

XRAY_API void xrt_native_task_drop_managed_argument(void *context) { xrt_managed_drop(context); }
static void scope_spawn_endpoint(void *context) {
    ScopeArgumentSubmission *call = context;
    XrtManagedHeader *endpoint = call->arguments->as.endpoint;
    if (!xrt_managed_retain(endpoint)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT,call->source);
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedStatus status = call->affinity_main ?
        xrt_sched_spawn_main_owned(s,call->worker,endpoint,xrt_native_task_drop_managed_argument,0,call->source,NULL,0,
            call->scope,&call->child) :
        xrt_sched_spawn_owned(s,call->worker,endpoint,xrt_native_task_drop_managed_argument,0,call->source,NULL,0,
            call->scope,&call->child);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,call->source);
}
static XrtTaskHandle scope_submit_endpoint(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    XrtManagedHeader *endpoint, uint32_t source, bool affinity_main) {
    XrtTaskArgument arg = {.as.endpoint=endpoint};
    ScopeArgumentSubmission call = {.scope=scope,.worker=worker,.arguments=&arg,.count=1,.source=source,
        .affinity_main=affinity_main};
    return xrt_native_scope_guard(scope,scope_spawn_endpoint,&call) ? call.child : 0;
}
XRAY_API XrtTaskHandle xrt_native_scope_submit_endpoint(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    XrtManagedHeader *endpoint, uint32_t source) {
    return scope_submit_endpoint(scope,worker,endpoint,source,false);
}
XRAY_API XrtTaskHandle xrt_native_scope_submit_main_endpoint(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    XrtManagedHeader *endpoint, uint32_t source) {
    return scope_submit_endpoint(scope,worker,endpoint,source,true);
}

static void scope_spawn_arguments(void *context) {
    ScopeArgumentSubmission *call = context;
    call->child = spawn_arguments(call->worker,call->arguments,call->count,call->source,NULL,0,
        call->affinity_main ? ARGUMENT_MAIN : ARGUMENT_WORKER,call->scope);
}

static XrtTaskHandle scope_submit_arguments(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, bool affinity_main) {
    ScopeArgumentSubmission call = {.scope=scope,.worker=worker,.arguments=arguments,.count=count,.source=source,
        .affinity_main=affinity_main};
    return xrt_native_scope_guard(scope,scope_spawn_arguments,&call) ? call.child : 0;
}
XRAY_API XrtTaskHandle xrt_native_scope_submit_arguments(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source) {
    return scope_submit_arguments(scope,worker,arguments,count,source,false);
}
XRAY_API XrtTaskHandle xrt_native_scope_submit_main_arguments(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source) {
    return scope_submit_arguments(scope,worker,arguments,count,source,true);
}
