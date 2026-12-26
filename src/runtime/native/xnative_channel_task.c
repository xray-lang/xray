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
#include "xray_native_iterator.h"
#include "xray_native_values.h"
#include "xnative_execution.h"
#include "xnative_status.h"
#include "shared/xerror_codes.h"
#include <limits.h>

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

/* Any worker may run a function whose signature says so. Its environment then
 * holds nothing that belongs to one worker, and publication marks every owner
 * in it as shared. */
static bool task_function_matches(const XrtFunction *binding) {
    XrtEnvironmentBorrow environment = {0};
    XrtValuePlanSpec shape, signature;
    if (!binding || !binding->entry) return false;
    /* Without captures a function names at most the constants of its modules,
     * through the view that every worker has of them. */
    if (!binding->owner) return !binding->environment ||
        binding->environment == (uintptr_t)xrt_module_worker_view(xrt_native_worker_state());
    if (xrt_environment_borrow_owned(binding->owner, &environment) != XRT_MANAGED_OK ||
        binding->environment != (uintptr_t)environment.payload ||
        !xrt_value_plan_matches_native_entry(environment.plan, binding->entry) ||
        xrt_value_plan_view(environment.plan, &shape) != XRT_MANAGED_OK ||
        shape.kind != XRT_VALUE_ENVIRONMENT ||
        xrt_value_plan_view(shape.entry.signature, &signature) != XRT_MANAGED_OK) return false;
    return (signature.signature.flags & (XRT_VALUE_C_ABI | XRT_VALUE_SENDABLE)) == XRT_VALUE_SENDABLE;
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

XR_UNUSED static bool task_managed_argument_matches(XrtTaskArgument value) {
    switch (value.kind) {
    case XRT_TASK_ARGUMENT_SENDER_I64: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_SENDER_I64);
    case XRT_TASK_ARGUMENT_RECEIVER_I64: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_RECEIVER_I64);
    case XRT_TASK_ARGUMENT_SENDER_STRING: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_SENDER_STRING);
    case XRT_TASK_ARGUMENT_RECEIVER_STRING: return xrt_channel_endpoint_matches(value.as.managed, XRT_VALUE_RECEIVER_STRING);
    case XRT_TASK_ARGUMENT_SHARED_CLASS: return xrt_class_shared_backing(value.as.managed);
    case XRT_TASK_ARGUMENT_NET_LISTENER: return xrt_class_net_backing_storage(value.as.managed) == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE;
    case XRT_TASK_ARGUMENT_NET_CONN: return xrt_class_net_backing_storage(value.as.managed) == XR_NATIVE_DECLARATION_NET_CONN_STORAGE;
    case XRT_TASK_ARGUMENT_STRING: return xrt_backing_string_matches(value.as.managed);
    case XRT_TASK_ARGUMENT_ATOMIC_I64: return xrt_native_atomic_matches(value.as.managed, XRT_VALUE_ATOMIC_I64);
    case XRT_TASK_ARGUMENT_ATOMIC_BOOL: return xrt_native_atomic_matches(value.as.managed, XRT_VALUE_ATOMIC_BOOL);
    case XRT_TASK_ARGUMENT_MANAGED: return value.as.managed != NULL;
    default: return false;
    }
}
/* The room for tagged arguments and what follows them. */
static size_t task_arguments_bytes(XrtExec *exec, const XrtTaskArgument *borrowed, uint32_t count, size_t overhead,
    uint32_t source) {
    size_t functions = 0;
    for (uint32_t i = 0; i < count; ++i) functions += borrowed[i].kind == XRT_TASK_ARGUMENT_FUNCTION;
    const size_t each = sizeof(XrtTaskArgument) + sizeof(XrtFunction);
    if (count > (SIZE_MAX - overhead) / each) xrt_fatal_managed(exec, XRT_MANAGED_OVERFLOW, source);
    return overhead + count * sizeof(XrtTaskArgument) + functions * sizeof(XrtFunction);
}
/* Copies the arguments behind their empty owner, with references of its own. */
static void task_arguments_capture(XrtExec *exec, ChannelTaskArguments *owner, const XrtTaskArgument *borrowed,
    uint32_t count, uint32_t source) {
    XrtTaskArgument *values = (XrtTaskArgument *)(owner + 1);
    XrtFunction *bindings = (XrtFunction *)(values + count);
    for (uint32_t i = 0; i < count; ++i) {
        XrtTaskArgument value = borrowed[i];
        XrtManagedStatus status = XRT_MANAGED_OK;
        XRT_PROVEN(value.kind != XRT_TASK_ARGUMENT_BOOL || (uint64_t)value.as.scalar <= 1u,
            "a Bool task argument has a canonical representation");
        if (value.kind == XRT_TASK_ARGUMENT_TASK) {
            status = xrt_sched_retain(owner->scheduler, value.as.task);
        } else if (value.kind == XRT_TASK_ARGUMENT_FUNCTION) {
            if (!task_function_matches(value.as.function)) status = XRT_MANAGED_ARGUMENT;
            else if (!value.moved && value.as.function->owner && !xrt_managed_retain(value.as.function->owner))
                status = XRT_MANAGED_REFCOUNT;
            if (status == XRT_MANAGED_OK) {
                *bindings = *value.as.function;
                value.as.function_offset = (size_t)((unsigned char *)bindings - (unsigned char *)&values[i]);
                ++bindings;
            }
        } else if (!task_argument_scalar(value.kind)) {
            XRT_PROVEN(task_managed_argument_matches(value), "a task argument matches its declared kind");
            if (!value.moved && !xrt_managed_retain(value.as.managed)) status = XRT_MANAGED_REFCOUNT;
        }
        if (status != XRT_MANAGED_OK) {
            drop_task_arguments(values);
            xrt_fatal_managed(exec, status, source);
        }
        values[owner->initialized++] = value;
    }
}
/* What another task receives stops being counted by one thread alone. */
static XrtManagedStatus task_arguments_publish(const ChannelTaskArguments *owner) {
    const XrtTaskArgument *values = (const XrtTaskArgument *)(owner + 1);
    XrtManagedPublication publication = {.billing=owner->scheduler->billing};
    for (uint32_t i = 0; i < owner->initialized; ++i)
        if (!task_argument_scalar(values[i].kind) && values[i].kind != XRT_TASK_ARGUMENT_TASK)
            (void)xrt_managed_publication_add(&publication, task_argument_owner(&values[i]));
    return xrt_managed_publication_commit(&publication);
}
typedef enum ArgumentTaskRoute { ARGUMENT_WORKER, ARGUMENT_MAIN, ARGUMENT_ATOMIC } ArgumentTaskRoute;
/* Zero with the failure recorded in exec when the task cannot be started;
 * every argument this call retained is released first. site is the spawn's
 * source, which may carry the marks that only the scheduler reads. */
static XrtTaskHandle spawn_arguments(XrtExec *exec, XrtNativeTaskOwnedStart worker, const XrtTaskArgument *borrowed,
    uint32_t count, uint32_t site, const char *name, uint32_t name_length, ArgumentTaskRoute route,
    XrtTaskScope *scope) {
    uint32_t source = site & ~XRT_TASK_SITE_MARKS;
    XRT_PROVEN(worker && count && borrowed, "a spawn names its worker and its arguments");
    size_t overhead = sizeof(ChannelTaskArguments) + (route == ARGUMENT_ATOMIC ? sizeof(AtomicTaskArguments) : 0);
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (route == ARGUMENT_ATOMIC) {
        bool atomic = false;
        for (uint32_t i = 0; i < count; ++i) {
            XrtTaskArgumentKind kind = borrowed[i].kind;
            if (kind == XRT_TASK_ARGUMENT_ATOMIC_I64) atomic = true;
            else XR_CHECK(kind == XRT_TASK_ARGUMENT_I64, "an atomic task takes only Int and atomic Int arguments");
        }
        XR_CHECK(atomic, "an atomic task takes at least one atomic Int");
    }
#endif
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values,&s->billing);
    size_t bytes = task_arguments_bytes(exec, borrowed, count, overhead, source);
    if (bytes > INT32_MAX) {
        xrt_fatal_managed(exec, XRT_MANAGED_OVERFLOW, source);
    }
    /* A few arguments ride in the task record's start storage: no block per
     * spawn, and none left freed behind each task while many are queued. */
    bool held = route != ARGUMENT_ATOMIC && bytes <= XRT_TASK_START_BYTES;
    union { ChannelTaskArguments owner; unsigned char storage[XRT_TASK_START_BYTES]; } local;
    void *memory = held ? &local : NULL;
    if (status == XRT_MANAGED_OK && !held) status = xrt_managed_metadata_allocate(s->billing,bytes,&memory);
    if (status != XRT_MANAGED_OK) {
        xrt_fatal_managed(exec, status, source);
    }
    ChannelTaskArguments *owner = memory;
    *owner = (ChannelTaskArguments){.scheduler=s,.bytes=held ? 0u : (uint32_t)bytes};
    XrtTaskArgument *values = (XrtTaskArgument *)(owner + 1);
    task_arguments_capture(exec, owner, borrowed, count, source);
    if (route == ARGUMENT_ATOMIC) {
        AtomicTaskArguments *atomic = (AtomicTaskArguments *)(values + count);
        XrtExecutionLoan loan = xrt_execution_loan_capture();
        *atomic = (AtomicTaskArguments){.entry=worker,.map=loan.map};
        owner->atomic = true;
        /* Another runner may start the step at once; the atomics it shares
         * with this one leave the local band before it can. */
        xrt_atomic_task_publish_arguments(values);
        XrtTaskHandle task = 0;
        status = xrt_sched_spawn_atomic_owned(s,enter_atomic_task,values,drop_task_arguments,site,name,name_length,
            &task);
        if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
        return task;
    }
    status = task_arguments_publish(owner);
    if (status != XRT_MANAGED_OK) {
        drop_task_arguments(values);
        xrt_fatal_managed(exec, status, source);
    }
    XrtTaskHandle task = 0;
    if (held) {
        status = xrt_sched_spawn_owned_copy(s,worker,owner,(uint32_t)bytes,(uint32_t)sizeof(*owner),drop_task_arguments,
            site,name,name_length,scope,route == ARGUMENT_MAIN,&task);
        if (status != XRT_MANAGED_OK) drop_task_arguments(values);
    } else status = route == ARGUMENT_MAIN ?
        xrt_sched_spawn_main_owned(s,worker,values,drop_task_arguments,0,site,name,name_length,scope,&task) :
        xrt_sched_spawn_owned(s,worker,values,drop_task_arguments,0,site,name,name_length,scope,&task);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
    return task;
}
static XrtTaskHandle spawn_arguments_entry(XrtNativeTaskOwnedStart worker, const XrtTaskArgument *arguments,
    uint32_t count, uint32_t site, const char *name, uint32_t name_length, ArgumentTaskRoute route,
    XrtTaskScope *scope) {
    return spawn_arguments(xrt_exec_current(), worker, arguments, count, site, name, name_length, route, scope);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_arguments_status(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments_entry(worker,arguments,count,source,name,name_length,ARGUMENT_WORKER,NULL);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_atomic_arguments_status(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments_entry(worker,arguments,count,source,name,name_length,ARGUMENT_ATOMIC,NULL);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_arguments_status(XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments_entry(worker,arguments,count,source,name,name_length,ARGUMENT_MAIN,NULL);
}

static XrtManagedStatus publish_generator_arguments(void *context) {
    return task_arguments_publish((const ChannelTaskArguments *)context - 1);
}
/* A generator keeps its arguments as a task does until its body has stopped once. */
XRAY_API XrtManagedHeader *xrt_native_generator_new(XrtNativeTaskOwnedStart start, const XrtTaskArgument *arguments,
    uint32_t count, uint32_t source) {
    if (!count) return xrt_native_generator_owned_new(start, (XrtGeneratorArguments){0}, source);
    XrtExec *exec = xrt_exec_current();
    XrtScheduler *s = xrt_execution_tasks();
    const size_t bytes = task_arguments_bytes(exec, arguments, count, sizeof(ChannelTaskArguments), source);
    if (bytes > INT32_MAX) xrt_fatal_managed(exec, XRT_MANAGED_OVERFLOW, source);
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values, &s->billing);
    void *memory = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(s->billing, bytes, &memory);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
    ChannelTaskArguments *owner = memory;
    *owner = (ChannelTaskArguments){.scheduler=s, .bytes=(uint32_t)bytes};
    task_arguments_capture(exec, owner, arguments, count, source);
    return xrt_native_generator_owned_new(start, (XrtGeneratorArguments){.context=owner + 1,
        .drop=drop_task_arguments, .publish=publish_generator_arguments}, source);
}

XRAY_API void xrt_native_channel_i64_wait_drop(XrtChannelI64Wait *wait) {
    if (!wait) return;
    XrtChannelWait *operation = wait->operation;
    *wait = (XrtChannelI64Wait){0};
    xrt_channel_wait_drop(operation);
}
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_finish_status(XrtChannelI64Wait *wait, uint32_t source) {
    XRT_PROVEN(wait && wait->operation && wait->ready, "a channel operation finishes the token it parked");
    bool sending = false;
    XrtChannelResult outcome = XRT_CHANNEL_CANCELLED;
    int64_t word = 0;
    /* Every parked one-word operation is a held waiter. */
    bool taken = xrt_channel_held_take(wait->operation, &word, &sending, &outcome);
    XRT_PROVEN(taken, "only a completed held waiter is finished");
    (void)taken;
    *wait = (XrtChannelI64Wait){0};
    return xrt_channel_owner_outcome(xrt_exec_current(), sending, outcome, word, source);
}
/* The outcome of a timed operation whose try answered TAG, and that waits no
 * longer for its place or its message. */
static XrtChannelResult channel_timed_result(bool sending, uint32_t tag) {
    if (sending) return tag == XRT_SEND_SENT ? XRT_CHANNEL_SENT :
        tag == XRT_SEND_CLOSED ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_TIMED_OUT;
    return tag == XRT_RECV_VALUE ? XRT_CHANNEL_VALUE :
        tag == XRT_RECV_CLOSED ? XRT_CHANNEL_CLOSED : XRT_CHANNEL_TIMED_OUT;
}
static XrtChannelOwnerResult channel_owner_timeout_begin(XrtManagedHeader *endpoint, bool sending,
    XrtManagedHeader *owned, int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(scheduler && empty && !empty->operation && !empty->ready, "a timed operation begins on an empty token");
    XrtExec *exec = xrt_exec_current();
    ms = xrt_timer_delay(ms);
    /* An operation that completes now needs no deadline and no waiter. */
    uint32_t tag = sending ? xrt_native_channel_owner_try_send(endpoint, &owned, source) :
        xrt_native_channel_owner_try_recv(endpoint, &owned, source);
    if (exec->status != XRT_STATUS_OK) return (XrtChannelOwnerResult){0};
    if (ms && tag == (sending ? (uint32_t)XRT_SEND_FULL : (uint32_t)XRT_RECV_EMPTY))
        return xrt_channel_owner_timed_begin(exec, scheduler, endpoint, sending, owned, ms, empty, source);
    int64_t word = 0;
    memcpy(&word, &owned, sizeof(owned));
    XrtChannelResult outcome = channel_timed_result(sending, tag);
    return xrt_channel_timed_yield(scheduler, endpoint, sending, word, outcome, empty) ?
        (XrtChannelOwnerResult){0} : xrt_channel_owner_outcome(exec, sending, outcome, word, source);
}
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_send_timeout_begin_status(XrtManagedHeader *endpoint,
    XrtManagedHeader *owned, int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_owner_timeout_begin(endpoint, true, owned, ms, empty, source);
}
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_recv_timeout_begin_status(XrtManagedHeader *endpoint,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_owner_timeout_begin(endpoint, false, NULL, ms, empty, source);
}
/* A begin first delivers a pending cancellation; the failure stays in exec.
 * The send that did not start still ends the reference it was given. */
static XrtChannelOwnerResult channel_owner_begin_entry(XrtExec *exec, XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, bool sending, XrtManagedHeader *owned, XrtChannelI64Wait *empty, uint32_t source) {
    XR_DCHECK(scheduler == xrt_execution_tasks(), "a step passes the scheduler it runs on");
    if (!XR_UNLIKELY(xrt_sched_cancel_due(scheduler)) || xrt_sched_checkpoint(exec, scheduler, source) == XRT_STATUS_OK)
        return xrt_channel_owner_begin(exec, scheduler, endpoint, sending, owned, empty, source);
    xrt_managed_drop(owned);
    return (XrtChannelOwnerResult){0};
}
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_send_begin_status(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtManagedHeader *owned, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_owner_begin_entry(xrt_exec_current(), scheduler, endpoint, true, owned, empty, source);
}
XRAY_API XrtChannelOwnerResult xrt_native_channel_owner_recv_begin_status(XrtScheduler *scheduler,
    XrtManagedHeader *endpoint, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_owner_begin_entry(xrt_exec_current(), scheduler, endpoint, false, NULL, empty, source);
}

static XrtChannelI64Result channel_i64_timeout_begin(XrtManagedHeader *endpoint, bool sending, int64_t value,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    XRT_PROVEN(empty && !empty->ready && !empty->operation, "a timed operation begins on an empty token");
    XrtExec *exec = xrt_exec_current();
    ms = xrt_timer_delay(ms);
    /* An operation that completes now needs no deadline and no waiter. */
    uint32_t tag = sending ? xrt_native_channel_i64_try_send(endpoint, value, source) :
        xrt_native_channel_i64_try_recv(endpoint, &value, source);
    if (exec->status != XRT_STATUS_OK) return (XrtChannelI64Result){0};
    if (ms && tag == (sending ? (uint32_t)XRT_SEND_FULL : (uint32_t)XRT_RECV_EMPTY))
        return xrt_channel_i64_timed_begin(exec, xrt_execution_tasks(), endpoint, sending, value, ms, empty, source);
    XrtChannelResult outcome = channel_timed_result(sending, tag);
    return xrt_channel_timed_yield(xrt_execution_tasks(), endpoint, sending, value, outcome, empty) ?
        (XrtChannelI64Result){0} : xrt_channel_i64_outcome(exec, sending, outcome, value, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_timeout_begin_status(XrtManagedHeader *endpoint, int64_t value,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_timeout_begin(endpoint, true, value, ms, empty, source);
}
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_timeout_begin_status(XrtManagedHeader *endpoint,
    int64_t ms, XrtChannelI64Wait *empty, uint32_t source) {
    return channel_i64_timeout_begin(endpoint, false, 0, ms, empty, source);
}

XRAY_API void *xrt_native_channel_i64_spill(size_t size, XrtChannelI64Wait *wait, uint32_t source) {
    XRT_PROVEN(wait && wait->operation && wait->ready, "a channel operation spills the token it parked");
    void *frame = NULL;
    XrtManagedStatus status = xrt_sched_frame_allocate(xrt_execution_tasks(), size, &frame);
    if (status != XRT_MANAGED_OK) {
        xrt_native_channel_i64_wait_drop(wait);
        xrt_fatal_managed(xrt_exec_current(), status, source);
    }
    return frame;
}

#include "xnative_channel_i64_select.inc.c"

XRAY_API XrtTaskHandle xrt_native_scope_submit_arguments(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments_entry(worker,arguments,count,source,name,name_length,ARGUMENT_WORKER,scope);
}
XRAY_API XrtTaskHandle xrt_native_scope_submit_main_arguments(XrtTaskScope *scope, XrtNativeTaskOwnedStart worker,
    const XrtTaskArgument *arguments, uint32_t count, uint32_t source, const char *name, uint32_t name_length) {
    return spawn_arguments_entry(worker,arguments,count,source,name,name_length,ARGUMENT_MAIN,scope);
}
