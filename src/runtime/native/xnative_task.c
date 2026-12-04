/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xir/xxir_task_result.h"
#include "xnative_task_record.h"
#include "xnative_status.h"
#include "base/xmax_align.h"
#include "base/xchecks.h"
#include "base/xmalloc.h"
#include "base/xplatform.h"
#include "xnative_execution.h"
#include "xnative_blocking.h"
#include "xray_native_values.h"
#include "os/os_process_exit.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "shared/xerror_codes.h"
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if XR_SCHEDULER_TRACE
#include "xnative_scheduler_trace.inc.c"
#endif
/* An isolated scalar leaf returns its result from one synchronous call. */
static XrtTaskResult scalar_entry(XrtNativeTaskWorker function, const int64_t *arguments, uint32_t count) {
    return function(arguments,count);
}

static XrtTaskResult scalar_owned_entry(XrtNativeTaskOwnedStart function, void *context) {
    return function(context).result;
}

XR_DATADEF XR_THREAD_LOCAL XrtTaskDispatch *xrt_task_dispatch;

typedef union XrtTaskFrame {
    struct {
        union XrtTaskFrame *previous, *next;
        XrtSingleScheduler *owner;
        size_t size;
    } info;
    XrMaxAlignment alignment;
} XrtTaskFrame;
_Static_assert(sizeof(XrtTaskFrame) % _Alignof(XrMaxAlignment) == 0,
    "Continuation payload must preserve fundamental alignment");

static XrtManagedStatus prepare(XrtSingleScheduler *s) {
    if (!s || !s->values || s->disposing) return XRT_MANAGED_ARGUMENT;
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    return s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values,&s->billing);
}
#include "xnative_task_binding.inc.c"
static XrtSingleTask *lookup(XrtSingleScheduler *s, XrtTaskId id) {
    if (!s || !s->capacity || !id || s->disposing) return NULL;
    XrtSingleTask *t = s->buckets[id % s->capacity];
    while (t && t->id != id) t = t->hash_next;
    return t;
}
static XrtManagedStatus grow(XrtSingleScheduler *s) {
    if (s->live < s->capacity) return XRT_MANAGED_OK;
    if (s->capacity > SIZE_MAX/sizeof(*s->buckets)/2) return XRT_MANAGED_OVERFLOW;
    size_t capacity = s->capacity ? s->capacity*2 : 16;
    size_t bytes = capacity*sizeof(*s->buckets);
    void *block = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing,bytes,&block);
    if (status != XRT_MANAGED_OK) return status;
    XrtSingleTask **buckets = block;
    memset(buckets,0,bytes);
    for (size_t b=0; b<s->capacity; ++b) {
        XrtSingleTask *t=s->buckets[b];
        while (t) {
            XrtSingleTask *next=t->hash_next;
            size_t slot=t->id % capacity;
            t->hash_next=buckets[slot];
            buckets[slot]=t;
            t=next;
        }
    }
    if (s->buckets) xrt_managed_metadata_free(s->billing,s->buckets,s->capacity*sizeof(*buckets));
    s->buckets=buckets;
    s->capacity=capacity;
    return XRT_MANAGED_OK;
}
typedef enum TaskRoute { TASK_ROUTE_WORKER, TASK_ROUTE_SCALAR, TASK_ROUTE_MAIN, TASK_ROUTE_ATOMIC } TaskRoute;

XRAY_API uint8_t xrt_native_task_is_main(void) {
    const XrtSingleScheduler *s = xrt_execution_tasks();
    if (!s) return false;
    const XrtSingleTask *t = xrt_task_current(s);
    return t ? t->affinity_main : xrt_execution_root_driver(s);
}

static XrtManagedStatus submit_locked(XrtSingleScheduler *, TaskStart, const int64_t *, uint32_t,
    XrtTaskId *, TaskRoute, uint64_t);
/* A scope holds the child it is submitting back from every run queue until
 * the child is its member. Under MULTI a runner on another thread could
 * otherwise claim it, or even finish it unwatched, before the scope watches
 * it. Only the submitting thread knows the child until then. */
static XR_THREAD_LOCAL bool submit_holding;
static XR_THREAD_LOCAL XrtSingleTask *submit_held;
XR_FUNC void xrt_single_hold_submission(bool hold) {
    XR_CHECK(!hold || !submit_held, "a held child joins its scope before the next submission");
    submit_holding = hold;
}
static XrtManagedStatus submit(XrtSingleScheduler *s, TaskStart start, const int64_t *arguments,
    uint32_t count, XrtTaskId *empty, TaskRoute route) {
    if (!s || !empty || *empty || (count && !arguments))
        return XRT_MANAGED_ARGUMENT;
    if (count && sizeof(int64_t)>(SIZE_MAX-sizeof(XrtSingleTask))/count)
        return XRT_MANAGED_OVERFLOW;
    uint64_t main_thread = 0;
    if (route == TASK_ROUTE_MAIN) {
        if (xrt_execution_tasks() != s || !xrt_native_task_is_main()) return XRT_MANAGED_ARGUMENT;
        main_thread = xr_thread_current_id();
        if (!main_thread || (s->main_thread && main_thread != s->main_thread)) return XRT_MANAGED_ARGUMENT;
    }
    XrtManagedStatus status=prepare(s);
    if (status!=XRT_MANAGED_OK) return status;
    xrt_single_lock(s);
    status=submit_locked(s,start,arguments,count,empty,route,main_thread);
    xrt_single_unlock(s);
    return status;
}
static XrtManagedStatus submit_locked(XrtSingleScheduler *s, TaskStart start, const int64_t *arguments,
    uint32_t count, XrtTaskId *empty, TaskRoute route, uint64_t main_thread) {
    if (s->last_id>=XRT_TASK_PARKED-1u) return XRT_MANAGED_OVERFLOW;
    XrtManagedStatus status=grow(s);
    if (status!=XRT_MANAGED_OK) return status;
    size_t bytes=sizeof(XrtSingleTask)+(size_t)count*sizeof(int64_t);
    void *block=NULL;
    bool event = !start.worker && !start.leaf && !start.native && !start.owned;
    status = event ? xrt_metadata_spare_acquire(s->billing, &s->event_record, bytes, &block) :
        xrt_managed_metadata_allocate(s->billing, bytes, &block);
    if (status!=XRT_MANAGED_OK) return status;
    XrtSingleTask *t=block;
    *t=(XrtSingleTask){.id=++s->last_id,.owners=1,.start=start,.argument_count=count,
        .private_event=event,.isolated_scalar=route==TASK_ROUTE_SCALAR,.affinity_main=route==TASK_ROUTE_MAIN,
        .parallel_atomic=route==TASK_ROUTE_ATOMIC};
    if (main_thread) s->main_thread = main_thread;
    if (!event) t->bindings=binding_retain(*binding_head(s,xrt_task_current(s)));
    if (count) memcpy(t+1,arguments,(size_t)count*sizeof(*arguments));
    size_t slot=t->id % s->capacity;
    t->hash_next=s->buckets[slot];
    s->buckets[slot]=t;
    ++s->live;
#if XR_SCHEDULER_TRACE
    if (t->id == 1) scheduler_trace_prepare(s);
    if (!event) scheduler_trace_submit(s, t);
#endif
    if (event) t->state=TASK_PROMISE;
    else if (submit_holding) {
        submit_holding = false;
        t->state = TASK_QUEUED;
        submit_held = t;
    } else xrt_single_enqueue(s,t);
    *empty=t->id;
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_single_spawn(XrtSingleScheduler *s, XrtSingleWorker worker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, XrtTaskId *empty) {
    return xrt_single_spawn_at(s,worker,context,worker_id,arguments,count,0,empty);
}
XR_FUNC XrtManagedStatus xrt_single_spawn_at(XrtSingleScheduler *s, XrtSingleWorker worker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source, XrtTaskId *empty) {
    if (!worker) return XRT_MANAGED_ARGUMENT;
    return submit(s,(TaskStart){.worker=worker,.context=context,.worker_id=worker_id,.source_id=source},
        arguments,count,empty,TASK_ROUTE_WORKER);
}

XR_FUNC XrtManagedStatus xrt_single_spawn_main_at(XrtSingleScheduler *s, XrtSingleWorker worker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source, XrtTaskId *empty) {
    if (!worker) return XRT_MANAGED_ARGUMENT;
    return submit(s,(TaskStart){.worker=worker,.context=context,.worker_id=worker_id,.source_id=source},
        arguments,count,empty,TASK_ROUTE_MAIN);
}

static XrtManagedStatus spawn_owned(XrtSingleScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t worker_id, uint32_t source, XrtTaskId *empty, TaskRoute route) {
    TaskStart start={.owned=worker,.context=context,.drop_context=drop,.worker_id=worker_id,.source_id=source};
    XrtManagedStatus status = worker && drop ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK && s && s->requested_workers > 1 && drop == xrt_native_task_drop_managed_argument) {
        status = prepare(s);
        if (status == XRT_MANAGED_OK) status = xrt_managed_publish(s->billing, context);
    }
    if (status == XRT_MANAGED_OK) status = submit(s,start,NULL,0,empty,route);
    if (status!=XRT_MANAGED_OK && drop) drop(context);
    return status;
}
XR_FUNC XrtManagedStatus xrt_single_spawn_owned(XrtSingleScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t worker_id, uint32_t source, XrtTaskId *empty) {
    return spawn_owned(s,worker,context,drop,worker_id,source,empty,TASK_ROUTE_WORKER);
}
XR_FUNC XrtManagedStatus xrt_single_spawn_main_owned(XrtSingleScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t worker_id, uint32_t source, XrtTaskId *empty) {
    return spawn_owned(s,worker,context,drop,worker_id,source,empty,TASK_ROUTE_MAIN);
}
XR_FUNC XrtManagedStatus xrt_single_spawn_scalar_owned(XrtSingleScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t source, XrtTaskId *empty) {
    return spawn_owned(s,worker,context,drop,0,source,empty,TASK_ROUTE_SCALAR);
}
XR_FUNC XrtManagedStatus xrt_single_spawn_atomic_owned(XrtSingleScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t source, XrtTaskId *empty) {
    return spawn_owned(s,worker,context,drop,0,source,empty,TASK_ROUTE_ATOMIC);
}
static void drop_start_context(TaskStart *start) {
    if (!start->drop_context) return;
    XrtTaskFrameDrop drop=start->drop_context;
    void *context=start->context;
    start->drop_context=NULL;
    start->context=NULL;
    drop(context);
}
static void task_drop_frame_root(XrtSingleTask *t) {
    if (t->frame_root) XR_CHECK(xrt_managed_root_destroy(&t->frame_root) == XRT_MANAGED_OK,
        "an owned task frame root retires outside each native call");
}
static void timeout_abandon(void *context);
static void destroy(XrtSingleScheduler *s,XrtSingleTask *t) {
    if (s->disposing && t->state == TASK_PROMISE && t->registration.promise.revoke == timeout_abandon)
        timeout_abandon(t->registration.promise.context);
    drop_start_context(&t->start);
    if (t->step.drop_frame) t->step.drop_frame(t->step.frame);
    task_drop_frame_root(t);
    if (xrt_task_managed_kind(t->step.result.kind)) xrt_managed_drop(t->step.result.managed);
    xrt_execution_failure_drop(&t->failure);
    binding_clear(s,&t->bindings);
    size_t bytes=sizeof(*t)+(size_t)t->argument_count*sizeof(int64_t);
    if (t->private_event && !s->disposing) xrt_metadata_spare_return(s->billing, &s->event_record, t, bytes);
    else xrt_managed_metadata_free(s->billing,t,bytes);
}
static void report_task_source(const XrtSingleScheduler *s, uint32_t source, const char *prefix) {
    if (!s->sources || !source || source > s->sources->count) return;
    const XrtSourceLocation *loc = &s->sources->locations[source - 1];
    (void)xrt_io_write(2, prefix, strlen(prefix));
    xrt_diagnostic_write_escaped(loc->path, loc->path_length);
    char point[32];
    int size = snprintf(point, sizeof(point), ":%" PRIu32 ":%" PRIu32, loc->line, loc->column);
    if (size > 0 && (size_t)size < sizeof(point)) (void)xrt_io_write(2, point, (size_t)size);
}
/* An unobserved panic belongs to the root execution. Hold its original
 * failure until a safe scheduler boundary, outside any worker landing pad. */
static void report_unobserved(XrtSingleScheduler *s,XrtSingleTask *t) {
    if (t->state!=TASK_DONE || t->observed) return;
    XrtTaskResult r=t->step.result;
    if (r.kind!=XRT_TASK_PANIC && r.kind!=XRT_TASK_ERROR) return;
    t->observed=true;
    char message[144];
    const char *kind=r.kind==XRT_TASK_PANIC ? "Panic" : "Error";
    int length;
    if (t->name_length) {
        length=snprintf(message,sizeof(message),"[Unobserved %s] task #%" PRIu32 " (",kind,t->id);
        if (length>0 && (size_t)length<sizeof(message)) (void)xrt_io_write(2,message,(size_t)length);
        xrt_diagnostic_write_escaped(t->name,t->name_length);
        length=snprintf(message,sizeof(message),"), result %" PRId64,r.value);
    } else length=snprintf(message,sizeof(message),"[Unobserved %s] task #%" PRIu32
        ", worker %" PRIu32 ", result %" PRId64,kind,t->id,t->start.worker_id,r.value);
    if (length>0 && (size_t)length<sizeof(message)) (void)xrt_io_write(2,message,(size_t)length);
    report_task_source(s,t->start.source_id," at ");
    if (t->name_length && r.kind == XRT_TASK_PANIC) report_task_source(s,r.source_id,"\n    panic at ");
    (void)xrt_io_write(2,"\n",1);
    if (r.kind==XRT_TASK_PANIC && !s->unobserved) {
        ++t->pins;
        s->unobserved=t;
        if (s->multi) xrt_multi_wake_root(s);
    }
}
static void multi_halt_update(XrtSingleScheduler *);
static bool multi_halted(const XrtSingleScheduler *);
static void raise_unobserved(XrtSingleScheduler *s) {
    /* Under MULTI the halt flag follows the unobserved failure. A failure
     * this thread recorded is visible to it; one recorded elsewhere is
     * raised at a later boundary. */
    if (s && s->multi && !multi_halted(s)) return;
    if (xrt_task_dispatch_driving(s) || xrt_execution_tasks()!=s) return;
    xrt_single_lock(s);
    XrtSingleTask *failure=s->unobserved;
    s->unobserved=NULL;
    if (failure && s->multi) multi_halt_update(s);
    xrt_single_unlock(s);
    if (failure) xrt_native_task_check_result(failure->step.result,failure->start.source_id);
}
XR_FUNC void xrt_single_report_shutdown(XrtSingleScheduler *s) {
    xrt_single_lock(s);
    for (size_t b=0; b<s->capacity; ++b)
        for (XrtSingleTask *t=s->buckets[b];t;t=t->hash_next) report_unobserved(s,t);
    xrt_single_unlock(s);
    raise_unobserved(s);
}
/* The last of the owners, the pins and the run retires the task. The run
 * ends with DONE in the life word; whichever of the run and the last
 * release comes second retires. */
XR_FUNC void xrt_single_retire(XrtSingleScheduler *s,XrtSingleTask *t) {
    if (t->owners || t->pins) return;
    if (!(atomic_fetch_or_explicit(&t->life, TASK_LIFE_ORPHAN, memory_order_acq_rel) & TASK_LIFE_DONE)) return;
    report_unobserved(s,t);
    if (t->pins) return;
    XrtSingleTask **link=&s->buckets[t->id % s->capacity];
    while (*link!=t) link=&(*link)->hash_next;
    *link=t->hash_next;
    --s->live;
    destroy(s,t);
}
XR_FUNC XrtManagedStatus xrt_single_retain(XrtSingleScheduler *s, XrtTaskId id) {
    xrt_single_lock(s);
    XrtSingleTask *t=lookup(s,id);
    XrtManagedStatus status = !t || !t->owners ? XRT_MANAGED_ARGUMENT :
        t->owners==UINT32_MAX ? XRT_MANAGED_REFCOUNT : XRT_MANAGED_OK;
    if (status==XRT_MANAGED_OK) ++t->owners;
    xrt_single_unlock(s);
    return status;
}
static void finish(XrtSingleScheduler *, XrtSingleTask *);
static void all_finished(XrtSingleScheduler *, XrtSingleTask *);
static void all_cancel_observation(void *);
static void race_finished(XrtSingleScheduler *, XrtSingleTask *);
static void race_cancel_observation(void *);
static void scope_member_finished(XrtSingleScheduler *, XrtSingleTask *);
static void scope_dispose_all(XrtSingleScheduler *);
static void cancel_wait(XrtSingleScheduler *, XrtSingleTask *);

static XrtManagedStatus release_owner_locked(XrtSingleScheduler *s, XrtTaskId id);
static XrtManagedStatus release_owner(XrtSingleScheduler *s, XrtTaskId id) {
    if (s && s->disposing) return XRT_MANAGED_OK;
    xrt_single_lock(s);
    XrtManagedStatus status=release_owner_locked(s,id);
    xrt_single_unlock(s);
    return status;
}
static XrtManagedStatus release_owner_locked(XrtSingleScheduler *s, XrtTaskId id) {
    XrtSingleTask *t=lookup(s,id);
    if (!t || !t->owners) return XRT_MANAGED_ARGUMENT;
    --t->owners;
    if (!t->owners && t->state==TASK_PROMISE) {
        if (t->registration.promise.revoke == race_cancel_observation ||
            t->registration.promise.revoke == all_cancel_observation ||
            t->registration.promise.revoke == timeout_abandon)
            t->registration.promise.revoke(t->registration.promise.context);
        t->step.result=(XrtTaskResult){.kind=XRT_TASK_CANCELLED};
        finish(s,t);
    } else xrt_single_retire(s,t);
    return XRT_MANAGED_OK;
}
/* A verified exit keeps its original failure. Retirement still reports
 * unrelated failures, but this edge does not raise them. */
XR_FUNC XrtManagedStatus xrt_single_unwind_release(XrtSingleScheduler *s, XrtTaskId id) {
    return release_owner(s,id);
}
XR_FUNC XrtManagedStatus xrt_single_release(XrtSingleScheduler *s, XrtTaskId id) {
    XrtManagedStatus status = release_owner(s,id);
    if (status == XRT_MANAGED_OK && !s->disposing) raise_unobserved(s);
    return status;
}
XR_FUNC XrtManagedStatus xrt_single_poll(XrtSingleScheduler *s, XrtTaskId id, bool *ready, XrtTaskResult *out) {
    xrt_single_lock(s);
    XrtSingleTask *t=lookup(s,id);
    XrtManagedStatus status = !t || !t->owners || !ready || !out ? XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
    if (status==XRT_MANAGED_OK) {
        *ready=t->state==TASK_DONE;
        if (*ready) {
            t->observed=true;
            *out=t->step.result;
        }
    }
    xrt_single_unlock(s);
    return status;
}

static XrtTaskStep invoke(XrtSingleTask *t) {
    t->native_cancel_mask=t->step.cancel_masked;
    const int64_t *arguments=(const int64_t *)(t+1);
    if (t->cancel_requested && !t->cancel_delivered && (!t->step.resume || t->cancel_resume)) {
        t->cancel_delivered = true;
        XrtTaskResult cancellation = {.kind=XRT_TASK_CANCELLED, .source_id=t->cancel_source, .cancel_scope=t->cancel_scope};
        if (t->step.resume) return t->step.resume(t->step.frame,cancellation);
        return (XrtTaskStep){.result=cancellation};
    }
    if (t->step.resume) {
        XrtTaskResult ready={0};
        if (t->dependency) {
            t->dependency->observed=true;
            if (!t->step.completion_only) ready=t->dependency->step.result;
        }
        return t->step.resume(t->step.frame,ready);
    }
    if (t->start.worker) return t->start.worker(t->start.context,t->start.worker_id,arguments,t->argument_count);
    if (t->start.owned) {
        if (t->isolated_scalar) return (XrtTaskStep){.result=scalar_owned_entry(t->start.owned,t->start.context)};
        return t->start.owned(t->start.context);
    }
    if (t->start.native) return t->start.native(arguments,t->argument_count);
    return (XrtTaskStep){.result=scalar_entry(t->start.leaf,arguments,t->argument_count)};
}
/* Marks a task watched: from now on it completes under the scheduler lock,
 * so whoever watches it hears of the completion. Call it under the lock
 * and before testing whether the task is done. */
static void task_watch(XrtSingleTask *t) {
    atomic_fetch_or_explicit(&t->life, TASK_LIFE_WATCHED, memory_order_seq_cst);
}
static XrtManagedStatus register_wait(XrtSingleScheduler *s,XrtSingleTask *t) {
    XrtSingleTask *dep=lookup(s,t->step.wait_for);
    if (!dep || !t->step.resume || (!!t->step.frame != !!t->step.drop_frame)) return XRT_MANAGED_ARGUMENT;
    if (dep->pins==UINT32_MAX) return XRT_MANAGED_REFCOUNT;
    /* Each waiting task has a single outgoing edge. Reject dependency cycles
     * before linking or charging the dependency with another reference. */
    for (XrtSingleTask *at=dep; at; at=at->state==TASK_WAITING ? at->dependency : NULL)
        if (at==t) return XRT_MANAGED_ARGUMENT;
    ++dep->pins;
    t->dependency=dep;
    task_watch(dep);
    if (dep->state==TASK_DONE) {
        xrt_single_wake(s,t);
    } else {
        t->state=TASK_WAITING;
        ++s->suspensions;
        t->wait_previous=dep->waiting_last;
        if (dep->waiting_last) dep->waiting_last->next=t;
        else dep->waiting_first=t;
        dep->waiting_last=t;
        if (t->cancel_requested && !t->cancel_delivered && !t->step.cancel_masked) cancel_wait(s,t);
    }
    return XRT_MANAGED_OK;
}
/* A private wakeup may already have fired while the step was registering. */
static XrtManagedStatus park_step(XrtSingleScheduler *s,XrtSingleTask *t) {
    if (!t->step.resume || (!!t->step.frame != !!t->step.drop_frame)) return XRT_MANAGED_ARGUMENT;
    if (t->wake_pending) {
        xrt_single_clear_park(t);
        xrt_single_wake(s,t);
        return XRT_MANAGED_OK;
    }
    t->state=TASK_PARKED;
    ++s->suspensions;
    if (t->cancel_requested && !t->cancel_delivered && !t->step.cancel_masked) cancel_wait(s,t);
    return XRT_MANAGED_OK;
}
static void multi_finished(XrtSingleScheduler *, const XrtSingleTask *);
/* The part of a completion that touches only the task: it ends with DONE
 * in the state, after the result. */
static void finish_task(XrtSingleScheduler *s,XrtSingleTask *t) {
    task_drop_frame_root(t);
    t->completion_order=atomic_fetch_add_explicit(&s->completions,1u,memory_order_relaxed)+1u;
    t->state=TASK_DONE;
}
/* The rest, under the scheduler lock: watchers, groups and retirement. The
 * run keeps the record alive until DONE reaches the life word at the end,
 * whatever the watchers release meanwhile. */
static void finish_watchers(XrtSingleScheduler *s,XrtSingleTask *t) {
    if (s->multi) multi_finished(s,t);
#if XR_SCHEDULER_TRACE
    scheduler_trace_complete(s,t);
#endif
    binding_clear(s,&t->bindings);
    if (!t->private_event) {
        if (s->races) race_finished(s,t);
        if (s->all_groups) all_finished(s,t);
    }
    if (t->scope) scope_member_finished(s,t);
    XrtSingleTask *waiter=t->waiting_first;
    while (waiter) {
        XrtSingleTask *next=waiter->next;
        waiter->wait_previous=NULL;
        xrt_single_wake(s,waiter);
        waiter=next;
    }
    t->waiting_first=t->waiting_last=NULL;
    atomic_fetch_or_explicit(&t->life,TASK_LIFE_DONE,memory_order_acq_rel);
    xrt_single_retire(s,t);
}
static void finish(XrtSingleScheduler *s,XrtSingleTask *t) {
    finish_task(s,t);
    finish_watchers(s,t);
}
XR_FUNC XrtManagedStatus xrt_single_promise(XrtSingleScheduler *s, XrtTaskId *empty) {
    return submit(s,(TaskStart){0},NULL,0,empty,TASK_ROUTE_WORKER);
}
XR_FUNC void xrt_single_on_wait_cancel(XrtSingleScheduler *s, XrtTaskId id, XrtTaskFrameDrop revoke, void *borrowed) {
    xrt_single_lock(s);
    XrtSingleTask *promise=lookup(s,id);
    XR_CHECK(promise && (promise->state==TASK_PROMISE || promise->state==TASK_DONE),
        "private wakeup registration requires its promise");
    if (promise->state!=TASK_DONE) {
        XR_CHECK(!promise->registration.promise.revoke && revoke, "private wakeup has a single revocation callback");
        promise->registration.promise.revoke=revoke;
        promise->registration.promise.context=borrowed;
    }
    xrt_single_unlock(s);
}
XR_FUNC void xrt_single_close_wait(XrtSingleScheduler *s,XrtTaskId id) {
    xrt_single_lock(s);
    XrtSingleTask *promise=lookup(s,id);
    if (promise && promise->state==TASK_PROMISE)
        (void)xrt_single_resolve(s,id,(XrtTaskResult){.kind=XRT_TASK_CANCELLED});
    xrt_single_unlock(s);
}
static XrtManagedStatus promise_copy_result(XrtSingleTask *t, XrtTaskResult *result) {
    if ((unsigned)result->kind > XRT_TASK_ARRAY_I64 ||
        (xrt_task_managed_kind(result->kind) && (!result->managed || result->failure))) return XRT_MANAGED_ARGUMENT;
    if (result->failure) {
        if (!xrt_execution_failure_copy(result->failure,&t->failure)) return XRT_MANAGED_REFCOUNT;
        result->failure = &t->failure;
    }
    if (xrt_task_managed_kind(result->kind) && !xrt_managed_retain(result->managed)) return XRT_MANAGED_REFCOUNT;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus task_result_publish(const XrtSingleScheduler *s, const XrtTaskResult *result) {
    if (s->requested_workers < 2) return XRT_MANAGED_OK;
    if (xrt_task_managed_kind(result->kind)) return xrt_managed_publish(s->billing, result->managed);
    if (result->failure && result->failure->kind == XRT_FAILURE_MESSAGE_PANIC)
        return xrt_managed_publish(s->billing, result->failure->detail.message.message);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus resolve_promise(XrtSingleScheduler *s, XrtTaskId id, XrtTaskResult result, bool timeout_expired) {
    XrtSingleTask *t=lookup(s,id);
    if (!t || !t->owners || t->state!=TASK_PROMISE) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status=promise_copy_result(t,&result);
    if (status!=XRT_MANAGED_OK) return status;
    status = task_result_publish(s, &result);
    if (status != XRT_MANAGED_OK) {
        if (xrt_task_managed_kind(result.kind)) xrt_managed_drop(result.managed);
        xrt_execution_failure_drop(&t->failure);
        return status;
    }
    t->registration.promise.revoke=NULL;
    t->registration.promise.timeout_expired=timeout_expired;
    t->step.result=result;
    finish(s,t);
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_single_resolve(XrtSingleScheduler *s, XrtTaskId id, XrtTaskResult result) {
    xrt_single_lock(s);
    XrtManagedStatus status=resolve_promise(s,id,result,false);
    xrt_single_unlock(s);
    return status;
}
typedef struct XrtTaskFailureSnapshot {
    XrtManagedHeader header;
    XrtTaskResult result;
    XrtExecutionFailure failure;
} XrtTaskFailureSnapshot;
static void task_failure_snapshot_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    xrt_execution_failure_drop(&((XrtTaskFailureSnapshot *)owner)->failure);
}
/* A panic message may be an immortal literal of the execution. */
static XrtManagedStatus task_failure_snapshot_thaw(XrtManagedHeader *owner, void *context) {
    (void)context;
    XrtExecutionFailure *failure = &((XrtTaskFailureSnapshot *)owner)->failure;
    return failure->kind == XRT_FAILURE_MESSAGE_PANIC ? xrt_managed_thaw(&failure->detail.message.message) :
        XRT_MANAGED_OK;
}
static const XrtRuntimeTypeSpec task_failure_snapshot_type = {
    .fixed_size=sizeof(XrtTaskFailureSnapshot), .alignment=_Alignof(XrtTaskFailureSnapshot),
    .capacity_offset=SIZE_MAX, .drop_payload=task_failure_snapshot_drop, .thaw_payload=task_failure_snapshot_thaw
};
XR_FUNC const XrtTaskResult *xrt_task_failure_snapshot_borrow(const XrtManagedHeader *owner) {
    return xrt_managed_layout_matches_static(owner, &task_failure_snapshot_type) ?
        &((const XrtTaskFailureSnapshot *)owner)->result : NULL;
}
XR_FUNC XrtManagedStatus xrt_task_failure_snapshot(XrtSingleScheduler *s, XrtTaskResult result, XrtManagedHeader **empty) {
    if (!empty || *empty || (result.kind != XRT_TASK_ERROR && result.kind != XRT_TASK_PANIC))
        return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = prepare(s);
    if (status != XRT_MANAGED_OK) return status;
    xrt_single_lock(s);
    if (!s->failure_snapshot_ops) {
        XrtRuntimeTypePlan *plan = NULL;
        status = xrt_runtime_type_plan_new(s->billing, &task_failure_snapshot_type, &plan);
        if (status == XRT_MANAGED_OK) {
            status = xrt_managed_ops_bind(s->billing, plan, &s->failure_snapshot_ops);
            xrt_runtime_type_plan_drop(plan);
        }
    }
    xrt_single_unlock(s);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(s->failure_snapshot_ops, sizeof(XrtTaskFailureSnapshot), &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskFailureSnapshot *snapshot = (XrtTaskFailureSnapshot *)pending.value;
    if (result.failure) {
        if (!xrt_execution_failure_copy(result.failure, &snapshot->failure)) {
            xrt_managed_abort(&pending);
            return XRT_MANAGED_REFCOUNT;
        }
        result.failure = &snapshot->failure;
    }
    snapshot->result = result;
    status = xrt_managed_commit(&pending, empty);
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    return status;
}
/* Receive the governed Success, Error, Panic and Cancelled arms. Validate the
 * physical row before publishing a tag or writing a pointer into its payload. */
XR_FUNC bool xrt_task_observation_shape(const XrtValueImage *image, uint32_t optional, XrtValueKind *success_kind) {
    if (!image || !image->types || !optional || optional > image->type_count) return false;
    const XrtValueImageType *outer = &image->types[optional - 1];
    if (outer->kind != XRT_VALUE_NULLABLE || !outer->dynamic_owners || !outer->nullable_element ||
        outer->nullable_element >= optional || outer->nullable_tag >= outer->size || outer->nullable_payload > outer->size)
        return false;
    const XrtValueImageType *sum = &image->types[outer->nullable_element - 1];
    if (sum->kind != XRT_VALUE_SUM || !sum->dynamic_owners || sum->size > outer->size - outer->nullable_payload ||
        sum->sum_tag_size != 1 || sum->sum_tag >= sum->size || sum->variant_count != 4 || sum->field_count != 3 ||
        !image->slots || !image->variants || sum->first_variant > image->variant_count ||
        image->variant_count - sum->first_variant < 4 || sum->first_field > image->slot_count ||
        image->slot_count - sum->first_field < 3) return false;
    for (unsigned i = 0; i < 4; ++i) {
        const XrtValueImageVariant *variant = &image->variants[sum->first_variant + i];
        if (variant->first_field != i || variant->field_count != (i < 3 ? 1u : 0u)) return false;
        if (i == 3) continue;
        const XrtValueImageSlot *field = &image->slots[sum->first_field + i];
        if (!field->type || field->type >= outer->nullable_element || field->offset > sum->size) return false;
        const XrtValueImageType *leaf = &image->types[field->type - 1];
        if (leaf->size > sum->size - field->offset ||
            (i == 0 ? (leaf->kind != XRT_VALUE_I64 && leaf->kind != XRT_VALUE_STRING && leaf->kind != XRT_VALUE_ARRAY_I64) :
                leaf->kind != (i == 1 ? XRT_VALUE_ERASED_ERROR : XRT_VALUE_PANIC_INFO)) ||
            leaf->size != (leaf->kind == XRT_VALUE_I64 ? sizeof(int64_t) : sizeof(void *))) return false;
    }
    if (success_kind) *success_kind = image->types[image->slots[sum->first_field].type - 1].kind;
    return true;
}
XR_FUNC XrtManagedStatus xrt_single_poll_into(XrtSingleScheduler *s, XrtTaskId id, const XrtValueImage *image,
    uint32_t optional, const XrtValuePlan *plan, void *destination) {
    XrtValueKind success_kind = XRT_VALUE_UNIT;
    if (!plan || !destination || !xrt_task_observation_shape(image, optional, &success_kind)) return XRT_MANAGED_ARGUMENT;
    bool ready = false;
    XrtTaskResult result = {0};
    XrtManagedStatus status = xrt_single_poll(s, id, &ready, &result);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValueImageType *outer = &image->types[optional - 1];
    const XrtValueImageType *sum = &image->types[outer->nullable_element - 1];
    const XrtValueImageSlot *slots = image->slots + sum->first_field;
    XrtManagedHeader *owner = NULL;
    uint8_t tag = 0;
    if (ready) {
        switch (result.kind) {
        case XRT_TASK_VALUE:
            if (success_kind != XRT_VALUE_I64) return XRT_MANAGED_ARGUMENT;
            break;
        case XRT_TASK_STRING: case XRT_TASK_ARRAY_I64:
            if (success_kind != (result.kind == XRT_TASK_STRING ? XRT_VALUE_STRING : XRT_VALUE_ARRAY_I64) ||
                !result.managed) return XRT_MANAGED_ARGUMENT;
            if (!xrt_managed_retain(result.managed)) return XRT_MANAGED_REFCOUNT;
            owner = result.managed;
            break;
        case XRT_TASK_ERROR: case XRT_TASK_PANIC:
            status = xrt_task_failure_snapshot(s, result, &owner);
            if (status != XRT_MANAGED_OK) return status;
            tag = result.kind == XRT_TASK_ERROR ? XR_XIR_TASK_RESULT_ERROR : XR_XIR_TASK_RESULT_PANIC;
            break;
        case XRT_TASK_CANCELLED: tag = XR_XIR_TASK_RESULT_CANCELLED; break;
        default: return XRT_MANAGED_ARGUMENT;
        }
    }
    xrt_value_drop(plan, destination);
    if (!ready) return XRT_MANAGED_OK;
    unsigned char *row = destination, *payload = row + outer->nullable_payload;
    if (owner) memcpy(payload + slots[tag].offset, &owner, sizeof(owner));
    else if (result.kind == XRT_TASK_VALUE) memcpy(payload + slots[tag].offset, &result.value, sizeof(result.value));
    payload[sum->sum_tag] = tag;
    row[outer->nullable_tag] = 1;
    return XRT_MANAGED_OK;
}
XR_FUNC XrtTaskResult xrt_task_failure_result(const XrtExecutionFailure *failure) {
    bool cancelled = failure->kind == XRT_FAILURE_VALUE && failure->detail.value.status == XR_XIR_VALUE_CANCELLED;
    XrtTaskResult result = {.kind=cancelled ? XRT_TASK_CANCELLED : XRT_TASK_PANIC, .failure=failure};
    if (failure->kind == XRT_FAILURE_TYPED_PANIC || failure->kind == XRT_FAILURE_NULL_UNWRAP) {
        result.value = failure->detail.panic.code;
        result.source_id = failure->detail.panic.source_id;
    } else if (failure->kind == XRT_FAILURE_MESSAGE_PANIC) {
        result.value = failure->detail.message.code;
        result.source_id = failure->detail.message.source_id;
    } else if (failure->kind == XRT_FAILURE_VALUE) {
        result.source_id = failure->detail.value.source_id;
        result.cancel_scope = failure->detail.value.cancel_scope;
    }
    return result;
}

/* A running step leaves the task's previous step and dependency in place, so
 * the driving loop's landing pad can settle a failed step from the task alone. */
static void step_end(XrtSingleScheduler *s,XrtSingleTask *t,const XrtTaskStep *next) {
    XrtSingleTask *previous_dependency=t->dependency;
    void *previous_frame=t->step.frame;
    XrtTaskFrameDrop previous_drop=t->step.drop_frame;
    t->dependency=NULL;
    t->cancel_resume=false;
    t->step=*next;
    drop_start_context(&t->start);
    if (next->wait_for!=XRT_TASK_PARKED) xrt_single_clear_park(t);
    if (next->wait_for==XRT_TASK_PARKED) s->fault=park_step(s,t);
    else if (next->wait_for) s->fault=register_wait(s,t);
    else if (next->resume || next->frame || next->drop_frame || (unsigned)next->result.kind>XRT_TASK_ARRAY_I64 ||
        (xrt_task_managed_kind(next->result.kind) && (!next->result.managed || next->result.failure)))
        s->fault=XRT_MANAGED_ARGUMENT;
    if (previous_drop && (previous_frame!=next->frame || previous_drop!=next->drop_frame))
        previous_drop(previous_frame);
    if (previous_dependency) {
        --previous_dependency->pins;
        xrt_single_retire(s,previous_dependency);
    }
    if (!next->wait_for && s->fault == XRT_MANAGED_OK) {
        XrtManagedStatus published = task_result_publish(s, &t->step.result);
        if (published == XRT_MANAGED_OK) finish(s,t);
        else s->fault = published;
    }
}
/* Under MULTI a step that ends a plain task nobody watches finishes it
 * without the scheduler lock: no group, scope, waiter, frame, binding or
 * dependency is involved. Returns false when the step needs the locked
 * path; a watcher that arrives meanwhile sends only the watcher half there. */
static bool step_end_unwatched(XrtSingleScheduler *s,XrtSingleTask *t,const XrtTaskStep *next) {
#if XR_SCHEDULER_TRACE
    (void)s; (void)t; (void)next;
    return false;
#else
    XrtTaskResultKind kind=next->result.kind;
    if (next->wait_for || next->resume || next->frame || next->drop_frame || next->result.failure ||
        (unsigned)kind>XRT_TASK_ARRAY_I64 || kind==XRT_TASK_ERROR || kind==XRT_TASK_PANIC ||
        kind==XRT_TASK_CANCELLED || (xrt_task_managed_kind(kind) && !next->result.managed) ||
        t->dependency || t->step.drop_frame || t->start.drop_context || t->bindings || t->private_event ||
        s->fault!=XRT_MANAGED_OK || atomic_load_explicit(&t->life,memory_order_relaxed))
        return false;
    t->cancel_resume=false;
    t->step=*next;
    XrtManagedStatus published=task_result_publish(s,&t->step.result);
    if (published!=XRT_MANAGED_OK) {
        xrt_single_lock(s);
        s->fault=published;
        xrt_single_unlock(s);
        return true;
    }
    finish_task(s,t);
    uint8_t clear=0;
    if (atomic_compare_exchange_strong_explicit(&t->life,&clear,TASK_LIFE_DONE,memory_order_acq_rel,
            memory_order_acquire))
        return true;
    xrt_single_lock(s);
    finish_watchers(s,t);
    xrt_single_unlock(s);
    return true;
#endif
}
/* Steps run without a landing pad of their own; the driving loop holds one. */
static XrtSingleTask *claim_ready(XrtSingleTask **first, XrtSingleTask **last) {
    XrtSingleTask *t=*first;
    *first=t->next;
    if (!*first) *last=NULL;
    t->state=TASK_RUNNING;
    atomic_store_explicit(&t->started,true,memory_order_relaxed);
    t->next=NULL;
    return t;
}

static void multi_acquire_serial(XrtMultiRuntime *);
static void multi_release_serial(XrtMultiRuntime *);
/* Under MULTI the caller does not hold the scheduler lock: the step runs
 * without it and settles under it unless it finishes unwatched. Every task
 * then owns its native frame chain, so a continuation can resume on any
 * runner. */
static void run_one(XrtSingleScheduler *s, XrtSingleTask *t) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    XR_CHECK(dispatch && !dispatch->task, "a dispatch enters one ordinary task at a time");
    dispatch->task = t;
#if XR_SCHEDULER_TRACE
    scheduler_trace_start(scheduler_trace_row(s, t->id), false);
#endif
    /* Choose at entry: a parked native continuation can name its frame root
     * when another worker resumes it. VM children bind their own value root. */
    if (s->multi && !t->isolated_scalar) t->own_frame_root = true;
    if (t->own_frame_root) XR_CHECK(!xrt_value_frame_root_bind(&t->frame_root),
        "ordinary task steps do not nest the scheduler drive");
    XR_CHECK(!xrt_single_lock_depth(s), "a step starts outside every scheduler operation");
    bool serial = s->multi && s->serial_tasks && !t->isolated_scalar;
    if (serial) multi_acquire_serial(s->multi);
    XrtTaskStep next=invoke(t);
    if (serial) multi_release_serial(s->multi);
    if (t->own_frame_root) XR_CHECK(xrt_value_frame_root_bind(NULL) == &t->frame_root,
        "a task step restores its native frame binding");
    dispatch->task = NULL;
    if (next.result.failure) {
        /* A continuation can propagate the dependency's borrowed failure. */
        if (!xrt_execution_failure_copy(next.result.failure,&t->failure)) s->fault=XRT_MANAGED_REFCOUNT;
        next.result.failure=&t->failure;
    }
    if (s->multi && step_end_unwatched(s,t,&next)) return;
    xrt_single_lock(s);
    step_end(s,t,&next);
    xrt_single_unlock(s);
}
/* A failure reached the driving loop's landing pad. The running task, if any,
 * takes it as its result and driving goes on; anything else leaves. */
static bool task_caught(XrtSingleScheduler *s,XrtExecutionFailure *failure) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    XR_CHECK(dispatch, "task recovery belongs to the active dispatch");
    XrtSingleTask *t = dispatch->task;
    if (t && t->own_frame_root) {
        XR_CHECK(xrt_managed_frame_unwind(t->frame_root,NULL) == XRT_MANAGED_OK,
            "task failure unwinds only the task's own native frame chain");
        XR_CHECK(xrt_value_frame_root_bind(NULL) == &t->frame_root,
            "failed task steps restore the native frame binding");
    }
    dispatch->task = NULL;
    /* A failed host rollback has a single receiver on the execution binding;
     * it must leave this execution with that receiver intact. */
    if (!t || failure->kind==XRT_FAILURE_TEMP) return false;
    t->failure=*failure;
    *failure=(XrtExecutionFailure){0};
    step_end(s,t,&(XrtTaskStep){.result=xrt_task_failure_result(&t->failure)});
    return true;
}
static void multi_blocking_enter(XrtSingleScheduler *, XrtBlockingCall *);
static void multi_blocking_leave(XrtBlockingCall *);
#include "xnative_blocking.inc.c"
#include "xnative_multi.inc.c"

static int64_t package_call_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id,
    XrtBlockingPolicy policy) {
    XR_CHECK(bridge, "A package C call requires a typed bridge");
    XrtBlockingCall call = {.operation = "extern C", .policy = policy, .source_id = source_id};
    xrt_blocking_enter(&call);
    int64_t result = bridge(value);
    xrt_blocking_leave(&call);
    xrt_blocking_rethrow();
    return result;
}
XRAY_API int64_t xrt_package_call_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id) {
    return package_call_i64(bridge, value, source_id, XRT_BLOCKING_EXTERN_MAY);
}
XRAY_API int64_t xrt_package_call_blocking_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id) {
    return package_call_i64(bridge, value, source_id, XRT_BLOCKING_EXTERN_EAGER);
}
/* Callbacks and frame release run under a drive guard even when entered
 * directly from the root. The landing pad bounds the temporary binding. */
static bool guarded_drive_callback(XrtSingleScheduler *s, XrtSynchronousRoot body, void *context,
    XrtExecutionFailure *failure) {
    XrtTaskDispatch root = {.scheduler=s};
    XrtTaskDispatch *previous = xrt_task_dispatch;
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    if (!dispatch) xrt_task_dispatch = dispatch = &root;
    bool was_driving = dispatch->driving;
    dispatch->driving = true;
    bool completed = xrt_execution_task_guard(body,context,failure);
    dispatch->driving = was_driving;
    xrt_task_dispatch = previous;
    return completed;
}
#include "xnative_main_host.inc.c"
#include "xnative_main_callback.inc.c"
/* With root set, drive until the parked root is woken instead of a task. */
static bool drive_done(const XrtSingleScheduler *s,const XrtSingleTask *until,bool root) {
    return root ? s->root_woken : until && until->state==TASK_DONE;
}
/* Kept out of the driving loop, whose common turn has no unobserved panic. */
static XR_NOINLINE bool bound_here(const XrtSingleScheduler *s) {
    return xrt_execution_tasks()==s;
}
static XrtManagedStatus drive_single_tasks(XrtSingleScheduler *s,XrtSingleTask *until,bool root) {
    while (s->fault==XRT_MANAGED_OK && !drive_done(s,until,root)) {
        bool host_wait = blocking_pending(s);
        if (host_wait && blocking_pause(s,true)) continue;
        if (s->timers && xrt_single_timer_pending(s)) xrt_single_timer_step(s, !s->first && !host_wait);
        if (drive_done(s,until,root)) break;
        if (!s->first) {
            if (host_wait && blocking_pause(s,false)) continue;
            if (s->timers && xrt_single_timer_pending(s)) continue;
            break;
        }
        run_one(s,claim_ready(&s->first,&s->last));
        if (s->unobserved && bound_here(s)) break;
    }
    return s->fault;
}
static XrtManagedStatus drive_main_tasks(XrtSingleScheduler *s,XrtSingleTask *until,bool root) {
    XR_CHECK(s->main_thread == xr_thread_current_id(),"only the attached entry drives main-domain tasks");
    bool ran_main = false;
    while (s->fault==XRT_MANAGED_OK && !s->unobserved && !drive_done(s,until,root)) {
        bool host_wait = blocking_pending(s);
        if (host_wait && blocking_pause(s,true)) continue;
        bool timers = xrt_single_timer_pending(s);
        if (timers) xrt_single_timer_step(s,!s->main_first && !s->first && !host_wait);
        if (drive_done(s,until,root) || s->fault!=XRT_MANAGED_OK) break;
        if (s->main_first && (!ran_main || !s->first)) {
            run_one(s,claim_ready(&s->main_first,&s->main_last));
            ran_main = true;
        } else if (s->first) {
            XrtManagedStatus status = blocking_background_turn(s);
            if (status != XRT_MANAGED_OK) s->fault = status;
            ran_main = false;
        } else if (host_wait && blocking_pause(s,false)) continue;
        else if (!xrt_single_timer_pending(s)) break;
    }
    return s->fault;
}

static XrtManagedStatus drive_tasks(XrtSingleScheduler *s,XrtSingleTask *until,bool root) {
    if (s->multi) return multi_drive(s,until,root);
    if (s->main_thread) return drive_main_tasks(s,until,root);
    return drive_single_tasks(s,until,root);
}
XR_FUNC bool xrt_single_has_runnable(const XrtSingleScheduler *s) {
    if (s->multi) {
        xrt_single_lock(s);
        bool runnable = multi_has_runnable((XrtSingleScheduler *)s);
        xrt_single_unlock(s);
        return runnable;
    }
    /* A sleeping task still has to reach its terminal state. */
    return s->first || s->main_first || blocking_pending(s) || xrt_single_timer_pending(s);
}
typedef struct Drive {
    XrtSingleScheduler *scheduler;
    XrtSingleTask *until;
    XrtTaskDispatch *previous_dispatch;
    bool root;
    XrtManagedStatus status;
    XrtExecutionFailure failure;
} Drive;
static void drive_body(void *context) {
    Drive *d=context;
    d->status=drive_tasks(d->scheduler,d->until,d->root);
}
static bool drive_caught(void *context,XrtExecutionFailure *failure) {
    Drive *d=context;
    if (scheduler_task_caught(d->scheduler,failure)) return true;
    xrt_task_dispatch = d->previous_dispatch;
    return false;
}
static XrtManagedStatus drive(XrtSingleScheduler *s,XrtSingleTask *until,bool root) {
    if (!s || xrt_task_dispatch_driving(s) || s->disposing) return XRT_MANAGED_ARGUMENT;
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true};
    Drive d={.scheduler=s,.until=until,.previous_dispatch=xrt_task_dispatch,.root=root};
    xrt_task_dispatch = &dispatch;
    xrt_execution_loop(drive_body,drive_caught,&d,&d.failure);
    xrt_task_dispatch = d.previous_dispatch;
    raise_unobserved(s);
    if (d.status!=XRT_MANAGED_OK) return d.status;
    xrt_single_lock(s);
    XrtManagedStatus status = (until || root) && !drive_done(s,until,root) && s->fault==XRT_MANAGED_OK ?
        XRT_MANAGED_ARGUMENT : s->fault;
    xrt_single_unlock(s);
    return status;
}
XR_FUNC XrtManagedStatus xrt_single_await(XrtSingleScheduler *s,XrtTaskId id,XrtTaskResult *out) {
    if (id==XRT_TASK_PARKED) {
        if (!out) return XRT_MANAGED_ARGUMENT;
        XrtManagedStatus status=drive(s,NULL,true);
        if (status==XRT_MANAGED_OK) *out=(XrtTaskResult){0};
        return status;
    }
    xrt_single_lock(s);
    XrtSingleTask *t=lookup(s,id);
    XrtManagedStatus status = !t || !t->owners || !out ? XRT_MANAGED_ARGUMENT :
        t->pins==UINT32_MAX ? XRT_MANAGED_REFCOUNT : XRT_MANAGED_OK;
    /* A finished task needs no drive. */
    if (status==XRT_MANAGED_OK && t->state==TASK_DONE && !s->unobserved && s->fault==XRT_MANAGED_OK &&
        !xrt_task_dispatch_driving(s)) {
        t->observed=true;
        *out=t->step.result;
        xrt_single_unlock(s);
        return XRT_MANAGED_OK;
    }
    if (status==XRT_MANAGED_OK) ++t->pins;
    xrt_single_unlock(s);
    if (status!=XRT_MANAGED_OK) return status;
    status=drive(s,t,false);
    xrt_single_lock(s);
    if (status==XRT_MANAGED_OK) {
        t->observed=true;
        *out=t->step.result;
    }
    --t->pins;
    xrt_single_retire(s,t);
    xrt_single_unlock(s);
    return status;
}
XR_FUNC XrtManagedStatus xrt_single_drain(XrtSingleScheduler *s) {
    return drive(s,NULL,false);
}
XRAY_API void xrt_native_task_frame_free(void *frame) {
    if (!frame) return;
    XrtTaskFrame *record=(XrtTaskFrame *)frame-1;
    XrtSingleScheduler *owner=record->info.owner;
    xrt_single_lock(owner);
    if (record->info.previous) record->info.previous->info.next=record->info.next;
    else owner->frames=record->info.next;
    if (record->info.next) record->info.next->info.previous=record->info.previous;
    xrt_single_unlock(owner);
    xrt_managed_metadata_free(owner->billing,record,record->info.size);
}
XR_FUNC XrtManagedStatus xrt_single_frame_allocate(XrtSingleScheduler *s, size_t size, void **empty) {
    if (!s || !empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status=prepare(s);
    if (status==XRT_MANAGED_OK && (!size || size>SIZE_MAX-sizeof(XrtTaskFrame))) status=XRT_MANAGED_OVERFLOW;
    void *block=NULL;
    if (status==XRT_MANAGED_OK) status=xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskFrame)+size,&block);
    if (status!=XRT_MANAGED_OK) return status;
    XrtTaskFrame *frame=block;
    memset(frame+1,0,size);
    xrt_single_lock(s);
    *frame=(XrtTaskFrame){.info={.owner=s,.next=s->frames,.size=sizeof(XrtTaskFrame)+size}};
    if (s->frames) s->frames->info.previous=frame;
    s->frames=frame;
    xrt_single_unlock(s);
    *empty = frame + 1;
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_native_task_frame_allocate_checked(size_t size, void **empty) {
    return xrt_single_frame_allocate(xrt_execution_tasks(), size, empty);
}
XRAY_API void *xrt_native_task_frame_allocate(size_t size,uint32_t source) {
    void *frame = NULL;
    XrtManagedStatus status = xrt_native_task_frame_allocate_checked(size, &frame);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    return frame;
}
#include "xnative_task_array.inc.c"
#include "xnative_task_first.inc.c"
#include "xnative_task_timeout.inc.c"
#include "xnative_task_all.inc.c"

XR_FUNC void xrt_single_dispose(XrtSingleScheduler *s) {
    if (!s || s->disposing) return;
    multi_dispose(s);
    blocking_dispose(s);
    s->disposing=true;
    task_array_detach(s);
    while (s->races) race_drop(s,&s->races);
    xrt_managed_ops_drop(s->failure_snapshot_ops);
    s->failure_snapshot_ops = NULL;
    while (s->all_groups) all_drop(s,&s->all_groups);
    xrt_single_timer_dispose(s);
    for (size_t b=0;b<s->capacity;++b) {
        XrtSingleTask *t=s->buckets[b];
        while (t) {
            XrtSingleTask *next=t->hash_next;
            destroy(s,t);
            t=next;
        }
    }
    binding_clear(s,&s->root_bindings);
    scope_dispose_all(s);
    xrt_metadata_spare_dispose(s->billing, &s->event_record);
    xrt_metadata_spare_dispose(s->billing, &s->channel_promise);
    xrt_metadata_pool_dispose(s->billing, &s->channel_waits);
    while (s->frames) xrt_native_task_frame_free(s->frames+1);
    if (s->buckets) xrt_managed_metadata_free(s->billing,s->buckets,s->capacity*sizeof(*s->buckets));
#if XR_SCHEDULER_TRACE
    scheduler_trace_dispose(s);
#endif
    *s=(XrtSingleScheduler){0};
}
static void check_status(XrtManagedStatus status,uint32_t source) {
    if (status!=XRT_MANAGED_OK) xrt_native_managed_failure(status,source);
}
static XrtTaskId native_spawn(TaskStart start,const int64_t *args,uint32_t count,uint32_t source,TaskRoute route) {
    XrtTaskId id=0;
    if (!start.leaf && !start.native) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    check_status(submit(xrt_execution_tasks(),start,args,count,&id,route),source);
    return id;
}
XRAY_API XrtTaskId xrt_native_task_spawn(XrtNativeTaskWorker worker,const int64_t *args,uint32_t count,uint32_t source) {
    return native_spawn((TaskStart){.leaf=worker,.source_id=source},args,count,source,TASK_ROUTE_WORKER);
}
XRAY_API XrtTaskId xrt_native_task_spawn_scalar(XrtNativeTaskWorker worker,const int64_t *args,uint32_t count,uint32_t source) {
    return native_spawn((TaskStart){.leaf=worker,.source_id=source},args,count,source,TASK_ROUTE_SCALAR);
}
XRAY_API XrtTaskId xrt_native_task_spawn_step(XrtNativeTaskStart worker,const int64_t *args,uint32_t count,uint32_t source) {
    return native_spawn((TaskStart){.native=worker,.source_id=source},args,count,source,TASK_ROUTE_WORKER);
}
XRAY_API XrtTaskId xrt_native_task_spawn_owned(XrtNativeTaskOwnedStart worker, void *context,
    XrtTaskFrameDrop drop, uint32_t source) {
    XrtTaskId id=0;
    check_status(xrt_single_spawn_owned(xrt_execution_tasks(),worker,context,drop,0,source,&id),source);
    return id;
}
XRAY_API XrtTaskId xrt_native_task_spawn_main(XrtNativeTaskWorker worker,const int64_t *args,uint32_t count,uint32_t source) {
    return native_spawn((TaskStart){.leaf=worker,.source_id=source},args,count,source,TASK_ROUTE_MAIN);
}
XRAY_API XrtTaskId xrt_native_task_spawn_main_step(XrtNativeTaskStart worker,const int64_t *args,uint32_t count,uint32_t source) {
    return native_spawn((TaskStart){.native=worker,.source_id=source},args,count,source,TASK_ROUTE_MAIN);
}
XRAY_API XrtTaskId xrt_native_task_spawn_main_owned(XrtNativeTaskOwnedStart worker,void *context,
    XrtTaskFrameDrop drop,uint32_t source) {
    XrtTaskId id=0;
    check_status(xrt_single_spawn_main_owned(xrt_execution_tasks(),worker,context,drop,0,source,&id),source);
    return id;
}
/* Another runner can already have claimed the task, so it is found by id. */
XRAY_API void xrt_native_task_name(XrtTaskId id, const char *bytes, uint32_t length) {
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    xrt_single_lock(scheduler);
    XrtSingleTask *task = lookup(scheduler,id);
    XR_CHECK(task && !task->private_event && bytes && length, "name belongs to a just-submitted worker");
    task->name = bytes;
    task->name_length = length;
    xrt_single_unlock(scheduler);
}
XRAY_API void xrt_native_task_cancel(XrtTaskId id,uint32_t source) {
    check_status(xrt_single_cancel(xrt_execution_tasks(),id,source),source);
}
XRAY_API XrtManagedHeader *xrt_native_task_local_lookup(XrtManagedHeader *key) {
    return xrt_single_binding_lookup(xrt_execution_tasks(),key);
}
XRAY_API void xrt_native_task_local_push(XrtManagedHeader *key,XrtManagedHeader *box,uint32_t source) {
    check_status(xrt_single_binding_push(xrt_execution_tasks(),key,box),source);
}
XRAY_API void xrt_native_task_local_pop(uint32_t source) {
    check_status(xrt_single_binding_pop(xrt_execution_tasks()),source);
}
XRAY_API void xrt_native_task_retain(XrtTaskId id,uint32_t source) {
    check_status(xrt_single_retain(xrt_execution_tasks(),id),source);
}
XRAY_API void xrt_native_task_release(XrtTaskId id,uint32_t source) {
    check_status(xrt_single_release(xrt_execution_tasks(),id),source);
}
XRAY_API void xrt_native_task_unwind_release(XrtTaskId id,uint32_t source) {
    check_status(xrt_single_unwind_release(xrt_execution_tasks(),id),source);
}
XRAY_API void xrt_native_task_check_result(XrtTaskResult result,uint32_t source) {
    if (result.kind == XRT_TASK_CANCELLED) {
        XrtSingleTask *t = xrt_task_current(xrt_execution_tasks());
        if (t && t->unwinding_cancel)
            result = (XrtTaskResult){.kind=XRT_TASK_CANCELLED, .source_id=t->cancel_source,
                .cancel_scope=t->cancel_scope};
    }
    if (result.failure) {
        XrtExecutionFailure owned={0};
        if (!xrt_execution_failure_copy(result.failure,&owned)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT,source);
        xrt_execution_rethrow_take(&owned);
    }
    if (result.kind==XRT_TASK_PANIC) xrt_typed_panic((uint32_t)result.value,result.source_id);
    if (result.kind==XRT_TASK_CANCELLED)
        xrt_value_failure_publish((XrtValueFailure){.status=XR_XIR_VALUE_CANCELLED,
            .source_id=result.source_id ? result.source_id : source,.cancel_scope=result.cancel_scope});
}
XRAY_API void xrt_native_task_take_managed(XrtTaskResult result, XrtTaskResultKind expected, XrtManagedFrame *frame, size_t slot, uint32_t source) {
    if (!xrt_task_managed_kind(expected) || result.kind != expected || !result.managed) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtManagedStatus status = xrt_managed_slot_replace(frame, slot, &result.managed);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(result.managed);
        xrt_native_managed_failure(status, source);
    }
}
XRAY_API void xrt_native_task_copy_managed(XrtTaskResult result, XrtTaskResultKind expected, XrtManagedFrame *frame, size_t slot, uint32_t source) {
    if (!xrt_task_managed_kind(expected) || result.kind != expected || !result.managed) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    if (!xrt_managed_retain(result.managed)) xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, source);
    xrt_native_task_take_managed(result, expected, frame, slot, source);
}
XRAY_API void xrt_native_task_take_string(XrtTaskResult result, XrtManagedFrame *frame, size_t slot, uint32_t source) {
    xrt_native_task_take_managed(result, XRT_TASK_STRING, frame, slot, source);
}
XRAY_API void xrt_native_task_copy_string(XrtTaskResult result, XrtManagedFrame *frame, size_t slot, uint32_t source) {
    xrt_native_task_copy_managed(result, XRT_TASK_STRING, frame, slot, source);
}
XRAY_API bool xrt_native_task_is_ready(XrtTaskId id, uint32_t source) {
    bool ready = false;
    XrtTaskResult result = {0};
    check_status(xrt_single_poll(xrt_execution_tasks(), id, &ready, &result), source);
    return ready;
}
XRAY_API bool xrt_native_task_try_ready(XrtTaskId id,XrtTaskResult *out,uint32_t source) {
    bool ready=false;
    check_status(xrt_single_poll(xrt_execution_tasks(),id,&ready,out),source);
    if (ready) xrt_native_task_check_result(*out,source);
    return ready;
}
XRAY_API bool xrt_native_task_await_probe(XrtTaskId id, XrtTaskResult *out, uint32_t source) {
    XrtSingleScheduler *scheduler = xrt_execution_tasks();
    bool ready = false;
    if (scheduler && !xrt_single_cancel_masked(scheduler) && xrt_native_task_take_cancel(source, out)) return true;
    check_status(xrt_single_poll(scheduler, id, &ready, out), source);
    return ready;
}

typedef struct TaskAwaitFailure { XrtTaskResult result; uint32_t source; } TaskAwaitFailure;
static void task_await_failure(void *context) {
    const TaskAwaitFailure *failure = context;
    xrt_native_task_check_result(failure->result, failure->source);
}

_Noreturn XRAY_API void xrt_native_task_await_raise(XrtTaskId id, XrtTaskResult result, uint32_t source) {
    TaskAwaitFailure pending = {result, source};
    XrtExecutionFailure failure = {0};
    /* Acquire the actual failure before the last handle retires its producer. */
    if (xrt_execution_task_guard(task_await_failure, &pending, &failure))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    XrtManagedStatus status = release_owner(xrt_execution_tasks(), id);
    if (status != XRT_MANAGED_OK) {
        xrt_execution_failure_drop(&failure);
        xrt_native_managed_failure(status, source);
    }
    xrt_execution_rethrow_take(&failure);
}
XRAY_API XrtTaskId xrt_native_task_timeout_start(XrtTaskId input, int64_t milliseconds, uint32_t source,
    void *fresh_frame, XrtTaskFrameDrop drop) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    XrtTaskId observation = 0;
    XrtManagedStatus status = xrt_single_task_timeout(s,input,milliseconds,source,&observation);
    if (status != XRT_MANAGED_OK && s && fresh_frame && drop) {
        /* Before the first successful return the native activation owns its
         * frame. Retire it without replacing the registration failure. */
        XrtExecutionFailure failure = {0};
        if (!guarded_drive_callback(s,drop,fresh_frame,&failure))
            xrt_execution_rethrow_take(&failure);
    }
    check_status(status,source);
    return observation;
}

static unsigned timeout_result(XrtTaskId observation, XrtTaskResult result, int64_t *value, uint32_t source) {
    if (result.failure || (result.kind != XRT_TASK_VALUE && result.kind != XRT_TASK_ERROR))
        xrt_native_task_await_raise(observation,result,source);
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_lock(s);
    XrtSingleTask *task = lookup(s,observation);
    bool settled = task && task->private_event && task->state == TASK_DONE;
    bool expired = settled && task->registration.promise.timeout_expired;
    xrt_single_unlock(s);
    if (!settled) xrt_native_task_await_raise(observation,result,source);
    check_status(release_owner(s,observation),source);
    if (value) *value = expired ? 0 : result.value;
    return expired ? XRT_TASK_TIMEOUT_EXPIRED :
        result.kind == XRT_TASK_ERROR ? XRT_TASK_TIMEOUT_ERROR : XRT_TASK_TIMEOUT_VALUE;
}

static uint8_t timeout_finish_scalar(XrtTaskId observation, XrtTaskResult result, int64_t *value, uint32_t source) {
    unsigned outcome = timeout_result(observation,result,value,source);
    if (outcome == XRT_TASK_TIMEOUT_ERROR) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    return outcome == XRT_TASK_TIMEOUT_EXPIRED;
}

XRAY_API uint8_t xrt_native_task_timeout_unit_finish(XrtTaskId observation, XrtTaskResult result, uint32_t source) {
    return timeout_finish_scalar(observation,result,NULL,source);
}

XRAY_API uint8_t xrt_native_task_timeout_i64_finish(XrtTaskId observation, XrtTaskResult result, int64_t *value, uint32_t source) {
    return timeout_finish_scalar(observation,result,value,source);
}

XRAY_API unsigned xrt_native_task_timeout_error_finish(XrtTaskId observation, XrtTaskResult result,
    uint32_t variants, uint32_t *ordinal, uint32_t source) {
    int64_t value=0;
    unsigned outcome=timeout_result(observation,result,&value,source);
    if (!ordinal || !variants || (outcome==XRT_TASK_TIMEOUT_ERROR && (value<0 || value>=variants)))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    *ordinal=outcome==XRT_TASK_TIMEOUT_ERROR ? (uint32_t)value : 0;
    return outcome;
}

XRAY_API XrtTaskResult xrt_native_task_await(XrtTaskId id,uint32_t source) {
    XrtTaskResult result={0};
    check_status(xrt_single_await(xrt_execution_tasks(),id,&result),source);
    xrt_native_task_check_result(result,source);
    return result;
}
/* The root's whole resume loop shares one landing pad. Its progress lives
 * here, so after a task failure is settled the loop picks up where it was. */
typedef struct RootLoop {
    XrtSingleScheduler *scheduler;
    XrtTaskDispatch dispatch;
    XrtTaskDispatch *previous_dispatch;
    XrtTaskStep step;
    XrtExecutionFailure failure, propagated;
    XrtManagedStatus status;
    bool waiting, retained, propagate;
} RootLoop;
/* Replace the root step, dropping its frame if next does not keep it, and
 * return the dependency it held. Destructors may release task handles; any
 * unobserved panic waits until ownership has been retired. */
static void root_advance(RootLoop *r,const XrtTaskStep *next) {
    XrtSingleScheduler *s=r->scheduler;
    void *previous_frame=r->step.frame;
    XrtTaskFrameDrop previous_drop=r->step.drop_frame;
    XrtTaskId previous_wait=r->step.wait_for;
    bool retained=r->retained;
    r->step=*next;
    r->waiting=r->retained=false;
    r->dispatch.driving=true;
    if (previous_drop && (previous_frame!=next->frame || previous_drop!=next->drop_frame))
        previous_drop(previous_frame);
    if (retained) (void)xrt_single_release(s,previous_wait);
    r->dispatch.driving=false;
}
static void root_fail(RootLoop *r,XrtManagedStatus status) {
    r->status=status;
    root_advance(r,&(XrtTaskStep){0});
}
static void root_body(void *context) {
    RootLoop *r=context;
    XrtSingleScheduler *s=r->scheduler;
    while (r->step.wait_for) {
        XrtTaskStep step=r->step;
        if (!r->waiting) {
            if (!step.resume || (!!step.frame!=!!step.drop_frame)) { root_fail(r,XRT_MANAGED_ARGUMENT); return; }
            if (step.wait_for==XRT_TASK_PARKED) {
                xrt_single_lock(s);
                if (!s->root_woken) ++s->suspensions;
                xrt_single_unlock(s);
            } else {
                XrtManagedStatus status=xrt_single_retain(s,step.wait_for);
                if (status!=XRT_MANAGED_OK) { root_fail(r,status); return; }
                r->retained=true;
                xrt_single_lock(s);
                if (lookup(s,step.wait_for)->state!=TASK_DONE) ++s->suspensions;
                xrt_single_unlock(s);
            }
            r->waiting=true;
        }
        xrt_single_lock(s);
        XrtSingleTask *dependency=step.wait_for==XRT_TASK_PARKED ? NULL : lookup(s,step.wait_for);
        xrt_single_unlock(s);
        r->dispatch.driving=true;
        XrtManagedStatus status=drive_tasks(s,dependency,!dependency);
        r->dispatch.driving=false;
        raise_unobserved(s);
        xrt_single_lock(s);
        if (status==XRT_MANAGED_OK && !drive_done(s,dependency,!dependency)) status=XRT_MANAGED_ARGUMENT;
        XrtTaskResult ready={0};
        if (status==XRT_MANAGED_OK && dependency) {
            dependency->observed=true;
            if (!step.completion_only) ready=dependency->step.result;
        }
        xrt_single_unlock(s);
        if (status!=XRT_MANAGED_OK) { root_fail(r,status); return; }
        r->dispatch.driving=true;
        s->root_cancel_mask=step.cancel_masked;
        XrtTaskStep next=step.resume(step.frame,ready);
        if (next.result.failure) {
            /* The continuation propagates the dependency's borrowed failure;
             * own it before the dependency is released. */
            if (xrt_execution_failure_copy(next.result.failure,&r->propagated)) r->propagate=true;
            else r->status=XRT_MANAGED_REFCOUNT;
            next.result.failure=NULL;
            root_advance(r,&next);
            return;
        }
        root_advance(r,&next);
        raise_unobserved(s);
    }
}
static bool root_caught(void *context,XrtExecutionFailure *failure) {
    RootLoop *r=context;
    if (scheduler_task_caught(r->scheduler,failure)) return true;
    root_advance(r,&(XrtTaskStep){0});
    xrt_task_dispatch = r->previous_dispatch;
    return false;
}
XRAY_API XrtTaskResult xrt_native_task_drive_step(XrtTaskStep step,uint32_t source) {
    XrtSingleScheduler *s=xrt_execution_tasks();
    if (!s || xrt_task_dispatch_driving(s) || s->disposing)
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    RootLoop r={.scheduler=s,.dispatch={.scheduler=s},.previous_dispatch=xrt_task_dispatch,.step=step};
    xrt_task_dispatch = &r.dispatch;
    xrt_execution_loop(root_body,root_caught,&r,&r.failure);
    xrt_task_dispatch = r.previous_dispatch;
    check_status(r.status,source);
    if (r.propagate) xrt_execution_rethrow_take(&r.propagated);
    xrt_native_task_check_result(r.step.result,source);
    return r.step.result;
}

#include "xnative_task_call.inc.c"
#include "xnative_task_scope.inc.c"
