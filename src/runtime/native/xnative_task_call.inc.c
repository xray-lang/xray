/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * A chain belongs to one pending task. Resume the innermost activation first
 * and return its result to its callers without re-entering the scheduler.
 */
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
        /* Keep this frame on the chain until the callback returns or throws.
         * An execution-level teardown can still release every owner. */
        TaskReturn call = {.current=chain->inner, .input=input};
        XrtExecutionFailure failure = {0};
        bool returned = xrt_execution_task_guard(task_call_return, &call, &failure);
        if (owns_input) xrt_managed_drop(input.managed);
        if (!returned && failure.kind == XRT_FAILURE_TEMP) xrt_execution_rethrow_take(&failure);
        if (!returned) call.next = (XrtTaskStep){.result=xrt_task_failure_result(&failure)};
        else if (call.next.result.failure && !xrt_execution_failure_copy(call.next.result.failure, &failure))
            xrt_native_managed_failure(XRT_MANAGED_REFCOUNT, call.next.result.source_id);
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
    size_t size;
    uint32_t source;
} TaskCallAllocation;

static void task_call_allocate(void *context) {
    TaskCallAllocation *allocation = context;
    if (!allocation->chain)
        allocation->chain = xrt_native_task_frame_allocate(sizeof(*allocation->chain), allocation->source);
    allocation->caller = xrt_native_task_frame_allocate(allocation->size, allocation->source);
}

XRAY_API XrtTaskStep xrt_native_task_spill_caller(XrtTaskStep callee, size_t size,
    XrtTaskResume resume, XrtTaskFrameDrop drop, void **saved, uint32_t source) {
    if (!saved || !resume || !drop || size < sizeof(XrtTaskCaller) || !callee.wait_for || !callee.resume) {
        if (callee.drop_frame) callee.drop_frame(callee.frame);
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    }
    bool nested = callee.resume == task_call_resume;
    TaskCallAllocation allocation = {.chain=nested ? callee.frame : NULL, .size=size, .source=source};
    XrtExecutionFailure failure = {0};
    if (!xrt_execution_task_guard(task_call_allocate, &allocation, &failure)) {
        if (callee.drop_frame) callee.drop_frame(callee.frame);
        if (!nested) xrt_native_task_frame_free(allocation.chain);
        xrt_execution_rethrow_take(&failure);
    }
    TaskCallChain *chain = allocation.chain;
    if (!nested) chain->inner = callee;
    *allocation.caller = (XrtTaskCaller){.resume=resume, .drop=drop, .cancel_masked=xrt_native_task_cancel_masked()};
    if (chain->last) chain->last->next = allocation.caller;
    else chain->first = allocation.caller;
    chain->last = allocation.caller;
    *saved = allocation.caller;
    return task_call_park(chain);
}
