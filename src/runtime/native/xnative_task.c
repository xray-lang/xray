/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xir/xxir_task_result.h"
#include "xnative_host_io.h"
#include "xnative_task_record.h"
#include "xnative_status.h"
#include "base/xmax_align.h"
#include "base/xchecks.h"
#include "base/xconstants.h"
#include "base/xmalloc.h"
#include "base/xplatform.h"
#include "xnative_execution.h"
#include "xnative_value_plan.h"
#include "xnative_blocking.h"
#include "xnative_net_listener.h"
#include "xnative_stack.h"
#include "xnative_values.h"
#include "xnative_array_backing.h"
#include "xray_native_resolve.h"
#include "xray_native_values.h"
#include "os/os_net_resolve.h"
#include "os/os_net_udp.h"
#include "os/os_process_exit.h"
#include "os/os_signal.h"
#include "os/os_thread.h"
#include "os/os_time.h"
#include "shared/xerror_codes.h"
#include "shared/xnative_declaration.h"
#include <inttypes.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xnative_connect.h"
#include "xnative_net_ready.h"
#include <limits.h>

_Static_assert((XRT_TASK_SITE_MARKS & (XRT_TASK_SITE_LIMIT - 1u)) == 0 &&
    (XRT_TASK_SITE_MARKS & XRT_TASK_SITE_LIMIT) != 0, "Task site marks sit just above every source ID");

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
        XrtFrameList *list;
        size_t size;
    } info;
    XrMaxAlignment alignment;
} XrtTaskFrame;
_Static_assert(sizeof(XrtTaskFrame) % _Alignof(XrMaxAlignment) == 0,
    "Continuation payload must preserve fundamental alignment");

static void sched_ready(XrtScheduler *, XrtTask *);
static void sched_submit(XrtScheduler *, XrtTask *);
/* The processors the core was created with, which xrt_sched_init fixes. */
static unsigned sched_processors(const XrtScheduler *);
static void sched_count_suspension(XrtScheduler *);
static XrtManagedStatus record_take(XrtScheduler *, XrtTask **);
static void record_put(XrtScheduler *, XrtTask *);
/* A scheduler gets its billing owner on first use. */
static XrtManagedStatus prepare(XrtScheduler *s) {
    XRT_PROVEN(s && s->values && !s->disposing, "only a live scheduler of an execution prepares its billing");
    XR_CHECK(s->core, "xrt_sched_init precedes every use of a scheduler");
    if (s->fault != XRT_MANAGED_OK) return s->fault;
    XrtManagedStatus status = s->billing ? XRT_MANAGED_OK : xrt_native_values_prepare(s->values,&s->billing);
    if (status != XRT_MANAGED_OK || s->values_shared || sched_processors(s) < 2) return status;
    status = xrt_native_values_share(s->values);
    s->values_shared = status == XRT_MANAGED_OK;
    return status;
}
#include "xnative_task_binding.inc.c"
/* A handle is the record's address, and its holder keeps the record alive,
 * so naming the task needs no table. */
static XrtTask *task_of(const XrtScheduler *s, XrtTaskHandle handle) {
    if (!s || !handle || handle == XRT_TASK_PARKED || handle == XRT_TASK_YIELD || s->disposing) return NULL;
    XR_DCHECK(handle->scheduler == s, "a task handle names a record of its own scheduler");
    return handle;
}
/* Starts a record afresh for its next task, leaving the state to the
 * caller: a walk of the slabs may read it meanwhile. */
static void record_reset(XrtTask *t) {
    _Static_assert(offsetof(XrtTask, state) == 0 && offsetof(XrtTask, id) == sizeof(_Atomic(TaskState)),
        "only the state precedes the reset part of a record");
    memset((char *)t + offsetof(XrtTask, id), 0, sizeof(XrtTask) - offsetof(XrtTask, id));
}
/* The record's cold block, made by the first use that needs it. Uses that
 * race to make it agree on one, and the loser frees its own. The block is
 * published in the total order of sequentially consistent operations, which
 * a joiner and the completion rely on (see dependency_park), and lives until
 * record_clear, after the last reference is gone, so a holder of a reference
 * may read it at any time. */
static XrtManagedStatus task_cold(XrtScheduler *s, XrtTask *t, XrtTaskCold **out) {
    XrtTaskCold *cold = atomic_load_explicit(&t->cold, memory_order_acquire);
    if (XR_LIKELY(cold != NULL)) {
        *out = cold;
        return XRT_MANAGED_OK;
    }
    void *block = NULL;
    XrtManagedStatus status = xrt_sched_meta_allocate(s, sizeof(XrtTaskCold), &block);
    if (status != XRT_MANAGED_OK) return status;
    memset(block, 0, sizeof(XrtTaskCold));
    if (!atomic_compare_exchange_strong_explicit(&t->cold, &cold, (XrtTaskCold *)block,
            memory_order_seq_cst, memory_order_acquire)) {
        xrt_sched_meta_free(s, block, sizeof(XrtTaskCold));
        block = cold;
    }
    *out = block;
    return XRT_MANAGED_OK;
}
/* The cold block if a use made it, else NULL. */
static XrtTaskCold *task_cold_existing(const XrtTask *t) {
    return atomic_load_explicit(&((XrtTask *)t)->cold, memory_order_acquire);
}
/* Makes the entry live: the start's function, context and drop, with an
 * owned start's context copied into the start storage when it asks. */
static void entry_set(XrtTask *t, const TaskStart *start, void *spill) {
    TaskEntry *e=&t->entry;
    switch ((TaskEntryKind)t->entry_kind) {
    case TASK_ENTRY_WORKER: e->function.worker=start->worker; break;
    case TASK_ENTRY_OWNED: e->function.owned=start->owned; break;
    case TASK_ENTRY_NATIVE: e->function.native=start->native; break;
    case TASK_ENTRY_LEAF: e->function.leaf=start->leaf; break;
    default: return;
    }
    e->context=start->context;
    e->drop_context=start->drop_context;
    if (spill) e->storage.spilled=spill;
    if (start->copy) {
        memcpy(e->storage.words,start->copy,start->copy_bytes);
        e->context=(unsigned char *)e->storage.words+start->copy_offset;
    }
}
/* The scope the task is a member of; under the scheduler lock. */
static XrtTaskScope *task_scope(const XrtTask *t) {
    XrtTaskCold *cold = task_cold_existing(t);
    return cold ? cold->scope : NULL;
}
/* Visits every record in use. Slabs are never freed while the scheduler
 * lives, so the walk itself needs no lock; what a visitor may read of a
 * record that is concurrently retired or reused is the visitor's affair. */
static void live_each(XrtScheduler *s, void (*visit)(XrtScheduler *, XrtTask *, void *), void *context) {
    for (XrtTaskSlab *slab = atomic_load_explicit(&s->slabs, memory_order_acquire); slab; slab = slab->next)
        for (uint32_t at = 0; at < XRT_TASK_SLAB_RECORDS; ++at) {
            XrtTask *t = xrt_task_slab_record(slab, at);
            if (atomic_load_explicit(&t->state, memory_order_relaxed) != TASK_FREE) visit(s, t, context);
        }
}
typedef enum TaskRoute { TASK_ROUTE_WORKER, TASK_ROUTE_SCALAR, TASK_ROUTE_MAIN, TASK_ROUTE_ATOMIC } TaskRoute;

XRAY_API uint8_t xrt_native_task_is_main(void) {
    const XrtScheduler *s = xrt_execution_tasks();
    if (!s) return false;
    const XrtTask *t = xrt_task_current(s);
    return t ? t->affinity_main || t->root_continuation : xrt_execution_root_driver(s);
}
XRAY_API uint8_t xrt_native_task_is_pinned(void) {
    const XrtScheduler *s = xrt_execution_tasks();
    const XrtTask *t = s ? xrt_task_current(s) : NULL;
    return t && t->pinned;
}

/* Creates and queues the record; the caller holds the scheduler lock for a
 * promise, a scoped or a main child. */
static XrtManagedStatus submit_record(XrtScheduler *, TaskStart, const int64_t *, uint32_t,
    XrtTaskHandle *, TaskRoute, uint64_t, XrtTaskScope *, XrtTask *current, struct XrtRunner *pinned);
static XrtManagedStatus sched_pinned_open(XrtScheduler *, struct XrtRunner **);
static void sched_pinned_bind(XrtScheduler *, struct XrtRunner *, XrtTask *);
static void sched_pinned_abandon(XrtScheduler *, struct XrtRunner *);
static void request_cancel(XrtScheduler *, XrtTask *, uint32_t source, XrtTaskHandle issuer);
/* A scoped child is its scope's member from birth: no runner can claim it,
 * or finish it unwatched, before the scope watches it. */
XR_UNUSED static bool scope_admits(const XrtScheduler *, const XrtTaskScope *);
static void scope_admit(XrtScheduler *, XrtTaskScope *, XrtTask *);
static XrtManagedStatus submit(XrtScheduler *s, TaskStart start, const int64_t *arguments,
    uint32_t count, XrtTaskHandle *empty, TaskRoute route, XrtTaskScope *scope) {
    XRT_PROVEN(s && empty && !*empty && (!count || arguments), "a spawn passes its arguments and an empty handle");
    if (count > UINT16_MAX)
        return XRT_MANAGED_OVERFLOW;
    bool event = !start.worker && !start.leaf && !start.native && !start.owned;
    XrtTask *current = xrt_task_current(s);
    /* A scope waits for its members, so background is never spelled on
     * one; a member of a background task's scope inherits it. */
    bool marked = (start.source_id & XRT_TASK_SITE_BACKGROUND) != 0;
    /* Only an ordinary task is pinned: main-domain tasks share the entry
     * thread, and scalar and atomic workers never wait. */
    bool pinned = (start.source_id & XRT_TASK_SITE_PINNED) != 0;
    /* A thread is waited for by the end of the program, as a task that is
     * not background, even when a background task starts it. */
    bool thread = (start.source_id & XRT_TASK_SITE_THREAD) != 0;
    XRT_PROVEN(!((marked && (scope || event)) || (pinned && (event || route != TASK_ROUTE_WORKER)) ||
        (thread && (!pinned || marked || scope)) || start.background || start.pinned || start.thread),
        "a spawn site carries only the mark combinations the verifier admits");
    if (start.copy && (!start.owned || count || !start.copy_bytes || start.copy_bytes > XRT_TASK_START_BYTES ||
        start.copy_offset >= start.copy_bytes))
        return XRT_MANAGED_ARGUMENT;
    start.source_id &= ~XRT_TASK_SITE_MARKS;
    start.background = !event && !thread && (marked || (current && current->background));
    start.pinned = pinned;
    start.thread = thread;
    uint64_t main_thread = 0;
    if (route == TASK_ROUTE_MAIN) {
        /* A root that may roam belongs to a program that never reaches go(main). */
        XRT_PROVEN(xrt_execution_tasks() == s && xrt_native_task_is_main() && !(current && current->root_continuation),
            "go(main) runs only in the root execution");
        main_thread = xr_thread_current_id();
        XRT_PROVEN(main_thread && (!s->main_thread || main_thread == s->main_thread),
            "the main domain stays on one thread");
    }
    XrtManagedStatus status=prepare(s);
    if (status!=XRT_MANAGED_OK) return status;
    /* A child on another OS thread than its parent, a pinned task or a
     * Thread or a child of one, inherits the parent's bindings shared. */
    if (!event && (pinned || (current && current->pinned)))
        status=binding_publish(s,*binding_head(s,current));
    if (status!=XRT_MANAGED_OK) return status;
    /* An ordinary child needs no scheduler lock: its record, number, live
     * shard, bindings and run queue each have their own. A scoped, main or
     * background child, a promise, and every submission while tracing take
     * the lock. */
#if !XR_SCHEDULER_TRACE
    if (!scope && !main_thread && !event && !start.background && !start.pinned)
        return submit_record(s,start,arguments,count,empty,route,0,NULL,current,NULL);
#endif
    xrt_sched_lock(s);
    XRT_PROVEN(!scope || scope_admits(s,scope), "a child joins only an open scope of its own scheduler");
    /* The runner exists before the record: once queued, the task is its. */
    struct XrtRunner *runner = NULL;
    if (start.pinned) status = sched_pinned_open(s,&runner);
    if (status == XRT_MANAGED_OK)
        status = submit_record(s,start,arguments,count,empty,route,main_thread,scope,current,runner);
    if (runner && status != XRT_MANAGED_OK) sched_pinned_abandon(s,runner);
    /* Under the lock that the end of the program takes to cancel the
     * background tasks: one started after it is cancelled at birth. */
    if (status == XRT_MANAGED_OK && start.background) {
        s->background_started = true;
        if (s->closing_background) request_cancel(s,*empty,0,0);
    }
    xrt_sched_unlock(s);
    return status;
}
/* A start without a function makes a promise. */
static bool start_event(TaskStart start) {
    return !start.worker && !start.owned && !start.native && !start.leaf;
}
static XrtManagedStatus submit_record(XrtScheduler *s, TaskStart start, const int64_t *arguments,
    uint32_t count, XrtTaskHandle *empty, TaskRoute route, uint64_t main_thread, XrtTaskScope *scope,
    XrtTask *current, struct XrtRunner *pinned) {
    XrtTask *t=NULL;
    XrtManagedStatus status=record_take(s,&t);
    if (status!=XRT_MANAGED_OK) return status;
    void *spill=NULL;
    if (count>XRT_TASK_INLINE_ARGUMENTS) {
        status=xrt_managed_metadata_allocate(s->billing,(size_t)count*sizeof(int64_t),&spill);
        if (status!=XRT_MANAGED_OK) {
            record_put(s,t);
            return status;
        }
    }
    record_reset(t);
    /* A scoped child's member links live in its cold block, made before the
     * child is published, so that its admission cannot fail. A promise makes
     * its block too: its outcome may be a failure, which it must keep. */
    XrtTaskCold *cold=NULL;
    if (scope || start_event(start)) status=task_cold(s,t,&cold);
    if (status!=XRT_MANAGED_OK) {
        if (spill) xrt_managed_metadata_free(s->billing,spill,(size_t)count*sizeof(int64_t));
        record_put(s,t);
        return status;
    }
    TaskEntryKind kind=start.worker ? TASK_ENTRY_WORKER : start.owned ? TASK_ENTRY_OWNED :
        start.native ? TASK_ENTRY_NATIVE : start.leaf ? TASK_ENTRY_LEAF : TASK_ENTRY_NONE;
    bool event = kind==TASK_ENTRY_NONE;
    /* A task made inside a recovery boundary starts inside one of its own.
     * A host thread outside every execution is such a boundary. */
    const XrtExec *creator=xrt_exec_current();
    t->recovery=!creator || creator->recovery ? 1u : 0u;
    t->scheduler=s;
    t->id=atomic_fetch_add_explicit(&s->last_id,1u,memory_order_relaxed)+1u;
    atomic_store_explicit(&t->owners,1u,memory_order_relaxed);
    atomic_store_explicit(&t->refs,2u,memory_order_relaxed);
    t->name=start.name;
    t->source_id=start.source_id;
    t->worker_id=start.worker_id;
    /* Only diagnostics read the name: a longer one is cut there. */
    t->name_length=(uint16_t)(start.name_length > UINT16_MAX ? UINT16_MAX : start.name_length);
    t->background=start.background;
    t->pinned=start.pinned;
    t->thread=start.thread;
    t->entry_kind=(uint8_t)kind;
    /* A promise never runs: its step holds only the result to come. */
    t->entered=event;
    entry_set(t,&start,spill);
    t->argument_count=(uint16_t)count;
    t->private_event=event;
    t->isolated_scalar=route==TASK_ROUTE_SCALAR;
    t->affinity_main=route==TASK_ROUTE_MAIN;
    t->parallel_atomic=route==TASK_ROUTE_ATOMIC;
    atomic_store_explicit(&t->state,event ? TASK_PROMISE : TASK_QUEUED,memory_order_relaxed);
    if (main_thread) s->main_thread = main_thread;
    /* Every started task, a Thread included, inherits the spawner's bindings. */
    if (!event) t->bindings=binding_retain(*binding_head(s,current));
    /* Counted before the task can run, and so before it can finish. */
    t->foreground=!event && !start.background;
    if (t->foreground) atomic_fetch_add_explicit(&s->foreground_started,1u,memory_order_seq_cst);
    if (count) memcpy(spill ? (int64_t *)spill : t->entry.storage.words,arguments,(size_t)count*sizeof(*arguments));
#if XR_SCHEDULER_TRACE
    if (t->id == 1) scheduler_trace_prepare(s);
    if (!event) scheduler_trace_submit(s, t);
#endif
    *empty=t;
    if (pinned) sched_pinned_bind(s,pinned,t);
    if (!event) {
        if (scope) scope_admit(s,scope,t);
        sched_submit(s,t);
    }
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_sched_spawn(XrtScheduler *s, XrtTaskEntry worker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, XrtTaskHandle *empty) {
    return xrt_sched_spawn_at(s,worker,context,worker_id,arguments,count,0,NULL,0,NULL,empty);
}
XR_FUNC XrtManagedStatus xrt_sched_spawn_at(XrtScheduler *s, XrtTaskEntry worker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source, const char *name,
    uint32_t name_length, XrtTaskScope *scope, XrtTaskHandle *empty) {
    XRT_PROVEN(worker, "a spawn names its entry");
    return submit(s,(TaskStart){.worker=worker,.context=context,.worker_id=worker_id,.source_id=source,
        .name=name,.name_length=name_length},arguments,count,empty,TASK_ROUTE_WORKER,scope);
}

XR_FUNC XrtManagedStatus xrt_sched_spawn_main_at(XrtScheduler *s, XrtTaskEntry worker, void *context,
    uint32_t worker_id, const int64_t *arguments, uint32_t count, uint32_t source, const char *name,
    uint32_t name_length, XrtTaskScope *scope, XrtTaskHandle *empty) {
    XRT_PROVEN(worker, "a spawn names its entry");
    return submit(s,(TaskStart){.worker=worker,.context=context,.worker_id=worker_id,.source_id=source,
        .name=name,.name_length=name_length},arguments,count,empty,TASK_ROUTE_MAIN,scope);
}

static XrtManagedStatus spawn_owned(XrtScheduler *s, XrtNativeTaskOwnedStart worker, void *context,
    XrtTaskFrameDrop drop, uint32_t worker_id, uint32_t source, const char *name, uint32_t name_length,
    XrtTaskScope *scope, XrtTaskHandle *empty, TaskRoute route) {
    TaskStart start={.owned=worker,.context=context,.drop_context=drop,.worker_id=worker_id,.source_id=source,
        .name=name,.name_length=name_length};
    XRT_PROVEN(worker && drop, "an owned spawn names its entry and the drop of its context");
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (s && s->requested_workers > 1 && drop == xrt_native_task_drop_managed_argument) {
        status = prepare(s);
        if (status == XRT_MANAGED_OK) status = xrt_managed_publish(s->billing, context);
    }
    if (status == XRT_MANAGED_OK) status = submit(s,start,NULL,0,empty,route,scope);
    if (status!=XRT_MANAGED_OK && drop) drop(context);
    return status;
}
XR_FUNC XrtManagedStatus xrt_sched_spawn_owned(XrtScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t worker_id, uint32_t source, const char *name,
    uint32_t name_length, XrtTaskScope *scope, XrtTaskHandle *empty) {
    return spawn_owned(s,worker,context,drop,worker_id,source,name,name_length,scope,empty,TASK_ROUTE_WORKER);
}
XR_FUNC XrtManagedStatus xrt_sched_spawn_main_owned(XrtScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t worker_id, uint32_t source, const char *name,
    uint32_t name_length, XrtTaskScope *scope, XrtTaskHandle *empty) {
    return spawn_owned(s,worker,context,drop,worker_id,source,name,name_length,scope,empty,TASK_ROUTE_MAIN);
}
XR_FUNC XrtManagedStatus xrt_sched_spawn_owned_copy(XrtScheduler *s, XrtNativeTaskOwnedStart worker,
    const void *copy, uint32_t bytes, uint32_t offset, XrtTaskFrameDrop drop, uint32_t source, const char *name,
    uint32_t name_length, XrtTaskScope *scope, bool main, XrtTaskHandle *empty) {
    if (!worker || !drop || !copy) return XRT_MANAGED_ARGUMENT;
    return submit(s,(TaskStart){.owned=worker,.drop_context=drop,.copy=copy,.copy_bytes=bytes,.copy_offset=offset,
        .source_id=source,.name=name,.name_length=name_length},NULL,0,empty,main ? TASK_ROUTE_MAIN : TASK_ROUTE_WORKER,
        scope);
}
XR_FUNC XrtManagedStatus xrt_sched_spawn_scalar_owned(XrtScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t source, const char *name, uint32_t name_length,
    XrtTaskScope *scope, XrtTaskHandle *empty) {
    return spawn_owned(s,worker,context,drop,0,source,name,name_length,scope,empty,TASK_ROUTE_SCALAR);
}
XR_FUNC XrtManagedStatus xrt_sched_spawn_atomic_owned(XrtScheduler *s, XrtNativeTaskOwnedStart worker,
    void *context, XrtTaskFrameDrop drop, uint32_t source, const char *name, uint32_t name_length,
    XrtTaskHandle *empty) {
    return spawn_owned(s,worker,context,drop,0,source,name,name_length,NULL,empty,TASK_ROUTE_ATOMIC);
}
/* Drops what the spent entry holds: its context and copied arguments. The
 * caller then makes the step live in its place, or retires the record. */
/* Moves the entry out of the record, whose place the first step takes: a
 * context copied into the start storage moves with it. */
static void entry_take(XrtTask *t, TaskEntry *out, uint32_t *arguments) {
    *out=t->entry;
    uintptr_t at=(uintptr_t)t->entry.context, base=(uintptr_t)t->entry.storage.words;
    if (at>=base && at-base<XRT_TASK_START_BYTES)
        out->context=(unsigned char *)out->storage.words+(at-base);
    *arguments=t->argument_count;
    t->argument_count=0;
    t->entry.drop_context=NULL;
    t->entry.context=NULL;
}
/* Releases a taken entry: its spilled arguments, then its start context. */
static void entry_release(XrtScheduler *s, TaskEntry *e, uint32_t arguments) {
    if (arguments>XRT_TASK_INLINE_ARGUMENTS)
        xrt_managed_metadata_free(s->billing,e->storage.spilled,(size_t)arguments*sizeof(int64_t));
    if (e->drop_context) e->drop_context(e->context);
}
static void entry_drop(XrtScheduler *s, XrtTask *t) {
    TaskEntry spent;
    uint32_t arguments=0;
    entry_take(t,&spent,&arguments);
    entry_release(s,&spent,arguments);
}
static void task_drop_frame_root(XrtTask *t) {
    if (t->frame_root && !t->borrowed_frame_root) XR_CHECK(xrt_managed_root_destroy(&t->frame_root) == XRT_MANAGED_OK,
        "an owned task frame root retires outside each native call");
}
static void timeout_abandon(void *context);
static void task_cleanup_park(XrtTask *t, XrtExec *exec) {
    XR_CHECK(!t->cleanup_parked, "a task transfers its cleanup chains once per wait");
    xrt_cleanup_park(t, exec);
    t->cleanup_parked = true;
}
static void task_cleanup_unpark(XrtTask *t, XrtExec *exec) {
    xrt_cleanup_unpark(t, exec);
    t->cleanup_parked = false;
}
/* Drops what a finished task's record still holds. */
static void record_clear(XrtScheduler *s,XrtTask *t) {
    if (XR_UNLIKELY(t->cleanup_parked)) {
        /* Disposal can abandon a wait without resuming the continuation. */
        XrtExec abandoned = {0};
        task_cleanup_unpark(t, &abandoned);
        xrt_replaced_errors_drop(&abandoned, NULL);
        xrt_unwinds_drop(&abandoned, NULL);
    }
    if (s->disposing && t->state == TASK_PROMISE && t->promise.revoke == timeout_abandon)
        timeout_abandon(t->promise.context);
    bool entered=t->entered;
    if (!entered) entry_drop(s,t);
    else if (t->step.drop_frame) t->step.drop_frame(t->step.frame);
    if (t->held) xrt_channel_held_free(s,t->held);
    task_drop_frame_root(t);
    if (entered && xrt_task_managed_kind(t->step.result.kind)) xrt_managed_drop(t->step.result.managed);
    XrtTaskCold *cold=task_cold_existing(t);
    if (cold) {
        xrt_execution_failure_drop(&cold->failure);
        atomic_store_explicit(&t->cold,NULL,memory_order_relaxed);
        xrt_sched_meta_free(s,cold,sizeof(*cold));
    }
    binding_clear(s,&t->bindings);
}
static void report_task_source(const XrtScheduler *s, uint32_t source, const char *prefix) {
    if (!s->sources || !source || source > s->sources->count) return;
    const XrtSourceLocation *loc = &s->sources->locations[source - 1];
    (void)xrt_io_write(2, prefix, strlen(prefix));
    xrt_diagnostic_write_escaped(loc->path, loc->path_length);
    char point[32];
    int size = snprintf(point, sizeof(point), ":%" PRIu32 ":%" PRIu32, loc->line, loc->column);
    if (size > 0 && (size_t)size < sizeof(point)) (void)xrt_io_write(2, point, (size_t)size);
}
static void sched_halt_update(XrtScheduler *);
static bool sched_halted(const XrtScheduler *);
static void drain_foreign_task_owners(XrtScheduler *);
/* An unobserved panic belongs to the root execution. Hold its original
 * failure until a safe scheduler boundary, outside any worker landing pad. */
static void report_unobserved(XrtScheduler *s,XrtTask *t) {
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
        ", worker %" PRIu32 ", result %" PRId64,kind,t->id,t->worker_id,r.value);
    if (length>0 && (size_t)length<sizeof(message)) (void)xrt_io_write(2,message,(size_t)length);
    report_task_source(s,t->source_id," at ");
    if (t->name_length && r.kind == XRT_TASK_PANIC) report_task_source(s,r.source_id,"\n    panic at ");
    (void)xrt_io_write(2,"\n",1);
    if (r.kind==XRT_TASK_PANIC && !s->unobserved) {
        /* The root takes the failure over; this may revive a task whose last
         * reference is being dropped, which xrt_sched_unpin rechecks. */
        atomic_fetch_add_explicit(&t->refs,1u,memory_order_relaxed);
        s->unobserved=t;
        /* A root continuation holds the root's execution: it comes back to
         * the entry thread first, and the tasks halt once it has. */
        if (atomic_load_explicit(&s->root_task,memory_order_relaxed))
            atomic_store_explicit(&s->root_recall,true,memory_order_seq_cst);
        sched_halt_update(s);
        xrt_sched_wake_root(s);
    }
}
XR_FUNCDEF XrtStatus xrt_sched_unobserved_fail(XrtExec *exec, XrtScheduler *s) {
    /* The halt flag follows the unobserved failure. A failure this thread
     * recorded is visible to it; one recorded elsewhere is taken at a
     * later boundary. */
    if (!s) return XRT_STATUS_OK;
    bool queued = atomic_load_explicit(&s->foreign_owner_releases, memory_order_acquire) && xrt_execution_root_driver(s);
    if ((!queued && !sched_halted(s)) || xrt_task_dispatch_driving(s) || xrt_execution_tasks() != s)
        return XRT_STATUS_OK;
    if (queued) drain_foreign_task_owners(s);
    if (!sched_halted(s)) return XRT_STATUS_OK;
    xrt_sched_lock(s);
    XrtTask *failure=s->unobserved;
    s->unobserved=NULL;
    if (failure) sched_halt_update(s);
    xrt_sched_unlock(s);
    if (!failure) return XRT_STATUS_OK;
    /* report_unobserved held the task until the root could copy its
     * failure. A recovering root need not keep the task until shutdown. */
    XrtStatus status=xrt_task_result_fail(exec,failure->step.result,failure->source_id);
    xrt_sched_unpin(s,failure);
    return status;
}
static void report_live(XrtScheduler *s, XrtTask *t, void *context) {
    (void)context;
    report_unobserved(s,t);
}
XR_FUNCDEF XrtStatus xrt_sched_report_shutdown(XrtExec *exec, XrtScheduler *s) {
    xrt_sched_lock(s);
    live_each(s,report_live,NULL);
    xrt_sched_unlock(s);
    return xrt_sched_unobserved_fail(exec,s);
}

/* Deadlock reports are taken under the scheduler lock while the execution
 * is still: nothing runs, is queued or is timed, so every record holds
 * steady while it is read. */
static bool deadlock_before(const XrtTaskRow *a, const XrtTaskRow *b) {
    return a->top_level != b->top_level ? a->top_level : a->id < b->id;
}
static void deadlock_add(XrtDeadlockReport *r, const XrtTaskRow *row) {
    ++r->waiting;
    uint32_t at = r->listed;
    if (at == XRT_TASK_ROWS) {
        if (!deadlock_before(row, &r->tasks[at - 1])) return;
        --at;
    } else ++r->listed;
    for (; at && deadlock_before(row, &r->tasks[at - 1]); --at) r->tasks[at] = r->tasks[at - 1];
    r->tasks[at] = *row;
}
static XrtTaskWait deadlock_wait(const XrtTask *dependency, XrtParkRevoke revoke, const void *context,
    XrtTaskRow *row) {
    if (!dependency) {
        uint32_t origin = 0;
        XrtTaskWait wait = xrt_channel_park_wait(revoke, context, &origin);
        row->object = xrt_execution_location(origin);
        return wait;
    }
    row->awaiting = dependency->id;
    return atomic_load_explicit(&dependency->state, memory_order_relaxed) == TASK_PROMISE ?
        XRT_WAIT_EVENT : XRT_WAIT_AWAIT;
}
static bool deadlock_waits(const XrtTask *t) {
    TaskState state = atomic_load_explicit(&t->state, memory_order_relaxed);
    return state != TASK_DONE && state != TASK_PROMISE && state != TASK_RESOLVING && state != TASK_FREE;
}
static void deadlock_visit(XrtScheduler *s, XrtTask *t, void *context) {
    (void)s;
    if (!deadlock_waits(t)) return;
    XrtTaskRow row = {.id=t->id, .top_level=t->root_continuation,
        .at=xrt_execution_location(t->entered ? t->step.wait_source : 0)};
    row.wait = deadlock_wait(t->dependency, t->park_revoke, t->park_context, &row);
    if (!row.top_level) {
        row.start = xrt_execution_location(t->source_id);
        size_t length = t->name ? t->name_length : 0;
        if (length > XRT_TASK_ROW_NAME) length = XRT_TASK_ROW_NAME;
        if (length) memcpy(row.name, t->name, length);
        row.name_length = (uint8_t)length;
    }
    deadlock_add(context, &row);
}
/* Under the lock, on the entry thread, which waits for until, for the
 * root's private wakeup when root, or for nothing once the top-level code
 * ended. The report was allocated with the core, so taking it allocates
 * nothing; one already handed to a failure leaves exhaustion to report. */
static void deadlock_take(XrtScheduler *s, const XrtTask *until, bool root, bool ended) {
    XrtDeadlockReport *r = s->deadlock;
    if (!r) return;
    *r = (XrtDeadlockReport){.ended=ended};
    XrtTaskRow top = {.top_level=true, .at=xrt_execution_location(s->root_wait_source)};
    if (root) {
        top.wait = deadlock_wait(NULL, s->root_revoke, s->root_revoke_context, &top);
        deadlock_add(r, &top);
    } else if (until && !until->root_continuation) {
        top.wait = deadlock_wait(until, NULL, NULL, &top);
        deadlock_add(r, &top);
    }
    live_each(s, deadlock_visit, r);
}
static void deadlock_any(XrtScheduler *s, XrtTask *t, void *context) {
    (void)s;
    if (deadlock_waits(t)) *(bool *)context = true;
}
XR_FUNC XrtStatus xrt_sched_require_finished(XrtExec *exec, XrtScheduler *s) {
    bool waiting = false;
    xrt_sched_lock(s);
    live_each(s, deadlock_any, &waiting);
    if (waiting) deadlock_take(s, NULL, false, true);
    xrt_sched_unlock(s);
    return waiting ? xrt_sched_fail_deadlock(exec, s, 0) : XRT_STATUS_OK;
}
XR_FUNC XrtStatus xrt_sched_fail_deadlock(XrtExec *exec, XrtScheduler *s, uint32_t source) {
    XrtDeadlockReport *report = NULL;
    if (s && s->core) {
        xrt_sched_lock(s);
        report = s->deadlock;
        s->deadlock = NULL;
        xrt_sched_unlock(s);
    }
    if (!report) return xrt_fail_managed(exec, XRT_MANAGED_OOM, source);
    /* A wait outside any task step learns its place only from its caller. */
    if (report->listed && report->tasks[0].top_level && !report->tasks[0].at)
        report->tasks[0].at = xrt_execution_location(source);
    return xrt_fail_deadlock_take(exec, &report);
}
/* Adds one to a count that the caller's own reference keeps above zero. */
static XrtManagedStatus count_retain(_Atomic(uint32_t) *count) {
    uint32_t seen=atomic_load_explicit(count,memory_order_relaxed);
    do {
        XRT_PROVEN(seen, "the caller's own reference keeps the count above zero");
        if (seen==UINT32_MAX) return XRT_MANAGED_REFCOUNT;
    } while (!atomic_compare_exchange_weak_explicit(count,&seen,seen+1u,memory_order_relaxed,memory_order_relaxed));
    return XRT_MANAGED_OK;
}
/* Takes one away; reports whether it was the last. */
static bool count_release(_Atomic(uint32_t) *count, XrtManagedStatus *status) {
    uint32_t seen=atomic_load_explicit(count,memory_order_relaxed);
    do {
        XRT_PROVEN(seen, "a release has a reference to give back");
    } while (!atomic_compare_exchange_weak_explicit(count,&seen,seen-1u,memory_order_acq_rel,memory_order_relaxed));
    *status=XRT_MANAGED_OK;
    return seen==1u;
}
XR_FUNC XrtManagedStatus xrt_sched_pin(XrtTask *t) {
    return count_retain(&t->refs);
}
/* The last reference retires the task, on whichever thread drops it. A
 * failure nobody observed is reported first under the scheduler lock, where
 * the root may take the task over, so that path decides again there. */
XR_FUNC void xrt_sched_unpin(XrtScheduler *s,XrtTask *t) {
    XrtManagedStatus status;
    bool last=count_release(&t->refs,&status);
    XR_CHECK(status==XRT_MANAGED_OK, "a task reference is dropped once");
    if (!last) return;
    XrtTaskResultKind kind=t->entered ? t->step.result.kind : XRT_TASK_VALUE;
    if (kind==XRT_TASK_PANIC || kind==XRT_TASK_ERROR) {
        xrt_sched_lock(s);
        report_unobserved(s,t);
        bool kept=atomic_load_explicit(&t->refs,memory_order_relaxed)!=0;
        xrt_sched_unlock(s);
        if (kept) return;
    }
    record_clear(s,t);
    record_put(s,t);
}
XR_FUNC XrtManagedStatus xrt_sched_retain(XrtScheduler *s, XrtTaskHandle id) {
    XrtTask *t=task_of(s,id);
    XRT_PROVEN(t, "a retained handle names a live task");
    return count_retain(&t->owners);
}
static void finish(XrtScheduler *, XrtTask *);
static void all_cancel_observation(void *);
static void race_cancel_observation(void *);
/* Under the lock: w starts observing t. */
static void watch_link(XrtTask *t, XrtTaskWatch *w) {
    w->task = t;
    w->previous = NULL;
    w->next = t->watches;
    if (t->watches) t->watches->previous = w;
    t->watches = w;
}
/* Under the lock: w stops observing, if it still does. */
static void watch_unlink(XrtTaskWatch *w) {
    XrtTask *t = w->task;
    if (!t) return;
    if (w->previous) w->previous->next = w->next;
    else t->watches = w->next;
    if (w->next) w->next->previous = w->previous;
    *w = (XrtTaskWatch){.notify=w->notify, .context=w->context};
}
/* One node at a time: a notification may unlink other nodes of t. */
static void watch_notify_all(XrtScheduler *s, XrtTask *t, bool finished) {
    while (t->watches) {
        XrtTaskWatch *w = t->watches;
        watch_unlink(w);
        w->notify(s, finished ? t : NULL, w);
    }
}
static void scope_member_finished(XrtScheduler *, XrtTask *);
static void scope_dispose_all(XrtScheduler *);

/* The last handle is gone. Nobody can resolve a promise any more, so it
 * ends cancelled; then the handles' reference goes. */
static void owners_gone(XrtScheduler *s, XrtTask *t) {
    if (atomic_load_explicit(&t->state,memory_order_acquire)==TASK_PROMISE) {
        xrt_sched_lock(s);
        if (t->state==TASK_PROMISE) {
            if (t->promise.revoke == race_cancel_observation ||
                t->promise.revoke == all_cancel_observation ||
                t->promise.revoke == timeout_abandon)
                t->promise.revoke(t->promise.context);
            t->step.result=(XrtTaskResult){.kind=XRT_TASK_CANCELLED};
            finish(s,t);
        }
        xrt_sched_unlock(s);
    }
    xrt_sched_unpin(s,t);
}
static XrtManagedStatus release_owner(XrtScheduler *s, XrtTaskHandle id) {
    if (s && s->disposing) return XRT_MANAGED_OK;
    XrtTask *t=task_of(s,id);
    XRT_PROVEN(t, "a released handle names a live task");
    XrtManagedStatus status;
    if (count_release(&t->owners,&status)) owners_gone(s,t);
    return status;
}
/* A managed backing can have an owner on a native thread with no execution
 * binding. Its last raw owner transfers the record pin to the entry queue,
 * without cancelling a Promise or dropping a locally counted result here. */
static XrtManagedStatus release_shared_task_owner(XrtScheduler *s, XrtTaskHandle id) {
    if (xrt_execution_tasks() == s) return release_owner(s, id);
    XrtTask *task = task_of(s, id);
    XRT_PROVEN(task, "a released handle names a live task");
    XrtManagedStatus status;
    if (!count_release(&task->owners, &status)) return status;

    xrt_sched_lock(s);
    if (s->foreign_owner_tail) s->foreign_owner_tail->foreign_release_next = task;
    else atomic_store_explicit(&s->foreign_owner_releases, task, memory_order_release);
    s->foreign_owner_tail = task;
    xrt_sched_wake_root(s);
    xrt_sched_unlock(s);
    return status;
}

static void drain_foreign_task_owners(XrtScheduler *s) {
    xrt_sched_lock(s);
    XrtTask *task = atomic_exchange_explicit(&s->foreign_owner_releases, NULL, memory_order_acquire);
    s->foreign_owner_tail = NULL;
    xrt_sched_unlock(s);
    while (task) {
        XrtTask *next = task->foreign_release_next;
        task->foreign_release_next = NULL;
        owners_gone(s, task);
        task = next;
    }
}

/* A verified exit keeps its original failure. Retirement still reports
 * unrelated failures, but this edge does not raise them. */
XR_FUNC XrtManagedStatus xrt_sched_unwind_release(XrtScheduler *s, XrtTaskHandle id) {
    return release_owner(s,id);
}
XR_FUNC void xrt_sched_local_owners_drop(XrtScheduler *s, XrtTaskLocalOwners owners) {
    for (uint32_t slot = 0; slot < owners.count; ++slot) {
        XrtTaskHandle task = owners.slots[slot];
        if (!task) continue;
        owners.slots[slot] = NULL;
        XR_CHECK(xrt_sched_unwind_release(s, task) == XRT_MANAGED_OK,
            "local Task owner retirement releases each occupied slot once");
    }
}
static bool local_task_owners_empty(XrtTaskLocalOwners owners) {
    for (uint32_t slot = 0; slot < owners.count; ++slot)
        if (owners.slots[slot]) return false;
    return true;
}

static void local_task_owners_reset(XrtTaskLocalOwners *owners) {
    if (!owners->temporary) return;
    if (owners->count > XRT_TASK_LOCAL_OWNER_INLINE) xrt_native_task_frame_free(owners->slots);
    else memset(owners->slots, 0, (size_t)owners->count * sizeof(*owners->slots));
    *owners = (XrtTaskLocalOwners){0};
}

XRAY_API XrtManagedStatus xrt_native_task_local_owners_reserve(XrtTaskLocalOwners *owners,
    XrtTaskHandle inline_slots[XRT_TASK_LOCAL_OWNER_INLINE], uint32_t count) {
    XR_CHECK(xrt_execution_tasks() && owners && inline_slots && count && count <= XRT_TASK_LOCAL_OWNER_MAX &&
        (!owners->slots || (owners->temporary && owners->count == count &&
            (count > XRT_TASK_LOCAL_OWNER_INLINE || owners->slots == inline_slots))),
        "an activation reserves its own temporary Task owners");
    if (owners->slots) return XRT_MANAGED_OK;
    XrtTaskHandle *slots = inline_slots;
    if (count > XRT_TASK_LOCAL_OWNER_INLINE) {
        void *storage = NULL;
        XrtManagedStatus status = xrt_native_task_frame_allocate_checked((size_t)count * sizeof(*slots), &storage);
        if (status != XRT_MANAGED_OK) return status;
        slots = storage;
    } else memset(slots, 0, (size_t)count * sizeof(*slots));
    *owners = (XrtTaskLocalOwners){slots, count, true};
    return XRT_MANAGED_OK;
}

XRAY_API void xrt_native_task_local_owners_move(XrtTaskLocalOwners *owners, XrtTaskLocalOwners vacant) {
    XR_CHECK(owners && owners->temporary && owners->slots && !local_task_owners_empty(*owners) &&
        !vacant.temporary && vacant.slots && vacant.slots != owners->slots && vacant.count == owners->count &&
        local_task_owners_empty(vacant), "the continuation receives every live Task owner once");
    memcpy(vacant.slots, owners->slots, (size_t)vacant.count * sizeof(*vacant.slots));
    local_task_owners_reset(owners);
}

static bool local_task_owners_access(XrtTaskLocalOwners owners, uint32_t slot) {
    return owners.slots && slot < owners.count && owners.count <= XRT_TASK_LOCAL_OWNER_MAX;
}

XRAY_API void xrt_native_task_local_owner_store(XrtTaskLocalOwners owners, uint32_t slot, XrtTaskHandle task) {
    XR_CHECK(local_task_owners_access(owners, slot) && task && !owners.slots[slot],
        "a Task owner fills its vacant slot once");
    owners.slots[slot] = task;
}

XRAY_API XrtTaskHandle xrt_native_task_local_owner_take(XrtTaskLocalOwners *owners, uint32_t slot) {
    XR_CHECK(owners && local_task_owners_access(*owners, slot) && owners->slots[slot],
        "an activation takes its live Task owner once");
    XrtTaskHandle task = owners->slots[slot];
    owners->slots[slot] = NULL;
    if (owners->temporary && local_task_owners_empty(*owners)) local_task_owners_reset(owners);
    return task;
}

XRAY_API void xrt_native_task_local_owners_drop(XrtTaskLocalOwners *owners) {
    xrt_sched_local_owners_drop(xrt_execution_tasks(), *owners);
    local_task_owners_reset(owners);
}
/* Releasing only retires ownership; a failure it leaves unobserved is taken
 * by xrt_sched_unobserved_fail at the caller's next failure edge. */
XR_FUNC XrtManagedStatus xrt_sched_release(XrtScheduler *s, XrtTaskHandle id) {
    return release_owner(s,id);
}
/* The holder's handle keeps the record and, once DONE is published after
 * the result, the result. */
XR_FUNC XrtManagedStatus xrt_sched_poll(XrtScheduler *s, XrtTaskHandle id, bool *ready, XrtTaskResult *out) {
    XrtTask *t=task_of(s,id);
    XRT_PROVEN(t && atomic_load_explicit(&t->owners,memory_order_relaxed) && ready && out,
        "a poll names a held task");
    *ready=atomic_load_explicit(&t->state,memory_order_acquire)==TASK_DONE;
    if (*ready) {
        atomic_store_explicit(&t->observed,true,memory_order_relaxed);
        *out=t->step.result;
    }
    return XRT_MANAGED_OK;
}

/* The first step: a cancellation that came first ends the task before its
 * entry runs. The arguments stay in the record until the step ends. */
static XrtTaskStep enter(XrtTask *t) {
    t->native_cancel_mask=false;
    if (t->cancel_requested && !t->cancel_delivered) {
        t->cancel_delivered = true;
        return (XrtTaskStep){.result={.kind=XRT_TASK_CANCELLED, .source_id=t->cancel_source, .cancel_scope=t->cancel_scope}};
    }
    const TaskEntry *e=&t->entry;
    const int64_t *arguments=t->argument_count>XRT_TASK_INLINE_ARGUMENTS ? e->storage.spilled : e->storage.words;
    switch ((TaskEntryKind)t->entry_kind) {
    case TASK_ENTRY_WORKER: return e->function.worker(e->context,t->worker_id,arguments,t->argument_count);
    case TASK_ENTRY_OWNED:
        if (t->isolated_scalar) return (XrtTaskStep){.result=scalar_owned_entry(e->function.owned,e->context)};
        return e->function.owned(e->context);
    case TASK_ENTRY_NATIVE: return e->function.native(arguments,t->argument_count);
    default: return (XrtTaskStep){.result=scalar_entry(e->function.leaf,arguments,t->argument_count)};
    }
}
static XrtTaskStep invoke(XrtTask *t) {
    if (XR_UNLIKELY(!t->entered)) return enter(t);
    t->native_cancel_mask=t->step.cancel_masked;
    if (t->cancel_requested && !t->cancel_delivered && (!t->step.resume || t->cancel_resume)) {
        /* Cancellation cannot be caught: once delivered, the task only
         * unwinds. */
        t->cancel_delivered = true;
        t->unwinding_cancel = true;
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
    XR_CHECK(false, "an entered task resumes its continuation");
    return (XrtTaskStep){0};
}
/* Marks a task watched: from now on it completes under the scheduler lock,
 * so whoever watches it hears of the completion. Call it under the lock
 * and before testing whether the task is done. */
static void task_watch(XrtTask *t) {
    atomic_fetch_or_explicit(&t->life, TASK_LIFE_WATCHED, memory_order_seq_cst);
}
/* Wakes the task parked at epoch, once: see xrt_sched_park_arm. */
static void park_wake(XrtScheduler *s,XrtTask *t,uint64_t epoch) {
    uint64_t word=atomic_load_explicit(&t->park,memory_order_acquire);
    for (;;) {
        if (xrt_park_epoch(word)!=epoch) return;
        unsigned next;
        switch (xrt_park_phase(word)) {
        case XRT_PARK_ARMED: case XRT_PARK_ARMED_CANCEL: next=XRT_PARK_WOKEN; break;
        case XRT_PARK_PARKED: case XRT_PARK_PARKED_MASKED: next=XRT_PARK_IDLE; break;
        case XRT_PARK_REVOKING: next=XRT_PARK_REVOKED; break;
        default: return;
        }
        if (atomic_compare_exchange_weak_explicit(&t->park,&word,xrt_park_word(epoch,next),
                memory_order_acq_rel,memory_order_acquire)) {
            if (next==XRT_PARK_IDLE) sched_ready(s,t);
            return;
        }
    }
}
/* Under the lock: the root's own wakeup, or the wakeup of the root
 * continuation that took the root's pending wait over. */
static void root_unpark_locked(XrtScheduler *s,uint64_t epoch) {
    if (epoch!=s->root_epoch) return;
    XrtTask *adopted=s->root_adopted;
    if (adopted) {
        s->root_adopted=NULL;
        ++s->root_epoch;
        park_wake(s,adopted,xrt_park_epoch(atomic_load_explicit(&adopted->park,memory_order_acquire)));
        return;
    }
    s->root_woken=true;
    xrt_sched_wake_root(s);
}
XR_FUNC void xrt_sched_unpark(XrtScheduler *s,XrtTaskPark park) {
    if (!s || s->disposing) return;
    if (park.task) {
        park_wake(s,park.task,park.epoch);
        return;
    }
    xrt_sched_lock(s);
    root_unpark_locked(s,park.epoch);
    xrt_sched_unlock(s);
}
/* Under the lock, holding the REVOKING phase of a parked registration:
 * revocation completes the registration, whose wakeup then arrives as
 * REVOKED and the task resumes to its cancellation here. When its event
 * completed it first, that wakeup is on its way: the registration goes back
 * to PARKED for it, and the task resumes with the event's outcome. Returns
 * with the task given up. */
static void park_revoke_claimed(XrtScheduler *s,XrtTask *t,uint64_t epoch) {
    XrtParkRevoke revoke=t->park_revoke;
    void *context=t->park_context;
    XR_CHECK(revoke, "a parked registration names its revocation");
    t->park_revoke=NULL;
    t->park_context=NULL;
    t->cancel_resume=revoke(context);
    uint64_t word=xrt_park_word(epoch,XRT_PARK_REVOKING);
    if (atomic_compare_exchange_strong_explicit(&t->park,&word,xrt_park_word(epoch,XRT_PARK_PARKED),
            memory_order_acq_rel,memory_order_acquire)) return;
    XR_CHECK(xrt_park_phase(word)==XRT_PARK_REVOKED, "only the wakeup changes a revoking registration");
    atomic_store_explicit(&t->park,xrt_park_word(epoch+1u,XRT_PARK_IDLE),memory_order_release);
    xrt_sched_enqueue(s,t);
}
/* Under the lock: a cancellation request reaches a parked task, or one that
 * is about to park, which then revokes at its step end. */
static void park_cancel(XrtScheduler *s,XrtTask *t) {
    uint64_t word=atomic_load_explicit(&t->park,memory_order_seq_cst);
    for (;;) {
        uint64_t epoch=xrt_park_epoch(word);
        unsigned phase=xrt_park_phase(word), next;
        if (phase==XRT_PARK_ARMED) next=XRT_PARK_ARMED_CANCEL;
        else if (phase==XRT_PARK_PARKED) next=XRT_PARK_REVOKING;
        else return;
        if (atomic_compare_exchange_weak_explicit(&t->park,&word,xrt_park_word(epoch,next),
                memory_order_seq_cst,memory_order_seq_cst)) {
            if (next==XRT_PARK_REVOKING) park_revoke_claimed(s,t,epoch);
            return;
        }
    }
}
/* Ends a step that returned XRT_TASK_PARKED; the last thing that touches
 * the task, which another runner may resume as soon as it is parked. A
 * wakeup that came while the step ran requeues it here, and a cancellation
 * that came meanwhile revokes the registration first. */
static XrtManagedStatus park_commit(XrtScheduler *s,XrtTask *t) {
    XRT_PROVEN(t->step.resume && !!t->step.frame == !!t->step.drop_frame, "a parked step resumes and owns its frame");
    atomic_store_explicit(&t->state,TASK_PARKED,memory_order_relaxed);
    sched_count_suspension(s);
    uint64_t word=atomic_load_explicit(&t->park,memory_order_seq_cst);
    for (;;) {
        uint64_t epoch=xrt_park_epoch(word);
        unsigned phase=xrt_park_phase(word);
        if (phase==XRT_PARK_WOKEN) {
            atomic_store_explicit(&t->park,xrt_park_word(epoch,XRT_PARK_IDLE),memory_order_relaxed);
            /* A budget yield waits behind the queue; any other early wakeup
             * runs next. */
            if (XR_UNLIKELY(t->yielded)) {
                t->yielded=false;
                sched_submit(s,t);
            } else sched_ready(s,t);
            return XRT_MANAGED_OK;
        }
        XRT_PROVEN(phase==XRT_PARK_ARMED || phase==XRT_PARK_ARMED_CANCEL, "a parking step armed its wakeup");
        bool cancel=!t->step.cancel_masked && (phase==XRT_PARK_ARMED_CANCEL ||
            (atomic_load_explicit(&t->cancel_requested,memory_order_seq_cst) && !t->cancel_delivered));
        unsigned next=cancel ? XRT_PARK_REVOKING : t->step.cancel_masked ? XRT_PARK_PARKED_MASKED : XRT_PARK_PARKED;
        if (!atomic_compare_exchange_weak_explicit(&t->park,&word,xrt_park_word(epoch,next),
                memory_order_seq_cst,memory_order_seq_cst)) continue;
        if (cancel) {
            xrt_sched_lock(s);
            park_revoke_claimed(s,t,epoch);
            xrt_sched_unlock(s);
        }
        return XRT_MANAGED_OK;
    }
}
/* A task that waits for another parks on its own word, registered in the
 * dependency's waiter list; the dependency's completion is the wakeup. The
 * list has its own lock, so waiting, completing and cancelling a wait take
 * no scheduler lock. A wait that nothing can end leaves every runner idle,
 * which the driving entry reports. */

/* Under the scheduler lock, for a cancellation of a task parked on its
 * dependency: the task leaves the waiter list, unless the completion emptied
 * it first and its wakeup resumes the task with the result. A promise hears
 * that its waiter left. */
static bool dependency_revoke(void *context) {
    XrtTask *t=context, *dep=t->dependency;
    /* t joined the list, so the block exists. */
    XrtTaskCold *list=task_cold_existing(dep);
    xr_lock_acquire(&list->waiters_locked);
    bool linked=atomic_load_explicit(&dep->state,memory_order_relaxed)!=TASK_DONE;
    if (linked) {
        if (t->wait_previous) t->wait_previous->next=t->next;
        else list->waiting_first=t->next;
        if (t->next) t->next->wait_previous=t->wait_previous;
        else list->waiting_last=t->wait_previous;
        t->wait_previous=NULL;
    }
    xr_lock_release(&list->waiters_locked);
    if (!linked) return false;
    if (dep->state==TASK_PROMISE && dep->promise.revoke) {
        XrtTaskFrameDrop revoke=dep->promise.revoke;
        void *promise_context=dep->promise.context;
        dep->promise.revoke=NULL;
        dep->promise.context=NULL;
        revoke(promise_context);
    }
    park_wake(t->scheduler,t,t->wait_epoch);
    return true;
}
/* The runner of t, at the end of the step that waits for t->step.wait_for:
 * pins the dependency and arms t's park word, then joins the waiter list
 * unless the dependency finished, which sets *ready and leaves t unparked.
 * The caller commits the park. */
static XrtManagedStatus dependency_park(XrtScheduler *s,XrtTask *t,bool *ready) {
    XrtTask *dep=task_of(s,t->step.wait_for);
    XRT_PROVEN(dep && dep!=t && t->step.resume && !!t->step.frame == !!t->step.drop_frame,
        "a waiting step names another held task and owns its frame");
    XrtManagedStatus pinned=xrt_sched_pin(dep);
    if (pinned!=XRT_MANAGED_OK) return pinned;
    t->dependency=dep;
    *ready=atomic_load_explicit(&dep->state,memory_order_acquire)==TASK_DONE;
    if (*ready) return XRT_MANAGED_OK;
    /* The pin keeps dep's record, and so the block once made. */
    XrtTaskCold *list=NULL;
    XrtManagedStatus made=task_cold(s,dep,&list);
    if (made!=XRT_MANAGED_OK) return made;
    uint64_t epoch=xrt_park_epoch(atomic_load_explicit(&t->park,memory_order_relaxed))+1u;
    t->park_revoke=dependency_revoke;
    t->park_context=t;
    t->wait_epoch=epoch;
    atomic_store_explicit(&t->park,xrt_park_word(epoch,XRT_PARK_ARMED),memory_order_release);
    xr_lock_acquire(&list->waiters_locked);
    /* With the block's publication, this read and the completion's store of
     * DONE before its read of the block: either the completion sees the
     * block and takes the lock, or this sees DONE. */
    *ready=atomic_load_explicit(&dep->state,memory_order_seq_cst)==TASK_DONE;
    if (!*ready) {
        t->next=NULL;
        t->wait_previous=list->waiting_last;
        if (list->waiting_last) list->waiting_last->next=t;
        else list->waiting_first=t;
        list->waiting_last=t;
    }
    xr_lock_release(&list->waiters_locked);
    if (*ready) {
        /* Nothing can wake this epoch; a cancellation that marked it waits
         * for the next checkpoint. */
        t->park_revoke=NULL;
        t->park_context=NULL;
        atomic_store_explicit(&t->park,xrt_park_word(epoch,XRT_PARK_IDLE),memory_order_relaxed);
    }
    return XRT_MANAGED_OK;
}
/* After DONE: the waiters' links belong to the waker until each wakeup,
 * after which the waiter may run anywhere. */
static void waiters_release(XrtScheduler *s,XrtTask *t) {
    XrtTaskCold *list=atomic_load_explicit(&t->cold,memory_order_seq_cst);
    if (!list) return;
    xr_lock_acquire(&list->waiters_locked);
    XrtTask *waiter=list->waiting_first;
    list->waiting_first=list->waiting_last=NULL;
    xr_lock_release(&list->waiters_locked);
    while (waiter) {
        XrtTask *next=waiter->next;
        uint64_t epoch=waiter->wait_epoch;
        waiter->wait_previous=NULL;
        park_wake(s,waiter,epoch);
        waiter=next;
    }
}
/* True while a task waits for t. */
static bool waiters_present(XrtTask *t) {
    XrtTaskCold *list=task_cold_existing(t);
    if (!list) return false;
    xr_lock_acquire(&list->waiters_locked);
    bool present=list->waiting_first!=NULL;
    xr_lock_release(&list->waiters_locked);
    return present;
}
static void sched_finished(XrtScheduler *, const XrtTask *);
static void sched_foreground_finished(XrtScheduler *);
static void sched_thread_finished(XrtScheduler *);
/* Every non-background task has finished. A task is counted as started
 * before it can finish, and before the task that started it finishes.
 * Reading the finishes first, equal counts mean that none was running
 * between the two reads, and once the root has ended only a running one
 * could start another. */
static bool foreground_done(const XrtScheduler *s) {
    uint64_t finished=atomic_load_explicit(&s->foreground_finished,memory_order_seq_cst);
    return atomic_load_explicit(&s->foreground_started,memory_order_seq_cst)==finished;
}
/* The part of a completion that touches only the task and its waiters: it
 * publishes DONE after the result, then wakes the waiters. */
static void finish_task(XrtScheduler *s,XrtTask *t) {
    task_drop_frame_root(t);
    t->completion_order=atomic_fetch_add_explicit(&s->completions,1u,memory_order_relaxed)+1u;
    atomic_store_explicit(&t->state,TASK_DONE,memory_order_seq_cst);
    waiters_release(s,t);
    if (t->foreground) {
        atomic_fetch_add_explicit(&s->foreground_finished,1u,memory_order_seq_cst);
        if (atomic_load_explicit(&s->awaiting_foreground,memory_order_seq_cst) && foreground_done(s))
            sched_foreground_finished(s);
    }
}
/* The rest, under the scheduler lock: watchers, groups and retirement. The
 * run keeps the record alive until DONE reaches the life word at the end,
 * whatever the watchers release meanwhile. */
static void finish_watchers(XrtScheduler *s,XrtTask *t) {
    sched_finished(s,t);
#if XR_SCHEDULER_TRACE
    scheduler_trace_complete(s,t);
#endif
    /* A root continuation hands the root's bindings back. */
    if (!t->root_continuation) binding_clear(s,&t->bindings);
    watch_notify_all(s,t,true);
    if (task_scope(t)) scope_member_finished(s,t);
    if (t->thread) sched_thread_finished(s);
    atomic_fetch_or_explicit(&t->life,TASK_LIFE_DONE,memory_order_acq_rel);
    /* The run's reference. */
    xrt_sched_unpin(s,t);
}
static void finish(XrtScheduler *s,XrtTask *t) {
    finish_task(s,t);
    finish_watchers(s,t);
}
XR_FUNC XrtManagedStatus xrt_sched_promise(XrtScheduler *s, XrtTaskHandle *empty) {
    return submit(s,(TaskStart){0},NULL,0,empty,TASK_ROUTE_WORKER,NULL);
}
XR_FUNC void xrt_sched_on_wait_cancel(XrtScheduler *s, XrtTaskHandle id, XrtTaskFrameDrop revoke, void *borrowed) {
    xrt_sched_lock(s);
    XrtTask *promise=task_of(s,id);
    XR_CHECK(promise && (promise->state==TASK_PROMISE || promise->state==TASK_DONE),
        "private wakeup registration requires its promise");
    if (promise->state!=TASK_DONE) {
        XR_CHECK(!promise->promise.revoke && revoke, "private wakeup has a single revocation callback");
        promise->promise.revoke=revoke;
        promise->promise.context=borrowed;
    }
    xrt_sched_unlock(s);
}
XR_FUNC void xrt_sched_close_wait(XrtScheduler *s,XrtTaskHandle id) {
    xrt_sched_lock(s);
    XrtTask *promise=task_of(s,id);
    if (promise && promise->state==TASK_PROMISE)
        (void)xrt_sched_resolve(s,id,(XrtTaskResult){.kind=XRT_TASK_CANCELLED});
    xrt_sched_unlock(s);
}
XR_UNUSED static bool task_result_shape(const XrtTaskResult *result) {
    if ((unsigned)result->kind > XRT_TASK_NULLABLE_EXEC_RESULT) return false;
    if (!xrt_task_managed_kind(result->kind)) return true;
    if (result->failure) return false;
    if (result->kind == XRT_TASK_NULLABLE_ARRAY_U8)
        return !result->managed || xrt_backing_array_matches(result->managed, XRT_BACKING_ARRAY_U8);
    if (result->kind == XRT_TASK_NULLABLE_CAPTURE)
        return !result->managed || xrt_capture_result_class_backing(result->managed);
    if (result->kind == XRT_TASK_NULLABLE_EXEC_RESULT)
        return !result->managed || xrt_exec_result_class_backing(result->managed);
    return result->managed != NULL;
}

/* The failure of a task whose record has no memory left to keep its own:
 * immutable and shared, it owns nothing and is never dropped. */
static const XrtExecutionFailure task_memory_failure={.kind=XRT_FAILURE_VALUE,
    .detail.value={.status=XR_XIR_VALUE_OOM}};
/* What a failed outcome becomes when the record cannot keep its failure: a
 * cancellation stays one, from the same scope, without its failure, and any
 * other failure is out of memory at the same source. */
static XrtTaskResult failure_unkept(XrtTaskResult kept) {
    if (kept.kind==XRT_TASK_CANCELLED)
        return (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=kept.source_id,.cancel_scope=kept.cancel_scope};
    return (XrtTaskResult){.kind=XRT_TASK_PANIC,.source_id=kept.source_id,.failure=&task_memory_failure};
}
static XrtManagedStatus promise_copy_result(XrtScheduler *s, XrtTask *t, XrtTaskResult *result) {
    (void)s;
    XRT_PROVEN(task_result_shape(result), "a promise result has a declared kind and its owner");
    if (result->failure) {
        XrtTaskCold *cold=task_cold_existing(t);
        XR_CHECK(cold, "a promise keeps its cold block from its creation");
        if (!xrt_execution_failure_copy(result->failure,&cold->failure)) return XRT_MANAGED_REFCOUNT;
        result->failure = &cold->failure;
    }
    if (xrt_task_managed_kind(result->kind) && result->managed &&
        !xrt_managed_retain(result->managed)) return XRT_MANAGED_REFCOUNT;
    return XRT_MANAGED_OK;
}
/* Under the lock: a promise whose outcome could not be made fails with the
 * status instead. */
static XrtTaskResult promise_failure(XrtScheduler *s, XrtTask *promise, XrtManagedStatus status, uint32_t source) {
    (void)s;
    XrtTaskCold *cold=task_cold_existing(promise);
    XR_CHECK(cold, "a promise keeps its cold block from its creation");
    cold->failure=(XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
        .detail.value={.status=xrt_managed_value_status(status),.source_id=source}};
    return xrt_task_failure_result(&cold->failure);
}
static XrtManagedStatus task_result_publish(const XrtScheduler *s, const XrtTaskResult *result) {
    if (s->requested_workers < 2) return XRT_MANAGED_OK;
    if (xrt_task_managed_kind(result->kind)) return xrt_managed_publish(s->billing, result->managed);
    if (result->failure && result->failure->kind == XRT_FAILURE_MESSAGE_PANIC)
        return xrt_managed_publish(s->billing, result->failure->detail.message.message);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus resolve_promise(XrtScheduler *s, XrtTaskHandle id, XrtTaskResult result, bool timeout_expired) {
    XrtTask *t=task_of(s,id);
    XRT_PROVEN(t && t->owners && t->state==TASK_PROMISE, "a promise resolves once while held");
    XrtManagedStatus status=promise_copy_result(s,t,&result);
    if (status!=XRT_MANAGED_OK) return status;
    status = task_result_publish(s, &result);
    if (status != XRT_MANAGED_OK) {
        if (xrt_task_managed_kind(result.kind)) xrt_managed_drop(result.managed);
        if (result.failure) xrt_execution_failure_drop(&task_cold_existing(t)->failure);
        return status;
    }
    t->promise.revoke=NULL;
    t->promise.timeout_expired=timeout_expired;
    t->step.result=result;
    finish(s,t);
    return XRT_MANAGED_OK;
}
XR_FUNC XrtManagedStatus xrt_sched_resolve(XrtScheduler *s, XrtTaskHandle id, XrtTaskResult result) {
    xrt_sched_lock(s);
    XrtManagedStatus status=resolve_promise(s,id,result,false);
    xrt_sched_unlock(s);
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
XR_FUNC XrtManagedStatus xrt_task_failure_snapshot(XrtScheduler *s, XrtTaskResult result, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && (result.kind == XRT_TASK_ERROR || result.kind == XRT_TASK_PANIC),
        "a failure snapshot copies an error or panic into an empty output");
    XrtManagedStatus status = prepare(s);
    if (status != XRT_MANAGED_OK) return status;
    xrt_sched_lock(s);
    if (!s->failure_snapshot_ops) {
        XrtRuntimeTypePlan *plan = NULL;
        status = xrt_runtime_type_plan_new(s->billing, &task_failure_snapshot_type, &plan);
        if (status == XRT_MANAGED_OK) {
            status = xrt_managed_ops_bind(s->billing, plan, &s->failure_snapshot_ops);
            xrt_runtime_type_plan_drop(plan);
        }
    }
    xrt_sched_unlock(s);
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
    bool unit = sum->field_count == 2;
    if (sum->kind != XRT_VALUE_SUM || !sum->dynamic_owners || sum->size > outer->size - outer->nullable_payload ||
        sum->sum_tag_size != 1 || sum->sum_tag >= sum->size || sum->variant_count != 4 ||
        (!unit && sum->field_count != 3) ||
        !image->slots || !image->variants || sum->first_variant > image->variant_count ||
        image->variant_count - sum->first_variant < 4 || sum->first_field > image->slot_count ||
        image->slot_count - sum->first_field < sum->field_count) return false;
    XrtValueKind success = XRT_VALUE_UNIT;
    for (unsigned i = 0, first = 0; i < 4; ++i) {
        const XrtValueImageVariant *variant = &image->variants[sum->first_variant + i];
        unsigned count = i < 3 && !(unit && !i);
        if (variant->first_field != first || variant->field_count != count) return false;
        if (!count) continue;
        const XrtValueImageSlot *field = &image->slots[sum->first_field + first++];
        if (!field->type || field->type >= outer->nullable_element || field->offset > sum->size) return false;
        const XrtValueImageType *leaf = &image->types[field->type - 1];
        size_t width = sizeof(void *);
        if (leaf->kind == XRT_VALUE_BOOL) width = 1;
        if (leaf->kind == XRT_VALUE_I64) width = sizeof(int64_t);
        if (leaf->size != width || width > sum->size - field->offset) return false;
        if (i == 0) {
            if (leaf->kind != XRT_VALUE_BOOL && leaf->kind != XRT_VALUE_I64 &&
                leaf->kind != XRT_VALUE_STRING && leaf->kind != XRT_VALUE_ARRAY_I64) return false;
        } else if (leaf->kind != (i == 1 ? XRT_VALUE_ERASED_ERROR : XRT_VALUE_PANIC_INFO)) return false;
        if (!i) success = leaf->kind;
    }
    if (success_kind) *success_kind = success;
    return true;
}
XR_FUNC XrtManagedStatus xrt_sched_poll_into(XrtScheduler *s, XrtTaskHandle id, const XrtValueImage *image,
    uint32_t optional, const XrtValuePlan *plan, void *destination) {
    XrtValueKind success_kind = XRT_VALUE_UNIT;
    bool shaped = xrt_task_observation_shape(image, optional, &success_kind);
    XRT_PROVEN(plan && destination && shaped, "a task observation has the governed result row");
    (void)shaped;
    bool ready = false;
    XrtTaskResult result = {0};
    XrtManagedStatus status = xrt_sched_poll(s, id, &ready, &result);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValueImageType *outer = &image->types[optional - 1];
    const XrtValueImageType *sum = &image->types[outer->nullable_element - 1];
    const XrtValueImageSlot *slots = image->slots + sum->first_field;
    XrtManagedHeader *owner = NULL;
    uint8_t tag = 0;
    if (ready) {
        switch (result.kind) {
        case XRT_TASK_VALUE:
            XRT_PROVEN(success_kind == XRT_VALUE_I64 ||
                (success_kind == XRT_VALUE_BOOL && (result.value == 0 || result.value == 1)) ||
                (success_kind == XRT_VALUE_UNIT && result.value == 0),
                "a task result matches its observed success type");
            break;
        case XRT_TASK_ARRAY_STRING: case XRT_TASK_NET_SOCKET:
        case XRT_TASK_NULLABLE_ARRAY_U8: case XRT_TASK_NULLABLE_CAPTURE: case XRT_TASK_NULLABLE_EXEC_RESULT:
            XRT_PROVEN(false, "a polled task result has an observable success type"); XR_UNREACHABLE();
        case XRT_TASK_STRING: case XRT_TASK_ARRAY_I64:
            XRT_PROVEN(success_kind == (result.kind == XRT_TASK_STRING ? XRT_VALUE_STRING : XRT_VALUE_ARRAY_I64) &&
                result.managed, "a task result matches its observed success type");
            if (!xrt_managed_retain(result.managed)) return XRT_MANAGED_REFCOUNT;
            owner = result.managed;
            break;
        case XRT_TASK_ERROR: case XRT_TASK_PANIC:
            status = xrt_task_failure_snapshot(s, result, &owner);
            if (status != XRT_MANAGED_OK) return status;
            tag = result.kind == XRT_TASK_ERROR ? XR_XIR_TASK_RESULT_ERROR : XR_XIR_TASK_RESULT_PANIC;
            break;
        case XRT_TASK_CANCELLED: tag = XR_XIR_TASK_RESULT_CANCELLED; break;
        default: XRT_PROVEN(false, "a finished task has a declared result kind"); XR_UNREACHABLE();
        }
    }
    xrt_value_drop(plan, destination);
    if (!ready) return XRT_MANAGED_OK;
    unsigned char *row = destination, *payload = row + outer->nullable_payload;
    if (owner) {
        uint32_t field = image->variants[sum->first_variant + tag].first_field;
        memcpy(payload + slots[field].offset, &owner, sizeof(owner));
    } else if (success_kind == XRT_VALUE_I64 && result.kind == XRT_TASK_VALUE)
        memcpy(payload + slots[0].offset, &result.value, sizeof(result.value));
    else if (success_kind == XRT_VALUE_BOOL && result.kind == XRT_TASK_VALUE)
        payload[slots[0].offset] = (uint8_t)result.value;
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

/* A task's last step finishes it without the scheduler lock, unless a
 * watcher wants the completion under the lock, the task hands bindings back
 * or it is a Thread, whose joiners wait under the lock; a watcher that
 * arrives meanwhile sends only the watcher half there. */
static void finish_step(XrtScheduler *s,XrtTask *t) {
    /* Once DONE is published an observer may take the bindings back. */
    bool bound=t->bindings!=NULL || t->thread;
    finish_task(s,t);
#if !XR_SCHEDULER_TRACE
    uint8_t clear=0;
    if (!bound && atomic_compare_exchange_strong_explicit(&t->life,&clear,TASK_LIFE_DONE,
            memory_order_acq_rel,memory_order_acquire)) {
        xrt_sched_unpin(s,t);
        return;
    }
#endif
    xrt_sched_lock(s);
    finish_watchers(s,t);
    xrt_sched_unlock(s);
}
static XR_NOINLINE void step_fault(XrtScheduler *s,XrtManagedStatus status) {
    xrt_sched_lock(s);
    s->fault=status;
    xrt_sched_unlock(s);
}
/* A recalled root continuation does not wait again: it hands the wait it
 * reached back to the entry thread, frame and all, and ends. */
static XR_NOINLINE bool root_recalled(const XrtScheduler *s) {
    return atomic_load_explicit(&s->root_recall,memory_order_seq_cst);
}
static void root_return_locked(XrtScheduler *s,const XrtTaskStep *wait) {
    s->root_return=*wait;
    s->root_returned=true;
}
/* Under the lock, for a continuation between steps: its wait goes back and
 * it is left to end with no result. Returns the dependency the wait pinned,
 * which the root's own wait retains instead. */
static XrtTask *root_return_step(XrtScheduler *s,XrtTask *t) {
    XrtTask *dependency=t->dependency;
    t->dependency=NULL;
    root_return_locked(s,&t->step);
    t->step=(XrtTaskStep){.result.kind=XRT_TASK_VALUE};
    return dependency;
}
/* On a runner, for a recalled continuation whose wait completed: nothing is
 * registered any more, so it hands the wait back instead of resuming it. */
static void root_hand_back(XrtScheduler *s,XrtTask *t) {
    xrt_park_settle(t);
    xrt_sched_lock(s);
    XrtTask *dependency=root_return_step(s,t);
    xrt_sched_unlock(s);
    if (dependency) xrt_sched_unpin(s,dependency);
    finish_step(s,t);
}
XR_UNUSED static bool yield_step_valid(const XrtTaskStep *step) {
    return step->resume && (!!step->frame == !!step->drop_frame) && !step->completion_only;
}
/* Under the lock, for the entry thread while the root continuation is
 * recalled. A continuation parked at a wait is taken back as a cancellation
 * takes a parked task: its registration is revoked first. When the event
 * that completed the wait is still on its way, its wakeup readies the
 * continuation instead, which then hands the wait back itself. */
static bool root_reclaim(XrtScheduler *s,XrtTask *t) {
    uint64_t word=atomic_load_explicit(&t->park,memory_order_seq_cst);
    unsigned phase;
    for (;;) {
        phase=xrt_park_phase(word);
        if ((phase!=XRT_PARK_PARKED && phase!=XRT_PARK_PARKED_MASKED) ||
            atomic_load_explicit(&t->state,memory_order_relaxed)!=TASK_PARKED) return false;
        if (atomic_compare_exchange_weak_explicit(&t->park,&word,
                xrt_park_word(xrt_park_epoch(word),XRT_PARK_REVOKING),memory_order_seq_cst,memory_order_seq_cst))
            break;
    }
    uint64_t epoch=xrt_park_epoch(word);
    XrtParkRevoke revoke=t->park_revoke;
    void *context=t->park_context;
    XR_CHECK(revoke, "a parked registration names its revocation");
    t->park_revoke=NULL;
    t->park_context=NULL;
    (void)revoke(context);
    word=xrt_park_word(epoch,XRT_PARK_REVOKING);
    if (atomic_compare_exchange_strong_explicit(&t->park,&word,xrt_park_word(epoch,phase),
            memory_order_acq_rel,memory_order_acquire)) return false;
    XR_CHECK(xrt_park_phase(word)==XRT_PARK_REVOKED, "only the wakeup changes a revoking registration");
    atomic_store_explicit(&t->park,xrt_park_word(epoch+1u,XRT_PARK_IDLE),memory_order_release);
    XrtTask *dependency=root_return_step(s,t);
    if (dependency) xrt_sched_unpin(s,dependency);
    finish(s,t);
    return true;
}
/* Ends a step without the scheduler lock. A running step leaves the task's
 * previous step and dependency in place, so the driving loop's landing pad
 * can settle a failed step from the task alone. A step that parks or waits
 * is committed last: from then on another runner may resume the task, so
 * the start context and the previous frame are dropped before. They are not
 * on the common path, where a step keeps its frame or has none. */
static void step_end(XrtScheduler *s,XrtTask *t,const XrtTaskStep *next) {
    XrtTask *previous_dependency=t->dependency;
    bool entering=!t->entered;
    void *previous_frame=entering ? NULL : t->step.frame;
    XrtTaskFrameDrop previous_drop=entering ? NULL : t->step.drop_frame;
    if (previous_drop && previous_frame==next->frame && previous_drop==next->drop_frame) previous_drop=NULL;
    /* A recalled root continuation hands a task wait back before it joins
     * the waiter list. A private wakeup is armed already: the step commits
     * it, and the entry thread revokes it. */
    const XrtTaskStep returned={.result.kind=XRT_TASK_VALUE};
    bool root=t->root_continuation;
    if (XR_UNLIKELY(root) && next->wait_for && next->wait_for!=XRT_TASK_PARKED && root_recalled(s)) {
        xrt_sched_lock(s);
        root_return_locked(s,next);
        xrt_sched_unlock(s);
        next=&returned;
    }
    bool parks=next->wait_for==XRT_TASK_PARKED, yielding=next->wait_for==XRT_TASK_YIELD, ready=false;
    XrtManagedStatus fault=XRT_MANAGED_OK;
    t->dependency=NULL;
    t->cancel_resume=false;
    /* The first step spent the entry, whose place the step takes. A start
     * context owns what it releases, possibly the last handle of what the
     * step waits for, so it goes only once the dependency is pinned. */
    TaskEntry spent={0};
    uint32_t spent_arguments=0;
    if (entering) {
        entry_take(t,&spent,&spent_arguments);
        t->entered=true;
    }
    t->step=*next;
    if (!parks) xrt_park_settle(t);
    if (yielding) {
        XRT_PROVEN(yield_step_valid(next), "a yielding step keeps its resume and the frame it owns");
        t->cancel_resume=!next->cancel_masked;
    }
    else if (parks) {}
    else if (next->wait_for) fault=dependency_park(s,t,&ready);
    else XRT_PROVEN(!next->resume && !next->frame && !next->drop_frame && task_result_shape(&next->result),
        "a finishing step leaves no frame and returns a declared result with its owner");
    if (entering) entry_release(s,&spent,spent_arguments);
    /* Each drop takes whatever lock its frame needs: a call chain owns
     * what it releases, and a timeout's shared count is under the
     * scheduler lock. */
    if (previous_drop) previous_drop(previous_frame);
    if (previous_dependency) xrt_sched_unpin(s,previous_dependency);
    if (fault!=XRT_MANAGED_OK) {}
    else if (yielding) {
        sched_count_suspension(s);
        sched_submit(s,t);
    }
    else if (ready) sched_ready(s,t);
    else if (next->wait_for) {
        fault=park_commit(s,t);
        /* A recall that came while the step ran found the continuation
         * running: the entry thread that waits for it can take it now. */
        if (XR_UNLIKELY(root) && fault==XRT_MANAGED_OK && root_recalled(s)) {
            xrt_sched_lock(s);
            sched_finished(s,t);
            xrt_sched_unlock(s);
        }
    }
    else if (atomic_load_explicit(&s->fault,memory_order_relaxed)==XRT_MANAGED_OK) {
        fault=task_result_publish(s,&t->step.result);
        if (fault==XRT_MANAGED_OK) finish_step(s,t);
    }
    if (XR_UNLIKELY(fault!=XRT_MANAGED_OK)) step_fault(s,fault);
}
/* Steps run without a landing pad of their own; the driving loop holds one. */
static XrtTask *claim_ready(XrtTask **first, XrtTask **last) {
    XrtTask *t=*first;
    *first=t->next;
    if (!*first) *last=NULL;
    t->state=TASK_RUNNING;
    atomic_store_explicit(&t->started,true,memory_order_relaxed);
    t->next=NULL;
    return t;
}

static XrtTask *claim_main_ready(XrtScheduler *s) {
    ++s->main_claimed;
    return claim_ready(&s->main_first, &s->main_last);
}

/* Rebinds this thread's frame chain without a thread-local lookup. */
static XR_AINLINE XrtManagedRoot **dispatch_bind_frames(XrtTaskDispatch *dispatch, XrtManagedRoot **frames) {
    if (XR_UNLIKELY(!dispatch->frame_slot)) dispatch->frame_slot = xrt_value_frame_root_slot();
    XrtManagedRoot **previous = *dispatch->frame_slot;
    *dispatch->frame_slot = frames;
    return previous;
}
/* A failed step's result keeps its failure in the record's cold block: a
 * continuation can propagate the dependency's borrowed failure. Without
 * memory for it the task fails with out of memory instead. */
static XR_NOINLINE void step_keep_failure(XrtScheduler *s, XrtTask *t, XrtTaskResult *result) {
    if (result->failure==&task_memory_failure) return;
    XrtTaskCold *cold=NULL;
    if (task_cold(s,t,&cold)!=XRT_MANAGED_OK) {
        *result=failure_unkept(*result);
        return;
    }
    if (!xrt_execution_failure_copy(result->failure,&cold->failure)) step_fault(s,XRT_MANAGED_REFCOUNT);
    result->failure=&cold->failure;
}
/* The caller does not hold the scheduler lock: the step runs and ends
 * without it. Every task owns its native
 * frame chain, so a continuation can resume on any runner. */
/* Runs one step of T. A step that fails returns with its failure pending
 * and true; its driver returns at once to the driving loop, whose landing
 * ends the task. */
static bool run_one(XrtScheduler *s, XrtTask *t) {
    if (XR_UNLIKELY(t->root_continuation) && root_recalled(s)) {
        root_hand_back(s, t);
        return false;
    }
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    XR_CHECK(dispatch && !dispatch->task, "a dispatch enters one ordinary task at a time");
    dispatch->task = t;
    t->budget = XRT_TASK_BUDGET;
    /* The step runs in the dispatch's context, which takes the task's
     * recovery count for the step and gives it back when the step ends. A
     * failed step ends the task, and the context is rebound before it runs
     * code again. */
    XrtExec *exec = xrt_exec_boundary();
    const uint32_t outer = exec->recovery;
    struct XrtReplacedError *const outer_replaced = exec->replaced;
    struct XrtUnwind *const outer_unwinding = exec->unwinding;
    exec->recovery = t->recovery;
    exec->replaced = NULL;
    exec->unwinding = NULL;
    if (XR_UNLIKELY(t->cleanup_parked)) task_cleanup_unpark(t, exec);
#if XR_SCHEDULER_TRACE
    scheduler_trace_start(scheduler_trace_row(s, t->id), false);
#endif
    /* Choose at entry: a parked native continuation can name its frame root
     * when another worker resumes it. VM children bind their own value root. */
    if (!t->isolated_scalar) t->own_frame_root = true;
    if (t->own_frame_root) XR_CHECK(dispatch_bind_frames(dispatch, &t->frame_root) == dispatch->idle_frames,
        "ordinary task steps do not nest the scheduler drive");
    XR_CHECK(!xrt_sched_lock_depth(s), "a step starts outside every scheduler operation");
    XrtTaskStep next=invoke(t);
    if (XR_UNLIKELY(exec->status != XRT_STATUS_OK)) return true;
    t->recovery = exec->recovery;
    if (XR_UNLIKELY(exec->replaced || exec->unwinding)) {
        if (next.wait_for) task_cleanup_park(t, exec);
        else xrt_replaced_errors_drop(exec, NULL);
    }
    XR_CHECK(!exec->unwinding, "a task step finishes or parks every active unwind");
    exec->recovery = outer;
    exec->replaced = outer_replaced;
    exec->unwinding = outer_unwinding;
    if (t->own_frame_root) XR_CHECK(dispatch_bind_frames(dispatch, dispatch->idle_frames) == &t->frame_root,
        "a task step restores its native frame binding");
    dispatch->task = NULL;
    if (!next.wait_for && next.result.failure) step_keep_failure(s,t,&next.result);
#if XR_SCHEDULER_TRACE
    xrt_sched_lock(s);
    step_end(s,t,&next);
    xrt_sched_unlock(s);
#else
    step_end(s,t,&next);
#endif
    return false;
}
/* A failure reached the driving loop's landing pad. The running task, if any,
 * takes it as its result and driving goes on; anything else leaves. */
static bool task_caught(XrtScheduler *s,XrtExecutionFailure *failure) {
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(s);
    XR_CHECK(dispatch, "task recovery belongs to the active dispatch");
    XrtTask *t = dispatch->task;
    if (t && t->own_frame_root) {
        XR_CHECK(xrt_managed_frame_unwind(t->frame_root,t->borrowed_frame_root ? s->root_frame_base : NULL) ==
            XRT_MANAGED_OK, "task failure unwinds only the task's own native frame chain");
        XR_CHECK(dispatch_bind_frames(dispatch, dispatch->idle_frames) == &t->frame_root,
            "failed task steps restore the native frame binding");
    }
    dispatch->task = NULL;
    /* A failed host rollback has a single receiver on the execution binding;
     * it must leave this execution with that receiver intact. */
    if (!t || xrt_execution_failure_is_fatal(failure)) return false;
    XrtTaskCold *cold=NULL;
    if (task_cold(s,t,&cold)!=XRT_MANAGED_OK) {
        XrtTaskResult unkept=failure_unkept(xrt_task_failure_result(failure));
        xrt_execution_failure_drop(failure);
        *failure=(XrtExecutionFailure){0};
        step_end(s,t,&(XrtTaskStep){.result=unkept});
        return true;
    }
    cold->failure=*failure;
    *failure=(XrtExecutionFailure){0};
    step_end(s,t,&(XrtTaskStep){.result=xrt_task_failure_result(&cold->failure)});
    return true;
}
#include "xnative_sched_core.inc.c"
#include "xnative_sched_external.inc.c"
#include "xnative_resolve.inc.c"
#include "xnative_connect.inc.c"
#include "xnative_accept.inc.c"
#include "xnative_sched_queue.inc.c"
static void task_array_detach(XrtScheduler *);
#include "xnative_sched_runner.inc.c"
#include "xnative_sched_records.inc.c"
#include "xnative_sched_monitor.inc.c"
#include "xnative_sched_timer.inc.c"
#include "xnative_thread.inc.c"

static int64_t package_call_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id,
    XrtBlockingPolicy policy) {
    XR_CHECK(bridge, "A package C call requires a typed bridge");
    XrtBlockingCall call = {.operation = "extern C", .policy = policy, .source_id = source_id};
    xrt_blocking_enter(&call);
    int64_t result = bridge(value);
    xrt_blocking_leave(&call);
    return result;
}
XRAY_API int64_t xrt_package_call_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id) {
    return package_call_i64(bridge, value, source_id, XRT_BLOCKING_MAY);
}
XRAY_API int64_t xrt_package_call_blocking_i64(int64_t (*bridge)(int64_t), int64_t value, uint32_t source_id) {
    return package_call_i64(bridge, value, source_id, XRT_BLOCKING_EAGER);
}
/* Callbacks and frame release run under a drive guard even when entered
 * directly from the root. The landing pad bounds the temporary binding. */
static bool guarded_drive_callback(XrtScheduler *s, XrtSynchronousRoot body, void *context,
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
/* With root set, drive until the parked root is woken instead of a task;
 * with neither, until the tasks stop, or until the non-background tasks
 * finish while the end of the program waits for them. */
static bool drive_done(const XrtScheduler *s,const XrtTask *until,bool root) {
    if (root) return s->root_woken;
    if (until) return until->state==TASK_DONE;
    return atomic_load_explicit(&s->awaiting_foreground,memory_order_relaxed) && foreground_done(s);
}
/* Kept out of the driving loop, whose common turn has no unobserved panic. */
static XR_NOINLINE bool bound_here(const XrtScheduler *s) {
    return xrt_execution_tasks()==s;
}
static XrtManagedStatus drive_tasks(XrtScheduler *s,XrtTask *until,bool root) {
    return sched_drive(s,until,root,false);
}
XR_FUNC bool xrt_sched_has_runnable(const XrtScheduler *s) {
    xrt_sched_lock(s);
    bool runnable = sched_has_runnable((XrtScheduler *)s);
    xrt_sched_unlock(s);
    return runnable;
}
typedef struct Drive {
    XrtScheduler *scheduler;
    XrtTask *until;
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
    if (sched_task_caught(d->scheduler,failure)) return true;
    sched_entry_leave(d->scheduler);
    xrt_task_dispatch = d->previous_dispatch;
    return false;
}
/* A bare test scheduler has no enclosing execution. For a bound driver,
 * a pending execution failure takes precedence over the scheduler fault. */
static bool drive_pending(void) {
    XrtExec *exec = xrt_exec_current();
    return exec && exec->status != XRT_STATUS_OK;
}
static XrtManagedStatus drive(XrtScheduler *s,XrtTask *until,bool root) {
    XRT_PROVEN(s && !xrt_task_dispatch_driving(s) && !s->disposing,
        "a live scheduler is driven by one entry at a time");
    XrtManagedStatus prepared = prepare(s);
    if (prepared != XRT_MANAGED_OK) return prepared;
    XrtTaskDispatch dispatch = {.scheduler=s,.driving=true};
    Drive d={.scheduler=s,.until=until,.previous_dispatch=xrt_task_dispatch,.root=root};
    xrt_task_dispatch = &dispatch;
    xrt_execution_loop(drive_body,drive_caught,&d,&d.failure);
    xrt_task_dispatch = d.previous_dispatch;
    if (drive_pending() || xrt_sched_unobserved_fail(xrt_exec_current(), s) != XRT_STATUS_OK)
        return XRT_MANAGED_OK;
    if (d.status!=XRT_MANAGED_OK) return d.status;
    xrt_sched_lock(s);
    XrtManagedStatus status = s->fault;
    XRT_PROVEN(!(until || root) || drive_done(s,until,root) || status != XRT_MANAGED_OK,
        "a drive returns once its target finished or a fault stopped it");
    xrt_sched_unlock(s);
    return status;
}
XR_FUNC XrtManagedStatus xrt_sched_await(XrtScheduler *s,XrtTaskHandle id,XrtTaskResult *out) {
    if (id==XRT_TASK_PARKED) {
        XRT_PROVEN(out, "an await writes its result");
        XrtManagedStatus status=drive(s,NULL,true);
        if (status==XRT_MANAGED_OK && !drive_pending()) *out=(XrtTaskResult){0};
        return status;
    }
    xrt_sched_lock(s);
    XrtTask *t=task_of(s,id);
    XRT_PROVEN(t && t->owners && out, "an await names a held task");
    XrtManagedStatus status = XRT_MANAGED_OK;
    /* A finished task needs no drive. */
    if (status==XRT_MANAGED_OK && t->state==TASK_DONE && !s->unobserved && s->fault==XRT_MANAGED_OK &&
        !xrt_task_dispatch_driving(s)) {
        t->observed=true;
        *out=t->step.result;
        xrt_sched_unlock(s);
        return XRT_MANAGED_OK;
    }
    if (status==XRT_MANAGED_OK) status=xrt_sched_pin(t);
    xrt_sched_unlock(s);
    if (status!=XRT_MANAGED_OK) return status;
    status=drive(s,t,false);
    if (status==XRT_MANAGED_OK && !drive_pending()) {
        t->observed=true;
        *out=t->step.result;
    }
    xrt_sched_unpin(s,t);
    return status;
}
XR_FUNC XrtManagedStatus xrt_sched_drain(XrtScheduler *s) {
    return drive(s,NULL,false);
}
/* Under the lock. A task that is not done keeps its record until its
 * completion takes the lock, so its start can be read. */
static void cancel_background(XrtScheduler *s, XrtTask *t, void *context) {
    (void)context;
    TaskState state = atomic_load_explicit(&t->state, memory_order_acquire);
    if (state == TASK_DONE || state == TASK_PROMISE || state == TASK_RESOLVING || t->private_event ||
        !t->background) return;
    request_cancel(s,t,0,0);
}

/* The program-alive watch. While the end of a program waits for its tasks,
 * a thread of its own takes SIGINT and keeps the report deadline: the entry
 * thread may be running one of those tasks itself, and a SIGINT the mailbox
 * holds must not wait for it. */
#define ALIVE_POLL_NS UINT64_C(50000000)
/* How long a report leaves runners that tested the halt just before it was
 * set to take their task, before it reads the queued and parked ones. */
#define ALIVE_GRACE_NS UINT64_C(10000000)
typedef struct XrtAliveWatch {
    XrtScheduler *scheduler;
    xr_thread_t thread;
    xr_mutex_t lock;
    xr_cond_t wake;
    /* Under lock: the end of the program no longer waits. */
    bool stop;
    /* The watch thread's own once it runs: interrupting while the SIGINT
     * mailbox is open, reported once the timed report came. */
    bool interrupting, reported;
    uint64_t since;
    XrOsSignalOwner interrupt;
} XrtAliveWatch;

static const XrtSourceLocation *alive_location(const XrtScheduler *s, uint32_t source) {
    return s->sources && source && source <= s->sources->count ? &s->sources->locations[source - 1] : NULL;
}
static void alive_name(XrtTaskRow *row, const char *name, size_t length) {
    if (!name) return;
    if (length > XRT_TASK_ROW_NAME) length = XRT_TASK_ROW_NAME;
    memcpy(row->name, name, length);
    row->name_length = (uint8_t)length;
}
/* Keeps the lowest task numbers, each once. */
static void alive_add(XrtAliveReport *r, const XrtTaskRow *row) {
    for (uint32_t i = 0; i < r->listed; ++i)
        if (r->tasks[i].id == row->id) return;
    ++r->alive;
    uint32_t at = r->listed;
    if (at == XRT_TASK_ROWS) {
        if (row->id >= r->tasks[at - 1].id) return;
        --at;
    } else ++r->listed;
    for (; at && row->id < r->tasks[at - 1].id; --at) r->tasks[at] = r->tasks[at - 1];
    r->tasks[at] = *row;
}
/* Under the lock and the halt. A task that is not done keeps its record
 * until its completion takes the lock, so its start can be read; and no
 * runner takes a queued or parked task during the halt, so where it waits
 * holds still. Only the waiting place is read: what the task waits on may
 * go away with the task that would wake it. */
static void alive_visit(XrtScheduler *s, XrtTask *t, void *context) {
    XrtAliveReport *r = context;
    TaskState state = atomic_load_explicit(&t->state, memory_order_acquire);
    if ((state != TASK_QUEUED && state != TASK_PARKED) || t->private_event || (!r->cancelled && !t->foreground))
        return;
    XrtTaskRow row = {.id=t->id, .start=alive_location(s, t->source_id),
        .wait=state == TASK_QUEUED ? XRT_WAIT_READY : XRT_WAIT_PARKED};
    if (state == TASK_PARKED && t->entered) row.at = alive_location(s, t->step.wait_source);
    alive_name(&row, t->name, t->name_length);
    alive_add(r, &row);
}
/* Under the lock and the halt: the tasks in a step, from what each runner
 * wrote as it named its task. A runner that changes task meanwhile is left
 * out. */
static void alive_runners(XrtScheduler *s, XrtAliveReport *r) {
    XrtSchedCore *m = s->core;
    for (XrtRunner *w = &m->entry; w; w = w == &m->entry ? m->workers : w->next) {
        uint32_t id = atomic_load_explicit(&w->task_id, memory_order_acquire);
        if (!id || !(atomic_load_explicit(&w->steps, memory_order_acquire) & 1u)) continue;
        const char *name = atomic_load_explicit(&w->task_name, memory_order_relaxed);
        uint64_t label = atomic_load_explicit(&w->task_label, memory_order_relaxed);
        const char *operation = atomic_load_explicit(&w->call_operation, memory_order_acquire);
        uint32_t call = atomic_load_explicit(&w->call_source, memory_order_relaxed);
        if (atomic_load_explicit(&w->task_id, memory_order_acquire) != id ||
            (!r->cancelled && !(label & RUNNER_TASK_FOREGROUND))) continue;
        XrtTaskRow row = {.id=id, .start=alive_location(s, (uint32_t)label), .operation=operation,
            .wait=operation ? XRT_WAIT_CALLING : XRT_WAIT_RUNNING};
        if (operation) row.at = alive_location(s, call);
        alive_name(&row, name, (size_t)((label >> 32) & 0x7fffffffu));
        alive_add(r, &row);
    }
}
/* Stops runners from taking queued tasks while it reads the tasks that keep
 * the program running, then lets them go on. */
static void alive_take(XrtScheduler *s, XrtAliveReport *r) {
    XrtSchedCore *m = s->core;
    xrt_core_lock(m);
    s->alive_halt = true;
    sched_halt_update(s);
    xrt_core_unlock(m);
    xr_time_sleep_ns(ALIVE_GRACE_NS);
    xrt_core_lock(m);
    r->cancelled = s->closing_background;
    live_each(s, alive_visit, r);
    alive_runners(s, r);
    s->alive_halt = false;
    sched_halt_update(s);
    xrt_core_unlock(m);
}
/* A SIGINT is reported and then given its own action, which normally ends
 * the process. When that action ignores it the program goes on waiting
 * without the mailbox. */
static void alive_interrupt(XrtAliveWatch *w) {
    bool pending = false;
    if (xr_os_io_signal_take(&w->interrupt, &pending) == XR_OS_IO_OK && !pending) return;
    if (pending) {
        XrtAliveReport r = {.interrupted=true};
        alive_take(w->scheduler, &r);
        (void)xrt_alive_report(&r);
    }
    if (xr_os_io_signal_close(&w->interrupt) != XR_OS_IO_OK) return;
    w->interrupting = false;
    if (pending) (void)xr_os_io_signal_deliver(2);
}
static void *alive_watch_run(void *context) {
    XrtAliveWatch *w = context;
    XrtScheduler *s = w->scheduler;
    uint64_t after = (uint64_t)s->alive_report_ms * UINT64_C(1000000);
    xr_mutex_lock(&w->lock);
    while (!w->stop) {
        uint64_t wait = w->interrupting ? ALIVE_POLL_NS : 0;
        if (after && !w->reported) {
            uint64_t now = xr_time_monotonic_ns();
            uint64_t left = now - w->since >= after ? 0 : after - (now - w->since);
            if (!left) {
                w->reported = true;
                xr_mutex_unlock(&w->lock);
                XrtAliveReport r = {.after_ms=s->alive_report_ms};
                alive_take(s, &r);
                if (r.alive) (void)xrt_alive_report(&r);
                xr_mutex_lock(&w->lock);
                continue;
            }
            if (!wait || left < wait) wait = left;
        }
        if (!wait) xr_cond_wait(&w->wake, &w->lock);
        else (void)xr_cond_wait_for_ns(&w->wake, &w->lock, wait);
        if (w->stop || !w->interrupting) continue;
        xr_mutex_unlock(&w->lock);
        alive_interrupt(w);
        xr_mutex_lock(&w->lock);
    }
    xr_mutex_unlock(&w->lock);
    return NULL;
}
/* On the entry thread, once the end of the program has to wait. A program
 * that owns its process gets the watch; without the mailbox, a deadline, a
 * thread or memory, it waits without one. */
static void alive_watch_start(XrtScheduler *s) {
    if (s->alive || !s->owns_process) return;
    XrtAliveWatch *w = xr_malloc(sizeof(*w));
    if (!w) return;
    *w = (XrtAliveWatch){.scheduler=s, .since=xr_time_monotonic_ns()};
    /* A process that ignores SIGINT keeps ignoring it. */
    bool ignored = true, installed = false;
    w->interrupting = xr_os_io_signal_ignored(2, &ignored) == XR_OS_IO_OK && !ignored &&
        xr_os_io_signal_open(2, &w->interrupt, &installed) == XR_OS_IO_OK && installed;
    if (w->interrupting || s->alive_report_ms) {
        xr_mutex_init(&w->lock);
        xr_cond_init(&w->wake);
        /* The watch reaches the scheduler from a thread of its own. */
        xrt_core_lock(s->core);
        sched_leave_solo(s->core);
        xrt_core_unlock(s->core);
        if (xr_thread_create(&w->thread, alive_watch_run, w)) {
            s->alive = w;
            return;
        }
        xr_cond_destroy(&w->wake);
        xr_mutex_destroy(&w->lock);
    }
    if (w->interrupting) (void)xr_os_io_signal_close(&w->interrupt);
    xr_free(w);
}
/* On the entry thread when the end of the program stops waiting, or when
 * the execution is disposed of after a failure left the wait. A SIGINT the
 * mailbox took since the watch last looked gets its own action. */
static void alive_watch_stop(XrtScheduler *s) {
    XrtAliveWatch *w = s->alive;
    if (!w) return;
    s->alive = NULL;
    xr_mutex_lock(&w->lock);
    w->stop = true;
    xr_cond_signal(&w->wake);
    xr_mutex_unlock(&w->lock);
    XR_CHECK(xr_thread_join(w->thread, NULL) == 0, "the program-alive watch ends before its execution");
    bool pending = false;
    if (w->interrupting) {
        (void)xr_os_io_signal_take(&w->interrupt, &pending);
        if (xr_os_io_signal_close(&w->interrupt) != XR_OS_IO_OK) pending = false;
    }
    xr_cond_destroy(&w->wake);
    xr_mutex_destroy(&w->lock);
    xr_free(w);
    if (pending) (void)xr_os_io_signal_deliver(2);
}

XR_FUNC XrtManagedStatus xrt_sched_settle(XrtScheduler *s) {
    if (atomic_load_explicit(&s->foreign_owner_releases, memory_order_acquire)) drain_foreign_task_owners(s);
    XrtManagedStatus status = XRT_MANAGED_OK;
    atomic_store_explicit(&s->awaiting_foreground,true,memory_order_seq_cst);
    if (!foreground_done(s) && xrt_sched_has_runnable(s)) {
        alive_watch_start(s);
        status = drive(s,NULL,false);
    }
    atomic_store_explicit(&s->awaiting_foreground,false,memory_order_seq_cst);
    /* Unfinished ordinary tasks that can no longer run are a deadlock,
     * which the caller reports with the background tasks still waiting. */
    if (status == XRT_MANAGED_OK && !drive_pending() && foreground_done(s)) {
        xrt_sched_lock(s);
        s->closing_background = true;
        if (s->background_started) live_each(s,cancel_background,NULL);
        xrt_sched_unlock(s);
        if (xrt_sched_has_runnable(s)) {
            alive_watch_start(s);
            status = drive(s,NULL,false);
        }
    }
    alive_watch_stop(s);
    return status;
}
XRAY_API void xrt_native_task_frame_free(void *frame) {
    if (!frame) return;
    XrtTaskFrame *record=(XrtTaskFrame *)frame-1;
    XrtFrameList *list=record->info.list;
    XrtScheduler *owner=list->owner;
    xr_lock_acquire(&list->locked);
    if (record->info.previous) record->info.previous->info.next=record->info.next;
    else list->first=record->info.next;
    if (record->info.next) record->info.next->info.previous=record->info.previous;
    xr_lock_release(&list->locked);
    xrt_sched_meta_free(owner,record,record->info.size);
}
XR_FUNC XrtManagedStatus xrt_sched_frame_allocate(XrtScheduler *s, size_t size, void **empty) {
    XRT_PROVEN(s && empty && !*empty, "a task frame is allocated into an empty output");
    XrtManagedStatus status=prepare(s);
    if (status==XRT_MANAGED_OK && (!size || size>SIZE_MAX-sizeof(XrtTaskFrame))) status=XRT_MANAGED_OVERFLOW;
    void *block=NULL;
    if (status==XRT_MANAGED_OK) status=xrt_sched_meta_allocate(s,sizeof(XrtTaskFrame)+size,&block);
    if (status!=XRT_MANAGED_OK) return status;
    XrtTaskFrame *frame=block;
    memset(frame+1,0,size);
    XrtProc *p=record_proc(s);
    XrtFrameList *list=p ? &p->frames : &s->frames;
    xr_lock_acquire(&list->locked);
    *frame=(XrtTaskFrame){.info={.list=list,.next=list->first,.size=sizeof(XrtTaskFrame)+size}};
    if (list->first) list->first->info.previous=frame;
    list->first=frame;
    xr_lock_release(&list->locked);
    *empty = frame + 1;
    return XRT_MANAGED_OK;
}
XR_FUNC size_t xrt_sched_frame_bytes(const void *frame) {
    return frame ? ((const XrtTaskFrame *)frame - 1)->info.size : 0;
}
XRAY_API XrtManagedStatus xrt_native_task_frame_allocate_checked(size_t size, void **empty) {
    return xrt_sched_frame_allocate(xrt_execution_tasks(), size, empty);
}
#include "xnative_task_array.inc.c"
#include "xnative_task_first.inc.c"
#include "xnative_task_timeout.inc.c"
#include "xnative_task_all.inc.c"

static void dispose_watches(XrtScheduler *s, XrtTask *t, void *context) {
    (void)context;
    watch_notify_all(s,t,false);
}
static void dispose_record(XrtScheduler *s, XrtTask *t, void *context) {
    (void)context;
    record_clear(s,t);
    record_put(s,t);
}
/* A scheduler never initialized, or already disposed, holds nothing. */
XR_FUNC void xrt_sched_dispose(XrtScheduler *s) {
    if (!s || s->disposing || !s->core) return;
    alive_watch_stop(s);
    sched_retire(s, true);
    s->disposing=true;
    bool live=xrt_sched_live(s)!=0;
    if (live) live_each(s,dispose_watches,NULL);
    xrt_managed_ops_drop(s->failure_snapshot_ops);
    s->failure_snapshot_ops = NULL;
    xrt_sched_timer_dispose(s);
    /* No runner is left: every record goes, whatever still references it.
     * Clearing one may retire another, which then rests as a free record. */
    if (live) live_each(s,dispose_record,NULL);
    for (XrtTaskSlab *slab=atomic_load_explicit(&s->slabs,memory_order_relaxed); slab;) {
        XrtTaskSlab *next=slab->next;
        xrt_metadata_parked_free_aligned(s->billing,slab,XRT_TASK_SLAB_BYTES,_Alignof(XrtTaskSlab));
        slab=next;
    }
    binding_clear(s,&s->root_bindings);
    scope_dispose_all(s);
    if (s->root_held) xrt_channel_held_free(s,s->root_held);
    xr_free(s->deadlock);
    frames_free_all(s);
    xrt_net_poller_drop(&s->net_poller);
#if XR_SCHEDULER_TRACE
    scheduler_trace_dispose(s);
#endif
    core_free(s);
    *s=(XrtScheduler){0};
}
static void check_status(XrtManagedStatus status,uint32_t source) {
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
/* A spawn's failures report its source without the scheduler's marks. */
static uint32_t site_source(uint32_t site) {
    return site & ~XRT_TASK_SITE_MARKS;
}
/* A spawn's status entry leaves its failure in the execution's status and
 * returns no handle; its caller tests the status. */
static XrtTaskHandle spawn_status(XrtManagedStatus status, XrtTaskHandle id, uint32_t site) {
    if (status == XRT_MANAGED_OK) return id;
    (void)xrt_fail_managed(xrt_exec_current(), status, site_source(site));
    return 0;
}
static XrtTaskHandle native_spawn(TaskStart start,const int64_t *args,uint32_t count,uint32_t site,TaskRoute route) {
    XrtTaskHandle id=0;
    XRT_PROVEN(start.leaf || start.native, "a spawn names its worker");
    /* C does not order argument evaluation: read the handle only after submission. */
    XrtManagedStatus status=submit(xrt_execution_tasks(),start,args,count,&id,route,NULL);
    return spawn_status(status,id,site);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_status(XrtNativeTaskWorker worker,const int64_t *args,uint32_t count,uint32_t source,
    const char *name,uint32_t name_length) {
    return native_spawn((TaskStart){.leaf=worker,.source_id=source,.name=name,.name_length=name_length},
        args,count,source,TASK_ROUTE_WORKER);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_scalar_status(XrtNativeTaskWorker worker,const int64_t *args,uint32_t count,uint32_t source,
    const char *name,uint32_t name_length) {
    return native_spawn((TaskStart){.leaf=worker,.source_id=source,.name=name,.name_length=name_length},
        args,count,source,TASK_ROUTE_SCALAR);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_step_status(XrtNativeTaskStart worker,const int64_t *args,uint32_t count,uint32_t source,
    const char *name,uint32_t name_length) {
    return native_spawn((TaskStart){.native=worker,.source_id=source,.name=name,.name_length=name_length},
        args,count,source,TASK_ROUTE_WORKER);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_owned_status(XrtNativeTaskOwnedStart worker, void *context,
    XrtTaskFrameDrop drop, uint32_t source, const char *name, uint32_t name_length) {
    XrtTaskHandle id=0;
    XrtManagedStatus status=xrt_sched_spawn_owned(xrt_execution_tasks(),worker,context,drop,0,source,name,
        name_length,NULL,&id);
    return spawn_status(status,id,source);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_status(XrtNativeTaskWorker worker,const int64_t *args,uint32_t count,uint32_t source,
    const char *name,uint32_t name_length) {
    return native_spawn((TaskStart){.leaf=worker,.source_id=source,.name=name,.name_length=name_length},
        args,count,source,TASK_ROUTE_MAIN);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_step_status(XrtNativeTaskStart worker,const int64_t *args,uint32_t count,
    uint32_t source,const char *name,uint32_t name_length) {
    return native_spawn((TaskStart){.native=worker,.source_id=source,.name=name,.name_length=name_length},
        args,count,source,TASK_ROUTE_MAIN);
}
XRAY_API XrtTaskHandle xrt_native_task_spawn_main_owned_status(XrtNativeTaskOwnedStart worker,void *context,
    XrtTaskFrameDrop drop,uint32_t source,const char *name,uint32_t name_length) {
    XrtTaskHandle id=0;
    XrtManagedStatus status=xrt_sched_spawn_main_owned(xrt_execution_tasks(),worker,context,drop,0,source,name,
        name_length,NULL,&id);
    return spawn_status(status,id,source);
}
XRAY_API void xrt_native_task_cancel(XrtTaskHandle id,uint32_t source) {
    check_status(xrt_sched_cancel(xrt_execution_tasks(),id,source),source);
}
XRAY_API XrtManagedHeader *xrt_native_task_local_lookup(XrtManagedHeader *key) {
    return xrt_sched_binding_lookup(xrt_execution_tasks(),key);
}
XRAY_API void xrt_native_task_local_push(XrtManagedHeader *key,XrtManagedHeader *box,uint32_t source) {
    XrtManagedStatus status = xrt_sched_binding_push(xrt_execution_tasks(), key, box);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API void xrt_native_task_local_pop(uint32_t source) {
    check_status(xrt_sched_binding_pop(xrt_execution_tasks()),source);
}
XRAY_API int64_t xrt_native_context_capture(void) {
    return xrt_sched_context_capture(xrt_execution_tasks());
}
XRAY_API void xrt_native_context_spread(XrtManagedHeader *context,uint32_t source) {
    int64_t chain=0;
    XrtManagedStatus status = xrt_class_context_chain(context,&chain) ?
        xrt_sched_binding_spread(xrt_execution_tasks(),chain) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
XRAY_API XrtManagedStatus xrt_native_task_park_captures(XrtManagedRoot *root, XrtManagedFrame *active,
    XrtManagedFrame **parked, const XrtTaskFrameCaptures *captures) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(scheduler && captures && (captures->tasks || !captures->task_count) &&
        (active ? root && parked && !*parked : !root && !parked),
        "a park captures tasks with a complete managed frame or no managed frame");
    XrtManagedStatus status = XRT_MANAGED_OK;
    size_t acquired = 0;
    for (; acquired < captures->task_count; ++acquired) {
        XrtTaskFrameCapture task = captures->tasks[acquired];
        XRT_PROVEN(!task.held || task.held == task.borrowed, "a held capture names the task it borrows");
        if (!task.held) status = xrt_sched_retain(scheduler, task.borrowed);
        if (status != XRT_MANAGED_OK) break;
    }
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_frame_park_captures(root, active, parked, captures->managed, captures->managed_count);
    if (status != XRT_MANAGED_OK)
        while (acquired) {
            XrtTaskFrameCapture task = captures->tasks[--acquired];
            if (!task.held) {
                XrtManagedStatus retired = xrt_sched_unwind_release(scheduler, task.borrowed);
                XR_CHECK(retired == XRT_MANAGED_OK, "a rejected frame releases the Task capture it retained");
            }
        }
    return status;
}

XRAY_API void xrt_native_task_retain(XrtTaskHandle id,uint32_t source) {
    check_status(xrt_sched_retain(xrt_execution_tasks(),id),source);
}
XRAY_API void xrt_native_task_release(XrtTaskHandle id,uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedStatus status = xrt_sched_release(s,id);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec,status,source);
    else if (!s->disposing) (void)xrt_sched_unobserved_fail(exec,s);
}
XRAY_API void xrt_native_task_unwind_release(XrtTaskHandle id,uint32_t source) {
    check_status(xrt_sched_unwind_release(xrt_execution_tasks(),id),source);
}
XR_FUNCDEF XrtStatus xrt_task_result_fail(XrtExec *exec, XrtTaskResult result, uint32_t source) {
    if (result.kind == XRT_TASK_CANCELLED) {
        XrtTask *t = xrt_task_current(xrt_execution_tasks());
        if (t && t->unwinding_cancel)
            result = (XrtTaskResult){.kind=XRT_TASK_CANCELLED, .source_id=t->cancel_source,
                .cancel_scope=t->cancel_scope};
    }
    if (result.failure) {
        XrtExecutionFailure owned={0};
        if (!xrt_execution_failure_copy(result.failure,&owned)) return xrt_fail_managed(exec,XRT_MANAGED_REFCOUNT,source);
        return xrt_fail_publish(exec,owned);
    }
    if (result.kind==XRT_TASK_PANIC) return xrt_fail_typed(exec,(uint32_t)result.value,result.source_id);
    if (result.kind==XRT_TASK_CANCELLED)
        return xrt_fail_value(exec,(XrtValueFailure){.status=XR_XIR_VALUE_CANCELLED,
            .source_id=result.source_id ? result.source_id : source,.cancel_scope=result.cancel_scope});
    return XRT_STATUS_OK;
}
XR_UNUSED static bool task_nullable_kind(XrtTaskResultKind kind) {
    return kind == XRT_TASK_NULLABLE_ARRAY_U8 || kind == XRT_TASK_NULLABLE_CAPTURE ||
        kind == XRT_TASK_NULLABLE_EXEC_RESULT;
}
XRAY_API uint8_t xrt_native_task_result_status(XrtTaskResult result,uint32_t source) {
    return (uint8_t)xrt_task_result_fail(xrt_exec_current(),result,source);
}
/* A nullable class result lands in the receiving home of the generated frame:
 * its owner is staged in the temporary slot and published with its presence. */
static void task_receive_nullable(XrtTaskResult result, bool borrowed, XrtTaskResultKind expected,
    const XrtValueImage *image, uint32_t type, const XrtValuePlan *bound,
    const XrtNativeFileResult *output, size_t temporary_owner_offset, uint32_t source) {
    XrtManagedHeader *owner = !borrowed && xrt_task_managed_kind(result.kind) ? result.managed : NULL;
    if (result.kind != expected || result.failure) {
        xrt_managed_drop(owner);
        if (!xrt_native_task_result_status(result, source))
            (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        return;
    }
    XrtValueRoot *values = xrt_value_root_active();
    XrtManagedRoot *root = bound && output ? xrt_managed_frame_root(output->frame) :
        xrt_native_values_existing_root(values);
    XrtManagedStatus status = XRT_MANAGED_ARGUMENT;
    XrtHostNullablePlaces places = {0};
    if (root && output && task_result_shape(&result)) {
        const XrtHostNullableSlots slots = {output->frame, output->destination, output->temporary,
            output->offset, temporary_owner_offset};
        status = xrt_host_nullable_prepare(&slots, root, &places);
        if (status == XRT_MANAGED_OK && expected != XRT_TASK_NULLABLE_ARRAY_U8) {
            const XrtValuePlan *plan = bound;
            if (!plan) status = xrt_native_values_optional_element(values, image, type, &plan);
            if (status == XRT_MANAGED_OK &&
                (!(expected == XRT_TASK_NULLABLE_EXEC_RESULT ? xrt_exec_result_class_plan(plan) :
                    xrt_capture_result_class_plan(plan)) ||
                (result.managed && !xrt_class_backing_matches(result.managed, plan)) ||
                (places.current && !xrt_class_backing_matches(places.current, plan))))
                status = XRT_MANAGED_ARGUMENT;
        } else if (status == XRT_MANAGED_OK && places.current &&
            !xrt_backing_array_matches(places.current, XRT_BACKING_ARRAY_U8)) status = XRT_MANAGED_ARGUMENT;
    }
    if (status == XRT_MANAGED_OK && result.managed && borrowed) {
        if (xrt_managed_retain(result.managed)) owner = result.managed;
        else status = XRT_MANAGED_REFCOUNT;
    }
    bool staged = false;
    if (status == XRT_MANAGED_OK && owner) {
        status = xrt_managed_slot_replace(places.temporary.frame, places.temporary.slot, &owner);
        staged = status == XRT_MANAGED_OK;
    }
    if (status == XRT_MANAGED_OK) status = xrt_host_nullable_publish(&places, staged);
    if (status != XRT_MANAGED_OK && staged)
        XR_CHECK(xrt_managed_slot_drop(places.temporary.frame, places.temporary.slot) == XRT_MANAGED_OK,
            "failed nullable result publication retires its staged owner");
    xrt_managed_drop(owner);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
}
/* A managed result has the awaited kind and its exact backing. A nullable
 * result arrives only through its receiving entry. */
XR_UNUSED static bool task_managed_result_matches(XrtTaskResult result, XrtTaskResultKind expected) {
    if (!xrt_task_managed_kind(expected) || task_nullable_kind(expected) ||
        result.kind != expected || !result.managed) return false;
    if (expected == XRT_TASK_NET_SOCKET)
        return xrt_class_backing_storage(result.managed, XR_NATIVE_DECLARATION_NET_CONN_STORAGE);
    return expected != XRT_TASK_ARRAY_STRING || xrt_backing_array_matches(result.managed, XRT_BACKING_ARRAY_STRING);
}
XRAY_API XrtManagedHeader *xrt_native_task_take_managed(XrtTaskResult result, XrtTaskResultKind expected,
    uint32_t source) {
    (void)source;
    XRT_PROVEN(task_managed_result_matches(result, expected), "a managed task result has the awaited kind");
    return result.managed;
}
XRAY_API XrtManagedHeader *xrt_native_task_copy_managed(XrtTaskResult result, XrtTaskResultKind expected,
    uint32_t source) {
    XRT_PROVEN(task_managed_result_matches(result, expected), "a managed task result has the awaited kind");
    if (xrt_managed_retain(result.managed)) return result.managed;
    (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
    return NULL;
}
XRAY_API void xrt_native_task_receive_nullable_capture(XrtTaskResult result, bool borrowed,
    const XrtValueImage *image, uint32_t type, const XrtNativeFileResult *output,
    size_t temporary_owner_offset, uint32_t source) {
    task_receive_nullable(result, borrowed, XRT_TASK_NULLABLE_CAPTURE, image, type, NULL,
        output, temporary_owner_offset, source);
}
XRAY_API void xrt_native_task_receive_exec_result(XrtTaskResult result, bool borrowed,
    const XrtValueImage *image, uint32_t type, const XrtNativeFileResult *output,
    size_t temporary_owner_offset, uint32_t source) {
    task_receive_nullable(result, borrowed, XRT_TASK_NULLABLE_EXEC_RESULT, image, type, NULL,
        output, temporary_owner_offset, source);
}
/* The byte Array a resumable call produced, or NULL for None. A failed
 * result records its failure and returns NULL; an owned result it drops. */
XRAY_API XrtManagedHeader *xrt_native_task_receive_nullable_bytes(XrtTaskResult result, bool borrowed,
    uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (result.failure || result.kind != XRT_TASK_NULLABLE_ARRAY_U8) {
        if (!borrowed && xrt_task_managed_kind(result.kind)) xrt_managed_drop(result.managed);
        XrtStatus failed = xrt_task_result_fail(exec, result, source);
        XRT_PROVEN(failed != XRT_STATUS_OK, "a resumable byte call ends with bytes, None or a failure");
        (void)failed;
        return NULL;
    }
    XRT_PROVEN(task_result_shape(&result), "a nullable byte result holds a byte Array or None");
    if (!result.managed || !borrowed || xrt_managed_retain(result.managed)) return result.managed;
    (void)xrt_fail_managed(exec, XRT_MANAGED_REFCOUNT, source);
    return NULL;
}
XRAY_API XrtTaskResult xrt_native_thread_join(XrtTaskHandle id, uint32_t source) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    bool ready = false;
    XrtTaskResult result = {0};
    XrtManagedStatus status = sched_thread_wait(scheduler, id, source);
    if (status == XRT_MANAGED_OK) status = xrt_sched_poll(scheduler, id, &ready, &result);
    if (status != XRT_MANAGED_OK || !ready) {
        (void)xrt_fail_managed(xrt_exec_current(), status != XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT, source);
        return (XrtTaskResult){0};
    }
    if (xrt_native_task_result_status(result, source)) return (XrtTaskResult){0};
    /* The handle's owner is borrowed by poll. Keep it for another join,
     * publishing a distinct owner to the receiver only on success. */
    if (xrt_task_managed_kind(result.kind) && !xrt_managed_retain(result.managed)) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
        return (XrtTaskResult){0};
    }
    return result;
}
XRAY_API bool xrt_native_thread_done(XrtTaskHandle id, uint32_t source) {
    XrtTask *t = thread_of(xrt_execution_tasks(), id);
    if (!t) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_ARGUMENT, source);
        return false;
    }
    return atomic_load_explicit(&t->state, memory_order_acquire) == TASK_DONE;
}
/* The caller reads a ready result's failure with its status form. */
XRAY_API XrtManagedStatus xrt_native_task_probe(XrtTaskHandle id, bool cancellable, bool *ready,
    XrtTaskResult *out, uint32_t source) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (cancellable && scheduler && ready && out && !xrt_sched_cancel_masked(scheduler) &&
        xrt_native_task_take_cancel(source, out)) {
        *ready = true;
        return XRT_MANAGED_OK;
    }
    return xrt_sched_poll(scheduler, id, ready, out);
}

static XrtStatus task_await_fail(XrtExec *exec, XrtTaskHandle id, XrtTaskResult result, uint32_t source) {
    /* Acquire the actual failure before the last handle retires its producer. */
    XrtStatus failed = xrt_task_result_fail(exec, result, source);
    XRT_PROVEN(failed != XRT_STATUS_OK, "a raising await holds a failed, panicked or cancelled result");
    XrtManagedStatus status = release_owner(xrt_execution_tasks(), id);
    if (status == XRT_MANAGED_OK) return failed;
    XrtExecutionFailure acquired = {0};
    xrt_exec_take(exec, &acquired);
    xrt_execution_failure_drop(&acquired);
    return xrt_fail_managed(exec, status, source);
}

XRAY_API void xrt_native_task_await_fail(XrtTaskHandle id, XrtTaskResult result, uint32_t source) {
    (void)task_await_fail(xrt_exec_current(), id, result, source);
}
XRAY_API void xrt_native_task_await_fail_borrowed(XrtTaskResult result, uint32_t source) {
    XrtStatus status = xrt_task_result_fail(xrt_exec_current(), result, source);
    XRT_PROVEN(status != XRT_STATUS_OK, "a failing borrowed await holds a failed, panicked or cancelled result");
    (void)status;
}
static uint8_t task_await_complete_owned(XrtTaskHandle id, XrtTaskResult result, XrtTaskResultKind expected,
    uint32_t source) {
    if (result.failure || result.kind == XRT_TASK_CANCELLED || result.kind == XRT_TASK_PANIC)
        return (uint8_t)task_await_fail(xrt_exec_current(), id, result, source);
    XrtManagedStatus status = release_owner(xrt_execution_tasks(), id);
    if (status != XRT_MANAGED_OK) return (uint8_t)xrt_fail_managed(xrt_exec_current(), status, source);
    XRT_PROVEN(result.kind == expected, "an owned await completes with the awaited result kind");
    (void)expected;
    return XRT_STATUS_OK;
}
XRAY_API uint8_t xrt_native_task_await_complete_owned(XrtTaskHandle id, XrtTaskResult result, uint32_t source) {
    return task_await_complete_owned(id, result, XRT_TASK_VALUE, source);
}
XRAY_API uint8_t xrt_native_task_await_complete_capture(XrtTaskHandle id, XrtTaskResult result, uint32_t source) {
    /* The receiver copied the borrowed capture before giving up the Task.
     * A failed copy already published its failure, including cancellation. */
    XrtExec *exec = xrt_exec_current();
    if (exec->status != XRT_STATUS_OK) {
        XR_CHECK(xrt_sched_unwind_release(xrt_execution_tasks(), id) == XRT_MANAGED_OK,
            "a failed capture releases its tracked Task once");
        return (uint8_t)exec->status;
    }
    return task_await_complete_owned(id, result, XRT_TASK_NULLABLE_CAPTURE, source);
}
XRAY_API XrtTaskHandle xrt_native_task_timeout_start(XrtTaskHandle input, int64_t milliseconds, uint32_t source,
    void *fresh_frame, XrtTaskFrameDrop drop) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtTaskHandle observation = 0;
    XrtManagedStatus status = xrt_sched_task_timeout(s,input,milliseconds,source,&observation);
    if (status != XRT_MANAGED_OK && s && fresh_frame && drop) {
        /* Before the first successful return the native activation owns its
         * frame. Retire it without replacing the registration failure. */
        XrtExecutionFailure failure = {0};
        if (!guarded_drive_callback(s,drop,fresh_frame,&failure)) {
            (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
            return 0;
        }
    }
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return 0;
    }
    return observation;
}

/* The outcome of a settled timeout observation; with a failure recorded in
 * exec the outcome means nothing. */
static unsigned timeout_result(XrtExec *exec, XrtTaskHandle observation, XrtTaskResult result, int64_t *value,
    uint32_t source) {
    if (result.failure || (result.kind != XRT_TASK_VALUE && result.kind != XRT_TASK_ERROR)) {
        (void)task_await_fail(exec,observation,result,source);
        return XRT_TASK_TIMEOUT_VALUE;
    }
    XrtScheduler *s = xrt_execution_tasks();
    xrt_sched_lock(s);
    XrtTask *task = task_of(s,observation);
    bool settled = task && task->private_event && task->state == TASK_DONE;
    bool expired = settled && task->promise.timeout_expired;
    xrt_sched_unlock(s);
    XRT_PROVEN(settled, "a timeout finishes once its observation settled");
    XrtManagedStatus released = release_owner(s,observation);
    if (released != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec,released,source);
        return XRT_TASK_TIMEOUT_VALUE;
    }
    if (value) *value = expired ? 0 : result.value;
    return expired ? XRT_TASK_TIMEOUT_EXPIRED :
        result.kind == XRT_TASK_ERROR ? XRT_TASK_TIMEOUT_ERROR : XRT_TASK_TIMEOUT_VALUE;
}

static uint8_t timeout_finish_scalar(XrtTaskHandle observation, XrtTaskResult result, int64_t *value, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    unsigned outcome = timeout_result(exec,observation,result,value,source);
    XRT_PROVEN(outcome != XRT_TASK_TIMEOUT_ERROR, "a scalar timeout's task has no error type");
    return outcome == XRT_TASK_TIMEOUT_EXPIRED;
}

XRAY_API uint8_t xrt_native_task_timeout_unit_finish(XrtTaskHandle observation, XrtTaskResult result, uint32_t source) {
    return timeout_finish_scalar(observation,result,NULL,source);
}

XRAY_API uint8_t xrt_native_task_timeout_i64_finish(XrtTaskHandle observation, XrtTaskResult result, int64_t *value, uint32_t source) {
    return timeout_finish_scalar(observation,result,value,source);
}

XRAY_API unsigned xrt_native_task_timeout_error_finish(XrtTaskHandle observation, XrtTaskResult result,
    uint32_t variants, uint32_t *ordinal, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    int64_t value=0;
    unsigned outcome=timeout_result(exec,observation,result,&value,source);
    XRT_PROVEN(ordinal && variants && (exec->status != XRT_STATUS_OK || outcome!=XRT_TASK_TIMEOUT_ERROR ||
        (value>=0 && value<variants)),
        "an error timeout names its receiver and a declared error ordinal");
    *ordinal=outcome==XRT_TASK_TIMEOUT_ERROR ? (uint32_t)value : 0;
    return outcome;
}

XRAY_API XrtTaskResult xrt_native_task_await(XrtTaskHandle id,uint32_t source) {
    XrtTaskResult result={0};
    XrtManagedStatus status=xrt_sched_await(xrt_execution_tasks(),id,&result);
    XrtExec *exec=xrt_exec_current();
    if (exec->status!=XRT_STATUS_OK) return (XrtTaskResult){0};
    if (status!=XRT_MANAGED_OK) {
        (void)xrt_fail_managed(exec,status,source);
        return (XrtTaskResult){0};
    }
    if (xrt_task_result_fail(exec,result,source)!=XRT_STATUS_OK) return (XrtTaskResult){0};
    return result;
}
/* The root's whole resume loop shares one landing pad. Its progress lives
 * here, so after a task failure is settled the loop picks up where it was. */
typedef struct RootLoop {
    XrtScheduler *scheduler;
    XrtTaskDispatch dispatch;
    XrtTaskDispatch *previous_dispatch;
    XrtTaskStep step;
    XrtExecutionFailure failure, propagated;
    XrtManagedStatus status;
    /* The root continuation that runs the rest of this root step, if one
     * took it over; the loop owns one handle of it. */
    XrtTask *adopted;
    /* While the continuation uses the root's frame chain, this thread makes
     * values in a chain of its own; previous_frames is its binding before. */
    XrtManagedRoot *idle_frames, **previous_frames;
    /* The context of the root's code, whose recovery count a continuation
     * takes and gives back. */
    XrtExec *exec;
    bool waiting, retained, propagate;
    /* The root's frames on its chain are native calls of this step, which a
     * root continuation takes over. Otherwise the steps keep frames there
     * that their own execution unwinds, and a continuation leaves the chain
     * alone. */
    bool native_frames;
} RootLoop;
/* Under the lock, once the root continuation no longer holds the root's
 * execution: an unobserved panic that recalled it halts the tasks now. */
static void root_settle(XrtScheduler *s) {
    atomic_store_explicit(&s->root_task,NULL,memory_order_relaxed);
    if (!atomic_load_explicit(&s->root_recall,memory_order_relaxed)) return;
    atomic_store_explicit(&s->root_recall,false,memory_order_seq_cst);
    sched_halt_update(s);
}
/* Replace the root step, dropping its frame if next does not keep it, and
 * return the dependency it held. Destructors may release task handles; any
 * unobserved panic waits until ownership has been retired. */
static void root_advance(RootLoop *r,const XrtTaskStep *next) {
    XrtScheduler *s=r->scheduler;
    void *previous_frame=r->step.frame;
    XrtTaskFrameDrop previous_drop=r->step.drop_frame;
    XrtTaskHandle previous_wait=r->step.wait_for;
    bool retained=r->retained;
    XrtTask *adopted=r->adopted;
    r->step=*next;
    r->waiting=r->retained=false;
    r->adopted=NULL;
    r->dispatch.driving=true;
    if (previous_drop && (previous_frame!=next->frame || previous_drop!=next->drop_frame))
        previous_drop(previous_frame);
    if (retained) (void)xrt_sched_release(s,previous_wait);
    if (adopted) {
        xrt_sched_lock(s);
        root_settle(s);
        xrt_sched_unlock(s);
        (void)xrt_sched_release(s,adopted);
    }
    r->dispatch.driving=false;
}
/* A driver fault abandons the suspended continuation. Retire its saved
 * failures before delivering that fault to the enclosing execution. */
static void root_abandon(RootLoop *r) {
    root_advance(r,&(XrtTaskStep){0});
    xrt_replaced_errors_drop(r->exec, NULL);
    xrt_unwinds_drop(r->exec, NULL);
}
static void root_fail(RootLoop *r,XrtManagedStatus status) {
    r->status=status;
    root_abandon(r);
}
/* A root that may roam hands the rest of its step to a root continuation
 * at its first wait: an ordinary task in the main domain, which its wakeups
 * put wherever the waker runs. Each later wait is then an ordinary task
 * switch rather than a return to the root's loop, and with more than one
 * processor the root and its partners share one worker instead of handing
 * every turn to the entry thread. The entry thread waits for it. A host
 * loop keeps the root on the entry thread. */
static bool root_may_roam(const RootLoop *r) {
    const XrtScheduler *s=r->scheduler;
    const XrtSchedCore *m=s->core;
    /* A runner may record a failure meanwhile; root_adopt reads those under
     * the lock. */
    return s->root_roams && m && !s->main_thread && xrt_execution_root_driver(s) &&
        !(r->previous_dispatch && r->previous_dispatch->task);
}
/* The continuation takes the root's step, its wait, its bindings and, for
 * native frames, its frame chain. The chain stays the root's: the
 * continuation's frames go on top of it, and a failure unwinds them only
 * down to where the root stood. Nothing else uses that chain until the
 * continuation ends, since the entry thread only waits for it meanwhile. Any
 * failure here leaves the root as it was, to wait on the entry thread. */
static void root_adopt(RootLoop *r) {
    XrtScheduler *s=r->scheduler;
    XrtManagedRoot *chain=NULL;
    XrtTask *t=NULL;
    if (prepare(s)!=XRT_MANAGED_OK || (r->native_frames && xrt_native_managed_root_checked(&chain)!=XRT_MANAGED_OK) ||
        record_take(s,&t)!=XRT_MANAGED_OK) return;
    xrt_sched_lock(s);
    /* An unobserved panic or a scheduler fault halts the tasks: the root
     * stays to raise it. */
    if (s->unobserved || s->fault != XRT_MANAGED_OK) {
        record_put(s,t);
        xrt_sched_unlock(s);
        return;
    }
    /* The root keeps number 0: task numbers in diagnostics count spawns. */
    record_reset(t);
    t->recovery=r->exec->recovery;
    t->scheduler=s;
    atomic_store_explicit(&t->owners,1u,memory_order_relaxed);
    atomic_store_explicit(&t->refs,2u,memory_order_relaxed);
    atomic_store_explicit(&t->observed,true,memory_order_relaxed);
    t->root_continuation=true;
    t->own_frame_root=true;
    t->borrowed_frame_root=r->native_frames;
    t->frame_root=chain;
    t->bindings=s->root_bindings;
    t->entered=true;
    t->step=r->step;
    t->native_cancel_mask=s->root_cancel_mask;
    atomic_store_explicit(&t->state,TASK_QUEUED,memory_order_relaxed);
    atomic_store_explicit(&t->started,true,memory_order_relaxed);
    task_watch(t);
    s->root_frame_base=chain ? xrt_managed_frame_boundary(chain) : NULL;
    /* Once parked the continuation may run on another runner at once, with
     * the root's bindings. */
    s->root_bindings=NULL;
    if (XR_UNLIKELY(r->exec->replaced || r->exec->unwinding)) task_cleanup_park(t, r->exec);
    XrtManagedStatus status=XRT_MANAGED_OK;
    if (r->step.wait_for==XRT_TASK_YIELD) {
        t->cancel_resume=!t->step.cancel_masked;
        sched_count_suspension(s);
        xrt_sched_put(s,t,false);
    } else if (r->step.wait_for==XRT_TASK_PARKED) {
        if (s->root_woken) {
            s->root_woken=false;
            xrt_sched_wake(s,t);
        } else {
            /* The root's wakeup arrives through the root's epoch, and a
             * cancellation revokes the root's registration. */
            t->park_revoke=s->root_revoke;
            t->park_context=s->root_revoke_context;
            t->state=TASK_PARKED;
            atomic_store_explicit(&t->park,xrt_park_word(1u,t->step.cancel_masked ? XRT_PARK_PARKED_MASKED :
                XRT_PARK_PARKED),memory_order_release);
            sched_count_suspension(s);
            s->root_adopted=t;
        }
    } else {
        bool ready=false;
        status=dependency_park(s,t,&ready);
        if (status==XRT_MANAGED_OK && ready) xrt_sched_wake(s,t);
        else if (status==XRT_MANAGED_OK) status=park_commit(s,t);
    }
    if (status!=XRT_MANAGED_OK) {
        s->root_bindings=t->bindings;
        if (XR_UNLIKELY(t->cleanup_parked)) task_cleanup_unpark(t, r->exec);
        record_put(s,t);
    } else atomic_store_explicit(&s->root_task,t,memory_order_relaxed);
    xrt_sched_unlock(s);
    if (status!=XRT_MANAGED_OK) return;
    r->adopted=t;
    r->step=(XrtTaskStep){.wait_for=t};
}
/* A step or drive inside the root's loop failed: its failure is pending in
 * the loop's context, and the root returns to the loop's landing. */
static bool root_step_failed(void) {
    return XR_UNLIKELY(xrt_exec_current()->status != XRT_STATUS_OK);
}
static void root_idle_bind(RootLoop *r) {
    if (r->dispatch.idle_frames == &r->idle_frames) return;
    r->previous_frames=xrt_value_frame_root_bind(&r->idle_frames);
    r->dispatch.idle_frames=&r->idle_frames;
}
static void root_idle_release(RootLoop *r) {
    if (r->dispatch.idle_frames != &r->idle_frames) return;
    XR_CHECK(xrt_value_frame_root_bind(r->previous_frames) == &r->idle_frames,
        "the entry thread's own chain is bound while it waits");
    r->dispatch.idle_frames=r->previous_frames;
    if (r->idle_frames) {
        XR_CHECK(xrt_managed_frame_unwind(r->idle_frames,NULL) == XRT_MANAGED_OK &&
            xrt_managed_root_destroy(&r->idle_frames) == XRT_MANAGED_OK,
            "the entry thread retires its own chain");
    }
}
/* The entry thread waits for the root continuation and takes the root's
 * result and bindings back from it. */
static void root_await_adopted(RootLoop *r) {
    XrtScheduler *s=r->scheduler;
    XrtTask *t=r->adopted;
    root_idle_bind(r);
    r->dispatch.driving=true;
    XrtManagedStatus status=drive_tasks(s,t,false);
    if (root_step_failed()) return;
    r->dispatch.driving=false;
    root_idle_release(r);
    xrt_sched_lock(s);
    bool done=t->state==TASK_DONE;
    /* A recalled continuation ends by handing back the wait it reached: the
     * root takes the wait over, with the bindings, and raises the unobserved
     * panic there, as it would have on the entry thread. */
    bool returned=done && s->root_returned;
    XrtTaskStep back=s->root_return;
    if (returned) {
        s->root_return=(XrtTaskStep){0};
        s->root_returned=false;
        s->root_bindings=t->bindings;
        if (XR_UNLIKELY(t->cleanup_parked) && status == XRT_MANAGED_OK) task_cleanup_unpark(t, r->exec);
        s->root_cancel_mask=t->native_cancel_mask;
        r->exec->recovery=t->recovery;
        t->bindings=NULL;
    }
    if (done) root_settle(s);
    /* The continuation's own failure goes first, as the root's would: an
     * unobserved panic that its unwinding reported waits behind it. */
    bool failing=status==XRT_MANAGED_OK && done && !returned && t->step.result.failure;
    xrt_sched_unlock(s);
    if (returned) {
        root_advance(r,&back);
        if (status!=XRT_MANAGED_OK) root_fail(r,status);
        return;
    }
    if (!failing && xrt_sched_unobserved_fail(xrt_exec_current(), s) != XRT_STATUS_OK) return;
    XrtTaskResult result={0};
    xrt_sched_lock(s);
    XRT_PROVEN(status!=XRT_MANAGED_OK || t->state==TASK_DONE, "an adopted continuation is driven to completion");
    if (status==XRT_MANAGED_OK) {
        result=t->step.result;
        t->step.result=(XrtTaskResult){.kind=XRT_TASK_VALUE};
        s->root_bindings=t->bindings;
        s->root_cancel_mask=t->native_cancel_mask;
        r->exec->recovery=t->recovery;
        t->bindings=NULL;
    }
    xrt_sched_unlock(s);
    if (status!=XRT_MANAGED_OK) { root_fail(r,status); return; }
    if (result.failure) {
        /* The continuation's failure ends the root; own it before the
         * continuation is released. */
        if (xrt_execution_failure_copy(result.failure,&r->propagated)) r->propagate=true;
        else r->status=XRT_MANAGED_REFCOUNT;
        result.failure=NULL;
    }
    root_advance(r,&(XrtTaskStep){.result=result});
}
static void root_body(void *context) {
    RootLoop *r=context;
    XrtScheduler *s=r->scheduler;
    while (r->step.wait_for) {
        if (r->adopted) {
            root_await_adopted(r);
            if (root_step_failed()) return;
            continue;
        }
        XrtTaskStep step=r->step;
        bool parked=step.wait_for==XRT_TASK_PARKED, yielding=step.wait_for==XRT_TASK_YIELD;
        if (!r->waiting) {
            XRT_PROVEN(yielding ? yield_step_valid(&step) : (step.resume && !!step.frame==!!step.drop_frame),
                "a waiting root step resumes and owns its frame");
            if (!parked && !yielding) {
                XrtManagedStatus status=xrt_sched_retain(s,step.wait_for);
                if (status!=XRT_MANAGED_OK) { root_fail(r,status); return; }
                r->retained=true;
            }
        }
        xrt_sched_lock(s);
        XrtTask *dependency=parked || yielding ? NULL : task_of(s,step.wait_for);
        if (!r->waiting && (yielding || (parked ? !s->root_woken : dependency->state!=TASK_DONE))) sched_count_suspension(s);
        xrt_sched_unlock(s);
        bool drive_yield=yielding && !r->waiting;
        r->waiting=true;
        r->dispatch.driving=true;
        s->root_wait_source=step.wait_source;
        XrtManagedStatus status=XRT_MANAGED_OK;
        if (drive_yield) status=sched_drive(s,NULL,false,true);
        else if (!yielding) status=drive_tasks(s,dependency,!dependency);
        if (root_step_failed()) return;
        s->root_wait_source=0;
        r->dispatch.driving=false;
        if (xrt_sched_unobserved_fail(xrt_exec_current(), s) != XRT_STATUS_OK) return;
        xrt_sched_lock(s);
        XRT_PROVEN(status!=XRT_MANAGED_OK || yielding || drive_done(s,dependency,!dependency),
            "the root's drive returns once its wait ended or a fault stopped it");
        XrtTaskResult ready={0};
        if (status==XRT_MANAGED_OK && dependency) {
            dependency->observed=true;
            if (!step.completion_only) ready=dependency->step.result;
        }
        xrt_sched_unlock(s);
        if (status!=XRT_MANAGED_OK) { root_fail(r,status); return; }
        r->dispatch.driving=true;
        s->root_cancel_mask=step.cancel_masked;
        /* The root's code resumes in the loop's context with the count it
         * holds, which an adopted continuation may have changed, and gives
         * back the count it leaves with. */
        XrtExec *exec=xrt_exec_current();
        exec->recovery=r->exec->recovery;
        xrt_cleanup_move(exec,r->exec);
        XrtTaskStep next=step.resume(step.frame,ready);
        if (root_step_failed()) return;
        xrt_cleanup_move(r->exec,exec);
        r->exec->recovery=exec->recovery;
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
        if (xrt_sched_unobserved_fail(xrt_exec_current(), s) != XRT_STATUS_OK) return;
    }
}
static bool root_caught(void *context,XrtExecutionFailure *failure) {
    RootLoop *r=context;
    if (sched_task_caught(r->scheduler,failure)) return true;
    root_idle_release(r);
    sched_entry_leave(r->scheduler);
    root_abandon(r);
    xrt_task_dispatch = r->previous_dispatch;
    return false;
}
XRAY_API void xrt_native_task_root_unpin(void) {
    XrtScheduler *s=xrt_execution_tasks();
    if (s && !xrt_task_current(s) && xrt_execution_root_driver(s)) s->root_roams=true;
}
/* A root drive that fails returns an empty result with the failure pending
 * on the execution, which its caller returns to the root with. */
XR_FUNC XrtTaskResult xrt_sched_drive_root(XrtTaskStep step,uint32_t source,bool native_frames) {
    /* The first step ran in the caller and left its failure pending. */
    if (XR_UNLIKELY(step.failed)) return (XrtTaskResult){0};
    XrtScheduler *s=xrt_execution_tasks();
    XRT_PROVEN(s && !xrt_task_dispatch_driving(s) && !s->disposing,
        "a root step drives from the entry thread outside the drive loop");
    XRT_PROVEN(step.wait_for!=XRT_TASK_YIELD || yield_step_valid(&step),
        "a yielding root step resumes and owns its frame");
    RootLoop r={.scheduler=s,.dispatch={.scheduler=s},.previous_dispatch=xrt_task_dispatch,.step=step,
        .exec=xrt_exec_boundary(),.native_frames=native_frames};
    xrt_task_dispatch = &r.dispatch;
    if (step.wait_for && root_may_roam(&r)) root_adopt(&r);
    xrt_execution_loop(root_body,root_caught,&r,&r.failure);
    xrt_task_dispatch = r.previous_dispatch;
    XrtExec *exec=xrt_exec_current();
    /* A step that failed in the loop left its failure pending already. */
    if (XR_UNLIKELY(exec->status!=XRT_STATUS_OK || r.status!=XRT_MANAGED_OK)) {
        if (r.propagate) xrt_execution_failure_drop(&r.propagated);
        if (exec->status!=XRT_STATUS_OK) return (XrtTaskResult){0};
        (void)xrt_fail_managed(exec,r.status,source);
        return (XrtTaskResult){0};
    }
    if (r.propagate) {
        (void)xrt_fail_rethrow_take(exec,&r.propagated);
        return (XrtTaskResult){0};
    }
    if (xrt_native_task_result_status(r.step.result,source)) return (XrtTaskResult){0};
    return r.step.result;
}
XRAY_API XrtTaskResult xrt_native_task_drive_step(XrtTaskStep step,uint32_t source) {
    return xrt_sched_drive_root(step,source,true);
}

#include "xnative_task_call.inc.c"
#include "xnative_task_scope.inc.c"

/* Task handles a value keeps beyond the code that made them, such as the
 * pumps of a stream. The lease is a Task array domain, which forgets its
 * scheduler before shutdown destroys the records, so a value drained after
 * the scheduler releases nothing. */
XR_FUNC XrtManagedStatus xrt_sched_handles_lease(XrtScheduler *s, void **empty) {
    XRT_PROVEN(s && empty && !*empty, "a handle lease is made into an empty output");
    XrtTaskArrayDomain *domain = NULL;
    XrtManagedStatus status = task_array_setup(s, XRT_VALUE_ARRAY_TASK_UNIT, &domain);
    if (status != XRT_MANAGED_OK) return status;
    if (!task_array_domain_retain(domain)) return XRT_MANAGED_REFCOUNT;
    task_array_share_scheduler(s);
    *empty = domain;
    return XRT_MANAGED_OK;
}
/* The task's failure is the holder's to raise, so nobody reports it. */
XR_FUNC void xrt_sched_handles_observe(void *lease, XrtTaskHandle id) {
    XrtTaskArrayDomain *domain = lease;
    XrtScheduler *s = domain ? task_array_domain_enter(domain) : NULL;
    if (!s) return;
    XrtTask *t = task_of(s, id);
    if (t) atomic_store_explicit(&t->observed, true, memory_order_relaxed);
    task_array_domain_leave(domain);
}
/* Releases each handle while the scheduler lives, then the lease. A failure
 * nobody observed is reported at the next ordinary scheduler boundary. */
XR_FUNC void xrt_sched_handles_release(void *lease, const XrtTaskHandle *ids, uint32_t count) {
    XrtTaskArrayDomain *domain = lease;
    if (!domain) return;
    XrtScheduler *s = count ? task_array_domain_enter(domain) : NULL;
    if (s) {
        for (uint32_t i = 0; i < count; ++i)
            XR_CHECK(release_shared_task_owner(s, ids[i]) == XRT_MANAGED_OK, "a lease releases each handle once");
        task_array_domain_leave(domain);
    }
    task_array_domain_drop(domain);
}
