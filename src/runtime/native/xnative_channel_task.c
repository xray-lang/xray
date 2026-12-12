/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_channel.h"
#include "xnative_capture_backing.h"
#include "xnative_task.h"
#include "xnative_task_record.h"
#include "xnative_backing_types.h"
#include "base/xchecks.h"
#include "os/os_random.h"
#include "xray_native_channel.h"
#include "xray_native_values.h"
#include "xnative_execution.h"
#include "shared/xerror_codes.h"
#include <limits.h>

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
    const XrtTaskEndpointI64Args *borrowed, uint32_t site) {
    uint32_t source = site & ~XRT_TASK_SITE_MARKS;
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
    return xrt_native_task_spawn_owned(worker, box, drop_channel_worker_arguments, site,NULL,0);
}

/* The owner of a worker's tagged arguments, which follow it. */
typedef struct ChannelTaskArguments {
    _Alignas(XrtTaskArgument) XrtScheduler *scheduler;
    uint32_t initialized;
    /* The block's size, or zero while the task record holds the owner and
     * its arguments in its start storage and frees that itself. */
    uint32_t bytes : 31;
    uint32_t atomic : 1;
} ChannelTaskArguments;
_Static_assert(sizeof(ChannelTaskArguments) % _Alignof(XrtTaskArgument) == 0,
    "tagged arguments follow their aligned owner");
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
    if (xrt_execution_atomic_step(&call.values,owner->scheduler->billing,&atomic->map,run_atomic_task,&call,&atomic->failure))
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

static bool task_argument_scalar(XrtTaskArgumentKind kind) {
    return kind == XRT_TASK_ARGUMENT_I64 || kind == XRT_TASK_ARGUMENT_BOOL;
}
static XrtManagedHeader *task_argument_owner(const XrtTaskArgument *stored) {
    return stored->kind == XRT_TASK_ARGUMENT_FUNCTION ?
        xrt_task_argument_function(stored)->owner : stored->as.managed;
}

static bool task_function_matches(const XrtFunction *binding, bool forwarded) {
    XrtEnvironmentBorrow environment = {0};
    XrtValuePlanSpec shape, signature;
    if (!binding || !binding->entry || !binding->owner ||
        xrt_environment_borrow_owned(binding->owner, &environment) != XRT_MANAGED_OK ||
        binding->environment != (uintptr_t)environment.payload ||
        !xrt_value_plan_matches_native_entry(environment.plan, binding->entry) ||
        xrt_value_plan_view(environment.plan, &shape) != XRT_MANAGED_OK ||
        shape.kind != XRT_VALUE_ENVIRONMENT ||
        xrt_value_plan_view(shape.entry.signature, &signature) != XRT_MANAGED_OK ||
        (signature.signature.flags & XRT_VALUE_C_ABI) ||
        (forwarded && !(signature.signature.flags & XRT_VALUE_SENDABLE))) return false;
    for (size_t p = 0; p < shape.capture_count; ++p) {
        XrtValuePlanSpec capture;
        if (xrt_value_plan_view(shape.captures[p].type, &capture) != XRT_MANAGED_OK ||
            capture.kind != XRT_VALUE_I64) return false;
    }
    return true;
}

static void drop_task_arguments(void *context) {
    XrtTaskArgument *values = context;
    ChannelTaskArguments *owner = (ChannelTaskArguments *)values - 1;
    if (owner->atomic) {
        AtomicTaskArguments *atomic = (AtomicTaskArguments *)(values + owner->initialized);
        xrt_execution_failure_drop(&atomic->failure);
    }
    for (uint32_t i = 0; i < owner->initialized; ++i) {
        if (values[i].kind == XRT_TASK_ARGUMENT_TASK) {
            XrtManagedStatus status = xrt_sched_unwind_release(owner->scheduler, values[i].as.task);
            XR_CHECK(status == XRT_MANAGED_OK, "a Task argument releases the owner it retained");
        } else if (!task_argument_scalar(values[i].kind)) xrt_managed_drop(task_argument_owner(&values[i]));
    }
    if (owner->bytes) xrt_managed_metadata_free(owner->scheduler->billing,owner,owner->bytes);
}

static bool task_managed_argument_matches(XrtTaskArgument value) {
    switch (value.kind) {
    case XRT_TASK_ARGUMENT_SENDER_I64: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_SENDER_I64);
    case XRT_TASK_ARGUMENT_RECEIVER_I64: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_RECEIVER_I64);
    case XRT_TASK_ARGUMENT_SENDER_STRING: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_SENDER_STRING);
    case XRT_TASK_ARGUMENT_RECEIVER_STRING: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_RECEIVER_STRING);
    case XRT_TASK_ARGUMENT_PRELUDE_CLASS: return xrt_class_task_argument_backing(value.as.managed);
    case XRT_TASK_ARGUMENT_NET_LISTENER: return xrt_class_net_backing_storage(value.as.managed) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
    case XRT_TASK_ARGUMENT_NET_CONN: return xrt_class_net_backing_storage(value.as.managed) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
    case XRT_TASK_ARGUMENT_STRING: return xrt_backing_string_matches(value.as.managed);
    case XRT_TASK_ARGUMENT_ATOMIC_I64: return xrt_native_atomic_matches(value.as.managed, XRT_VALUE_ATOMIC_I64);
    case XRT_TASK_ARGUMENT_ATOMIC_BOOL: return xrt_native_atomic_matches(value.as.managed, XRT_VALUE_ATOMIC_BOOL);
    default: return false;
    }
}
typedef enum ArgumentTaskRoute { ARGUMENT_WORKER, ARGUMENT_MAIN, ARGUMENT_ATOMIC } ArgumentTaskRoute;
/* site is the spawn's source, which may carry the marks that only the
 * scheduler reads. */
static XrtTaskHandle spawn_arguments(XrtNativeTaskOwnedStart worker, const XrtTaskArgument *borrowed,
    uint32_t count, uint32_t site, const char *name, uint32_t name_length, ArgumentTaskRoute route,
    XrtTaskScope *scope) {
    uint32_t source = site & ~XRT_TASK_SITE_MARKS;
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
    for (uint32_t i = 0; i < count; ++i) {
        if (borrowed[i].kind != XRT_TASK_ARGUMENT_FUNCTION && borrowed[i].kind != XRT_TASK_ARGUMENT_FORWARDED_FUNCTION) continue;
        if (bytes > SIZE_MAX - sizeof(XrtFunction)) xrt_native_managed_failure(XRT_MANAGED_OVERFLOW,source);
        bytes += sizeof(XrtFunction);
    }
    if (bytes > INT32_MAX) xrt_native_managed_failure(XRT_MANAGED_OVERFLOW,source);
    /* A few arguments ride in the task record's start storage: no block per
     * spawn, and none left freed behind each task while many are queued. */
    bool held = route != ARGUMENT_ATOMIC && bytes <= XRT_TASK_START_BYTES;
    union { ChannelTaskArguments owner; unsigned char storage[XRT_TASK_START_BYTES]; } local;
    void *memory = held ? &local : NULL;
    if (status == XRT_MANAGED_OK && !held) status = xrt_managed_metadata_allocate(s->billing,bytes,&memory);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
    ChannelTaskArguments *owner = memory;
    *owner = (ChannelTaskArguments){.scheduler=s,.bytes=held ? 0u : (uint32_t)bytes};
    XrtTaskArgument *values = (XrtTaskArgument *)(owner + 1);
    XrtFunction *bindings = (XrtFunction *)(values + count);
    bool publishes_net_handle = false;
    for (uint32_t i = 0; i < count; ++i) {
        XrtTaskArgument value = borrowed[i];
        if (value.kind == XRT_TASK_ARGUMENT_NET_LISTENER || value.kind == XRT_TASK_ARGUMENT_NET_CONN)
            publishes_net_handle = true;
        if (value.kind == XRT_TASK_ARGUMENT_TASK) {
            status = xrt_sched_retain(s, value.as.task);
            if (status != XRT_MANAGED_OK) {
                drop_task_arguments(values);
                xrt_native_managed_failure(status,source);
            }
        } else if (value.kind == XRT_TASK_ARGUMENT_FUNCTION || value.kind == XRT_TASK_ARGUMENT_FORWARDED_FUNCTION) {
            if (!task_function_matches(value.as.function, value.kind == XRT_TASK_ARGUMENT_FORWARDED_FUNCTION))
                status = XRT_MANAGED_ARGUMENT;
            else if (!xrt_managed_retain(value.as.function->owner)) status = XRT_MANAGED_REFCOUNT;
            if (status != XRT_MANAGED_OK) {
                drop_task_arguments(values);
                xrt_native_managed_failure(status, source);
            }
            value.kind = XRT_TASK_ARGUMENT_FUNCTION;
            *bindings = *value.as.function;
            value.as.function_offset = (size_t)((unsigned char *)bindings - (unsigned char *)&values[i]);
            ++bindings;
        } else if (value.kind == XRT_TASK_ARGUMENT_BOOL && (uint64_t)value.as.scalar > 1u) {
            drop_task_arguments(values);
            xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
        } else if (!task_argument_scalar(value.kind)) {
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
        status = xrt_sched_spawn_atomic_owned(s,enter_atomic_task,values,drop_task_arguments,site,name,name_length,
            &task);
        if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
        return task;
    }
    if (publishes_net_handle || s->requested_workers > 1) {
        XrtManagedPublication publication = {.billing=s->billing};
        for (uint32_t i = 0; i < count; ++i)
            if (!task_argument_scalar(values[i].kind) && values[i].kind != XRT_TASK_ARGUMENT_TASK)
                (void)xrt_managed_publication_add(&publication, task_argument_owner(&values[i]));
        status = xrt_managed_publication_commit(&publication);
        if (status != XRT_MANAGED_OK) {
            drop_task_arguments(values);
            xrt_native_managed_failure(status, source);
        }
    }
    XrtTaskHandle task = 0;
    if (held) {
        status = xrt_sched_spawn_owned_copy(s,worker,owner,(uint32_t)bytes,(uint32_t)sizeof(*owner),drop_task_arguments,
            site,name,name_length,scope,route == ARGUMENT_MAIN,&task);
        if (status != XRT_MANAGED_OK) drop_task_arguments(values);
    } else status = route == ARGUMENT_MAIN ?
        xrt_sched_spawn_main_owned(s,worker,values,drop_task_arguments,0,site,name,name_length,scope,&task) :
        xrt_sched_spawn_owned(s,worker,values,drop_task_arguments,0,site,name,name_length,scope,&task);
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
    bool sending = false;
    XrtChannelResult outcome;
    int64_t word = 0;
    /* Every parked one-word operation is a held waiter. */
    if (!xrt_channel_held_take(wait->operation, &word, &sending, &outcome))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    *wait = (XrtChannelI64Wait){0};
    memcpy(&answer.value, &word, sizeof(answer.value));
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
static XrtChannelStringResult channel_string_timeout_begin(XrtManagedHeader *endpoint, bool sending,
    XrtManagedHeader *value, int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!scheduler || !empty || empty->operation || empty->ready) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) xrt_typed_panic(XR_ERR_OVERFLOW, source);
    /* An operation that completes now needs no deadline and no waiter. */
    XrtChannelStringResult answer = {0};
    answer.tag = sending ? xrt_native_channel_string_try_send(endpoint, value, source) :
        xrt_native_channel_string_try_recv(endpoint, &answer.value, source);
    if (answer.tag != 1) return answer;
    if (!ms) {
        answer.tag = 2;
        return answer;
    }
    return xrt_channel_string_timed_begin(scheduler, endpoint, sending, value, ms, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_timeout_begin(XrtManagedHeader *endpoint,
    XrtManagedHeader *value, int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_string_timeout_begin(endpoint, true, value, ms, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_timeout_begin(XrtManagedHeader *endpoint,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_string_timeout_begin(endpoint, false, NULL, ms, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_send_begin(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtManagedHeader *value, XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(scheduler == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    if (XR_UNLIKELY(xrt_sched_cancel_due(scheduler))) xrt_sched_checkpoint(scheduler, source);
    return xrt_channel_string_begin(scheduler, endpoint, true, value, empty, source);
}
XRAY_API XrtChannelStringResult xrt_native_channel_string_recv_begin(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(scheduler == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    if (XR_UNLIKELY(xrt_sched_cancel_due(scheduler))) xrt_sched_checkpoint(scheduler, source);
    return xrt_channel_string_begin(scheduler, endpoint, false, NULL, empty, source);
}

XR_FUNC XrtChannelArrayU8Result xrt_channel_array_u8_recv_step(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtChannelI64Wait *wait, uint32_t source) {
    XrtManagedHeader *value = NULL;
    XrtChannelResult result;
    XrtManagedStatus status = wait && wait->ready ? xrt_channel_array_u8_recv_finish(wait, &value, &result) :
        xrt_channel_array_u8_recv_begin(scheduler, endpoint, wait, &value, &result);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    if (wait->ready) return (XrtChannelArrayU8Result){0};
    XrtChannelI64Result outcome = xrt_channel_i64_outcome(false, result, 0, source);
    return (XrtChannelArrayU8Result){.tag=(uint32_t)outcome.tag, .value=value};
}

XRAY_API XrtChannelArrayU8Result xrt_native_channel_array_u8_recv_begin(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtChannelI64Wait *empty, uint32_t source) {
    if (!empty || empty->ready || empty->operation)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (scheduler && XR_UNLIKELY(xrt_sched_cancel_due(scheduler))) xrt_sched_checkpoint(scheduler, source);
    return xrt_channel_array_u8_recv_step(scheduler, endpoint, empty, source);
}

XRAY_API XrtChannelArrayU8Result xrt_native_channel_array_u8_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return xrt_channel_array_u8_recv_step(xrt_execution_tasks(), NULL, wait, source);
}

XRAY_API XrtChannelI64Result xrt_native_channel_i64_timed_finish(XrtChannelI64Wait *wait, uint32_t source) {
    return xrt_channel_i64_finish_wait(wait, true, source);
}
static XrtChannelI64Result channel_i64_timeout_begin(XrtManagedHeader *endpoint, bool sending, int64_t value,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    if (!empty || empty->ready || empty->operation) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (ms < 0 || ms > XRT_TIMER_MAX_DELAY_MS) xrt_typed_panic(XR_ERR_OVERFLOW, source);
    /* An operation that completes now needs no deadline and no waiter. */
    uint32_t tag = sending ? xrt_native_channel_i64_try_send(endpoint, value, source) :
        xrt_native_channel_i64_try_recv(endpoint, &value, source);
    if (tag != 1 || !ms) return (XrtChannelI64Result){.tag=tag == 1 ? 2u : tag, .value=(!sending && !tag) ? value : 0};
    return xrt_channel_i64_timed_begin(xrt_execution_tasks(), endpoint, sending, value, ms, empty, source);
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
    bool string, timed;
    XrtChannelI64Wait *wait;
    XrtChannelStringResult *answer;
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
static void scope_channel_recv(void *context) {
    ScopeChannelCall *call = context;
    if (call->string) {
        if (call->timed) xrt_native_task_checkpoint(call->source);
        XrtChannelStringResult result = call->timed ?
            xrt_native_channel_string_recv_timeout_begin(call->endpoint, call->value, call->wait, call->source) :
            xrt_native_channel_string_recv_begin(xrt_execution_tasks(), call->endpoint, call->wait, call->source);
        if (call->answer) *call->answer = result;
        else xrt_managed_drop(result.value);
        return;
    }
    xrt_native_task_checkpoint(call->source);
    (void)xrt_native_channel_i64_recv_begin(xrt_execution_tasks(), call->endpoint, call->wait, call->source);
}
static void scope_channel_resume(void *context) {
    ScopeChannelCall *call = context;
    xrt_native_task_check_result(call->dependency, call->source);
    if (call->string) {
        XrtChannelStringResult result = call->timed ?
            xrt_native_channel_string_timed_finish(call->wait, call->source) :
            xrt_native_channel_string_finish(call->wait, call->source);
        if (call->answer) *call->answer = result;
        else xrt_managed_drop(result.value);
    } else (void)xrt_native_channel_i64_finish(call->wait, call->source);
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
    } else if (call->timed && failure.kind == XRT_FAILURE_TYPED_PANIC &&
        failure.detail.panic.code == XR_ERR_OVERFLOW && !failure.detail.panic.static_message) {
        *out = (XrtChannelSendFailure){.kind=XRT_CHANNEL_GUARD_RANGE, .source=failure.detail.panic.source_id};
    } else if (call->timed && failure.kind == XRT_FAILURE_HOST_CLOCK &&
        failure.detail.clock.kind == 3 && failure.detail.clock.reason == XRT_CLOCK_READ_FAILED) {
        *out = (XrtChannelSendFailure){.kind=XRT_CHANNEL_GUARD_CLOCK, .source=failure.detail.clock.source_id};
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
    return channel_send_guard(scope_channel_recv, &call, failure);
}
XRAY_API bool xrt_native_channel_string_recv_discard_guard(XrtManagedHeader *receiver,
    XrtChannelI64Wait *empty, XrtChannelSendFailure *failure, uint32_t source) {
    ScopeChannelCall call = {.endpoint=receiver, .string=true, .wait=empty, .source=source};
    return channel_send_guard(scope_channel_recv, &call, failure);
}
XRAY_API bool xrt_native_channel_string_recv_guard(XrtManagedHeader *receiver, XrtChannelI64Wait *empty,
    XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source) {
    if (!answer) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    *answer = (XrtChannelStringResult){0};
    ScopeChannelCall call = {.endpoint=receiver, .string=true, .wait=empty, .answer=answer, .source=source};
    return channel_send_guard(scope_channel_recv, &call, failure);
}
XRAY_API bool xrt_native_channel_string_recv_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source) {
    if (!answer) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    *answer = (XrtChannelStringResult){0};
    ScopeChannelCall call = {.string=true, .wait=wait, .answer=answer, .dependency=dependency, .source=source};
    return channel_send_guard(scope_channel_resume, &call, failure);
}
XRAY_API bool xrt_native_channel_string_recv_timeout_guard(XrtManagedHeader *receiver, int64_t ms,
    XrtChannelI64Wait *empty, XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source) {
    if (!answer) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    *answer = (XrtChannelStringResult){0};
    ScopeChannelCall call = {.endpoint=receiver, .string=true, .timed=true, .wait=empty,
        .answer=answer, .value=ms, .source=source};
    return channel_send_guard(scope_channel_recv, &call, failure);
}
XRAY_API bool xrt_native_channel_string_recv_timeout_guard_resume(XrtChannelI64Wait *wait, XrtTaskResult dependency,
    XrtChannelStringResult *answer, XrtChannelSendFailure *failure, uint32_t source) {
    if (!answer) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    *answer = (XrtChannelStringResult){0};
    ScopeChannelCall call = {.string=true, .timed=true, .wait=wait, .answer=answer, .dependency=dependency, .source=source};
    return channel_send_guard(scope_channel_resume, &call, failure);
}
_Noreturn XRAY_API void xrt_native_channel_send_raise(XrtChannelSendFailure failure) {
    if (failure.kind == XRT_SEND_CLOSED) xrt_typed_panic(XR_ERR_CORO_CHANNEL_CLOSED, failure.source);
    if (failure.kind == XRT_CHANNEL_GUARD_RANGE) xrt_typed_panic(XR_ERR_OVERFLOW, failure.source);
    if (failure.kind == XRT_CHANNEL_GUARD_CLOCK) xrt_execution_timer_clock_failure(failure.source);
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
    uint32_t source = call->source & ~XRT_TASK_SITE_MARKS;
    if (!xrt_managed_retain(endpoint)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT,source);
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedStatus status = call->affinity_main ?
        xrt_sched_spawn_main_owned(s,call->worker,endpoint,xrt_native_task_drop_managed_argument,0,call->source,NULL,0,
            call->scope,&call->child) :
        xrt_sched_spawn_owned(s,call->worker,endpoint,xrt_native_task_drop_managed_argument,0,call->source,NULL,0,
            call->scope,&call->child);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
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
