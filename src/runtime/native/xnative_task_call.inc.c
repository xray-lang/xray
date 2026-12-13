/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A chain belongs to one pending task. Resume the innermost activation first
 * and return its result to its callers without re-entering the scheduler.
 */
#include "shared/xr_atomic_order.h"

typedef struct TaskCallChain {
    XrtTaskStep inner;
    XrtTaskCaller *first, *last;
    XrtExecutionFailure failure;
} TaskCallChain;

static void task_call_drop(void *context) {
    TaskCallChain *chain = context;
    if (chain->inner.drop_frame) chain->inner.drop_frame(chain->inner.frame);
    while (chain->first) {
        XrtTaskCaller *caller = chain->first;
        chain->first = caller->next;
        caller->drop(caller);
    }
    xrt_execution_failure_drop(&chain->failure);
    xrt_native_task_frame_free(chain);
}

typedef struct TaskReturn {
    XrtTaskStep current, next;
    XrtTaskResult input;
} TaskReturn;

static void task_call_return(void *context) {
    TaskReturn *call = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    xrt_sched_set_cancel_mask(scheduler, call->current.cancel_masked);
    call->next = call->current.resume(call->current.frame, call->input);
}

static XrtTaskStep task_call_resume(void *context, XrtTaskResult input);

static XrtTaskStep task_call_park(TaskCallChain *chain) {
    return (XrtTaskStep){.wait_for=chain->inner.wait_for, .resume=task_call_resume,
        .frame=chain, .drop_frame=task_call_drop, .cancel_masked=chain->inner.cancel_masked,
        .completion_only=chain->inner.completion_only, .wait_source=chain->inner.wait_source};
}

/* A resumed activation may enter another call which itself parks. Splice that
 * new inner chain before the remaining callers. Each frame is moved once. */
static XrtTaskStep task_call_wait(TaskCallChain *chain, XrtTaskStep next) {
    if (next.resume == task_call_resume) {
        TaskCallChain *nested = next.frame;
        nested->last->next = chain->first;
        chain->first = nested->first;
        if (!chain->last) chain->last = nested->last;
        chain->inner = nested->inner;
        nested->first = NULL;
        nested->inner = (XrtTaskStep){0};
        task_call_drop(nested);
    } else {
        chain->inner = next;
    }
    return task_call_park(chain);
}

static XrtTaskStep task_call_resume(void *context, XrtTaskResult input) {
    TaskCallChain *chain = context;
    bool owns_input = false;
    for (;;) {
        /* A fatal return leaves the current frame on the chain for its owner. */
        TaskReturn call = {.current=chain->inner, .input=input};
        XrtExecutionFailure failure = {0};
        bool returned = xrt_execution_task_guard(task_call_return, &call, &failure);
        if (owns_input) xrt_managed_drop(input.managed);
        if (!returned && xrt_execution_failure_is_fatal(&failure)) {
            (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
            return (XrtTaskStep){.failed=true};
        }
        if (!returned) call.next = (XrtTaskStep){.result=xrt_task_failure_result(&failure)};
        else if (call.next.result.failure && !xrt_execution_failure_copy(call.next.result.failure, &failure)) {
            (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, call.next.result.source_id);
            return (XrtTaskStep){.failed=true};
        }
        xrt_execution_failure_drop(&chain->failure);
        chain->failure = failure;
        if (call.next.result.failure) call.next.result.failure = &chain->failure;
        if (call.current.drop_frame &&
            (call.current.frame != call.next.frame || call.current.drop_frame != call.next.drop_frame))
            call.current.drop_frame(call.current.frame);
        chain->inner = (XrtTaskStep){0};
        if (call.next.wait_for) return task_call_wait(chain, call.next);
        if (!chain->first) return call.next;
        XrtTaskCaller *caller = chain->first;
        chain->first = caller->next;
        if (!chain->first) chain->last = NULL;
        caller->next = NULL;
        chain->inner = (XrtTaskStep){.resume=caller->resume, .frame=caller, .drop_frame=caller->drop, .cancel_masked=caller->cancel_masked};
        input = call.next.result;
        owns_input = xrt_task_managed_kind(input.kind);
    }
}

typedef struct TaskCallAllocation {
    TaskCallChain *chain;
    XrtTaskCaller *caller;
} TaskCallAllocation;

static XrtManagedStatus task_call_allocate(TaskCallAllocation *allocation, size_t size) {
    void *memory = NULL;
    if (!allocation->chain) {
        XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(TaskCallChain), &memory);
        if (status != XRT_MANAGED_OK) return status;
        allocation->chain = memory;
        memory = NULL;
    }
    XrtManagedStatus status = xrt_native_task_frame_allocate_checked(size, &memory);
    if (status == XRT_MANAGED_OK) allocation->caller = memory;
    return status;
}

static void task_call_release_reserved(TaskCallAllocation allocation) {
    xrt_native_task_frame_free(allocation.caller);
    xrt_native_task_frame_free(allocation.chain);
}

static XrtTaskStep task_call_attach(TaskCallChain *chain, XrtTaskCaller *caller,
    XrtTaskResume resume, XrtTaskFrameDrop drop, void **saved) {
    *caller = (XrtTaskCaller){.resume=resume, .drop=drop, .cancel_masked=xrt_native_task_cancel_masked()};
    if (chain->last) chain->last->next = caller;
    else chain->first = caller;
    chain->last = caller;
    *saved = caller;
    return task_call_park(chain);
}

XRAY_API XrtTaskStep xrt_native_task_spill_caller(XrtTaskStep callee, size_t size,
    XrtTaskResume resume, XrtTaskFrameDrop drop, void **saved, uint32_t source) {
    XRT_PROVEN(saved && resume && drop && size >= sizeof(XrtTaskCaller) && callee.wait_for && callee.resume,
        "a spilled caller waits on a resumable callee and keeps a whole caller record");
    bool nested = callee.resume == task_call_resume;
    TaskCallAllocation allocation = {.chain=nested ? callee.frame : NULL};
    XrtManagedStatus status = task_call_allocate(&allocation, size);
    if (status != XRT_MANAGED_OK) {
        if (callee.drop_frame) callee.drop_frame(callee.frame);
        if (!nested) xrt_native_task_frame_free(allocation.chain);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return (XrtTaskStep){.failed=true};
    }
    if (!nested) allocation.chain->inner = callee;
    return task_call_attach(allocation.chain, allocation.caller, resume, drop, saved);
}

typedef struct TaskCallStart {
    XrtTaskStep (*start)(void *);
    void *context;
    XrtTaskStep step;
} TaskCallStart;

static void task_call_start(void *context) {
    TaskCallStart *call = context;
    call->step = call->start(call->context);
}

XRAY_API XrtTaskStep xrt_native_task_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty, uint32_t source) {
    XRT_PROVEN(start && empty && !*empty && resume && drop && size >= sizeof(XrtTaskCaller),
        "a task call starts with its entry, resume, drop and an empty caller frame");
    TaskCallAllocation allocation = {0};
    XrtManagedStatus status = task_call_allocate(&allocation, size);
    if (status != XRT_MANAGED_OK) {
        xrt_native_task_frame_free(allocation.chain);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return (XrtTaskStep){.failed=true};
    }
    TaskCallStart call = {.start=start, .context=context};
    XrtExecutionFailure failure = {0};
    bool returned = xrt_execution_task_guard(task_call_start, &call, &failure);
    XrtTaskStep child = call.step;
    XRT_PROVEN(!returned || !child.wait_for || child.resume, "a suspended first step names its resume");
    if (!returned || !child.wait_for) {
        task_call_release_reserved(allocation);
        if (!returned) {
            (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
            return (XrtTaskStep){.failed=true};
        }
        return child;
    }
    if (child.resume == task_call_resume) {
        /* The child already owns its chain. Linking never allocates after a
         * first step can publish a wait or hand off its result destination. */
        xrt_native_task_frame_free(allocation.chain);
        allocation.chain = child.frame;
    } else {
        allocation.chain->inner = child;
    }
    return task_call_attach(allocation.chain, allocation.caller, resume, drop, empty);
}

typedef struct NativeGuardedUnit {
    XrtTaskStep inner;
    XrtManagedHeader *release;
    uint32_t source;
    bool scalar;
} NativeGuardedUnit;

static void native_unit_release(NativeGuardedUnit *guard, bool abrupt) {
    if (abrupt && guard->release)
        xrt_atomic_guard_release(guard->release, guard->source);
    xrt_managed_drop(guard->release);
    guard->release = NULL;
}

static void native_unit_step_drop(void *data) {
    NativeGuardedUnit *guard = data;
    if (guard->inner.drop_frame) guard->inner.drop_frame(guard->inner.frame);
    native_unit_release(guard, true);
    xrt_native_task_frame_free(guard);
}

typedef struct NativeUnitTurn {
    NativeGuardedUnit *guard;
    XrtTaskStep (*start)(void *);
    void *context;
    XrtTaskResult input;
    XrtTaskStep next;
    TaskCallAllocation reservation;
} NativeUnitTurn;

static void native_unit_turn(void *context) {
    NativeUnitTurn *turn = context;
    const XrtTaskStep *inner = &turn->guard->inner;
    turn->next = turn->start ? turn->start(turn->context) : inner->resume(inner->frame, turn->input);
    if (turn->next.failed) return;
    if (turn->next.wait_for) {
        XRT_PROVEN(turn->next.resume, "a suspended guarded unit step names its resume");
        return;
    }
    if (xrt_task_managed_kind(turn->next.result.kind)) xrt_managed_drop(turn->next.result.managed);
    if (xrt_native_task_result_status(turn->next.result, turn->guard->source)) return;
    XRT_PROVEN(turn->next.result.kind == XRT_TASK_VALUE, "a finished guarded unit step returns a unit value");
}

static XrtTaskStep native_unit_step_resume(void *data, XrtTaskResult input);

static XrtTaskStep native_unit_step_turn(NativeUnitTurn *turn) {
    NativeGuardedUnit *guard = turn->guard;
    const XrtExecutionFrameBoundary caller = xrt_execution_frame_boundary(xrt_value_root_current(guard->source));
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(native_unit_turn, turn, &failure);
    xrt_execution_finish_frames(caller, completed);

    XrtTaskStep old = guard->inner;
    XrtTaskStep next = turn->next;
    if (old.drop_frame && (old.frame != next.frame || old.drop_frame != next.drop_frame))
        old.drop_frame(old.frame);
    if (completed && next.wait_for) {
        guard->inner = next;
        return (XrtTaskStep){.wait_for=next.wait_for, .resume=native_unit_step_resume,
            .frame=guard, .drop_frame=native_unit_step_drop, .wait_source=next.wait_source,
            .completion_only=next.completion_only, .cancel_masked=next.cancel_masked};
    }
    if (next.drop_frame) next.drop_frame(next.frame);
    guard->inner = (XrtTaskStep){0};
    int64_t value = guard->scalar ? next.result.value : 0;
    native_unit_release(guard, !completed);
    /* On later turns the scheduler still owns the wrapper and will retire
     * it. Only the first turn owns its unsubmitted reservation directly. */
    if (turn->start) {
        task_call_release_reserved(turn->reservation);
        xrt_native_task_frame_free(guard);
    }
    if (!completed) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return (XrtTaskStep){.failed=true};
    }
    return (XrtTaskStep){.result={.kind=XRT_TASK_VALUE,.value=value}};
}

static XrtTaskStep native_unit_step_resume(void *data, XrtTaskResult input) {
    NativeUnitTurn turn = {.guard=data, .input=input};
    return native_unit_step_turn(&turn);
}

static NativeGuardedUnit *native_unit_reserve(XrtManagedHeader *cell, uint32_t source) {
    if (!xrt_managed_retain(cell)) {
        xrt_atomic_guard_release(cell, source);
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
        return NULL;
    }
    void *reserved = NULL;
    XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(NativeGuardedUnit), &reserved);
    if (status != XRT_MANAGED_OK) {
        xrt_atomic_guard_release(cell, source);
        xrt_managed_drop(cell);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return NULL;
    }
    NativeGuardedUnit *guard = reserved;
    *guard = (NativeGuardedUnit){.release=cell, .source=source};
    return guard;
}

XR_FUNC XrtTaskStep xrt_task_guarded_unit_step(XrtTaskStep (*start)(void *), void *context,
    XrtManagedHeader *cell, uint32_t source) {
    NativeUnitTurn turn = {.guard=native_unit_reserve(cell, source), .start=start, .context=context};
    if (!turn.guard) return (XrtTaskStep){.failed=true};
    return native_unit_step_turn(&turn);
}

XR_FUNC XrtTaskStep xrt_task_guarded_unit_start_caller(XrtTaskStep (*start)(void *), void *context,
    size_t size, XrtTaskResume resume, XrtTaskFrameDrop drop, void **empty, XrtManagedHeader *cell, uint32_t source, bool scalar) {
    NativeGuardedUnit *guard = native_unit_reserve(cell, source);
    if (!guard) return (XrtTaskStep){.failed=true};
    guard->scalar = scalar;
    XRT_PROVEN(empty && !*empty && resume && drop && size >= sizeof(XrtTaskCaller),
        "a guarded task call has its resume, drop and an empty caller frame");
    NativeUnitTurn turn = {.guard=guard, .start=start, .context=context};
    XrtManagedStatus status = task_call_allocate(&turn.reservation, size);
    if (status != XRT_MANAGED_OK) {
        task_call_release_reserved(turn.reservation);
        native_unit_step_drop(guard);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return (XrtTaskStep){.failed=true};
    }
    XrtTaskStep child = native_unit_step_turn(&turn);
    if (!child.wait_for) return child;
    turn.reservation.chain->inner = child;
    return task_call_attach(turn.reservation.chain, turn.reservation.caller, resume, drop, empty);
}
