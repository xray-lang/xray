/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_sched_plan.inc.c - Scalar state dispatch for parallel Plans
 *
 * KEY CONCEPT:
 *   The coordinator authenticates the class and closes every active dispatch.
 *   Workers see a bounded snapshot of lane states, never the class fields.
 */
enum { PLAN_READY, PLAN_ACTIVE, PLAN_CLOSING, PLAN_CLOSED };
enum { PLAN_DISPATCH_COMPLETE, PLAN_DISPATCH_CLOSED, PLAN_DISPATCH_ACTIVE };

typedef struct XrtPlanI64Run {
    const XrtPlanI64Dispatch *request;
    XrtPlanI64ClassFields fields;
    XrtManagedHeader *held_empty;
    size_t length;
    int64_t states[XR_MAX_WORKERS];
} XrtPlanI64Run;

XR_FUNC XrtManagedStatus xrt_sched_plan_limit(XrtScheduler *scheduler, int64_t requested, int64_t *result) {
    XRT_PROVEN(scheduler && scheduler == xrt_execution_tasks() && scheduler->core && requested >= 0 && result,
        "a Plan asks its own execution for a checked worker count");
    xrt_core_lock(scheduler->core);
    const int64_t quota = scheduler->core->proc_quota;
    xrt_core_unlock(scheduler->core);
    *result = requested && requested < quota ? requested : quota;
    return XRT_MANAGED_OK;
}

XRAY_API int64_t xrt_native_parallel_workers(int64_t requested, uint32_t source) {
    int64_t result = 0;
    XrtManagedStatus status = xrt_sched_plan_limit(xrt_execution_tasks(), requested, &result);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return result;
}

static void plan_set_lifecycle(XrtPlanI64ClassFields fields, int64_t lifecycle) {
    memcpy(fields.lifecycle, &lifecycle, sizeof(lifecycle));
}

static XrtManagedStatus plan_begin(XrtPlanI64Run *run, int64_t *disposition) {
    const XrtPlanI64Dispatch *request = run->request;
    XrtManagedStatus status = xrt_plan_i64_class_fields(request->instance, request->plan,
        request->lifecycle_field, request->lanes_field, request->empty_field, &run->fields);
    if (status != XRT_MANAGED_OK) return status;
    const XrtArrayBacking *states = (const XrtArrayBacking *)*run->fields.states;
    const XrtArrayBacking *empty = (const XrtArrayBacking *)run->fields.empty;
    int64_t lifecycle;
    memcpy(&lifecycle, run->fields.lifecycle, sizeof(lifecycle));
    XRT_PROVEN(lifecycle >= PLAN_READY && lifecycle <= PLAN_CLOSED && !empty->length &&
        states->length <= states->capacity && states->length <= XR_MAX_WORKERS &&
        (lifecycle == PLAN_CLOSED ? states == empty : states->length != 0),
        "a Plan keeps its lifecycle and lane states consistent");
    if (lifecycle == PLAN_CLOSING || lifecycle == PLAN_CLOSED) {
        *disposition = PLAN_DISPATCH_CLOSED;
    } else if (lifecycle == PLAN_ACTIVE) {
        *disposition = PLAN_DISPATCH_ACTIVE;
    } else if (request->count) {
        /* Reserve the replacement owner before activation so delayed close
         * needs neither an allocation nor a retain during failure cleanup. */
        if (!xrt_managed_retain(run->fields.empty)) return XRT_MANAGED_REFCOUNT;
        run->held_empty = run->fields.empty;
        run->length = states->length;
        memcpy(run->states, states->elements, run->length * sizeof(*run->states));
        plan_set_lifecycle(run->fields, PLAN_ACTIVE);
    }
    return XRT_MANAGED_OK;
}

static XrtManagedStatus plan_finish(XrtPlanI64Run *run, XrtManagedHeader **retired) {
    int64_t lifecycle;
    memcpy(&lifecycle, run->fields.lifecycle, sizeof(lifecycle));
    if (lifecycle == PLAN_ACTIVE) {
        plan_set_lifecycle(run->fields, PLAN_READY);
        return XRT_MANAGED_OK;
    }
    XRT_PROVEN(lifecycle == PLAN_CLOSING, "an active Plan dispatch ends active or closing");
    XrtManagedSlotLocation guard = {.owner=run->fields.states, .busy=run->fields.states_busy};
    XrtManagedStatus status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    *retired = *run->fields.states;
    *run->fields.states = run->held_empty;
    run->held_empty = NULL;
    plan_set_lifecycle(run->fields, PLAN_CLOSED);
    xrt_managed_domain_leave(guard);
    return XRT_MANAGED_OK;
}

typedef XrtManagedStatus (*XrtPlanDispatchOperation)(XrtScheduler *, XrtPlanI64Run *, int64_t workers,
    void *context, XrtExecutionFailure *);

static XrtManagedStatus plan_dispatch(XrtScheduler *scheduler, const XrtPlanI64Dispatch *request,
    XrtPlanDispatchOperation operation, void *context,
    int64_t *result, XrtExecutionFailure *failure) {
    XRT_PROVEN(scheduler && scheduler == xrt_execution_tasks() && scheduler->core && request &&
        request->count >= 0 && request->workers >= 0 && result && failure && !failure->kind,
        "a Plan dispatch runs on its own execution with checked counts and an empty failure");
    XrtPlanI64Run run = {.request=request};
    int64_t disposition = PLAN_DISPATCH_COMPLETE;
    XrtSchedCore *core = scheduler->core;
    xrt_core_lock(core);
    XrtManagedStatus status = plan_begin(&run, &disposition);
    xrt_core_unlock(core);
    if (status != XRT_MANAGED_OK) return status;
    if (run.held_empty) {
        int64_t limit = (int64_t)run.length;
        if (request->workers && request->workers < limit) limit = request->workers;
        status = operation(scheduler, &run, limit, context, failure);
        XrtManagedHeader *retired = NULL;
        xrt_core_lock(core);
        const XrtManagedStatus cleanup = plan_finish(&run, &retired);
        xrt_core_unlock(core);
        xrt_managed_drop(retired);
        xrt_managed_drop(run.held_empty);
        if (status == XRT_MANAGED_OK && !failure->kind) status = cleanup;
    }
    if (status == XRT_MANAGED_OK && !failure->kind) *result = disposition;
    return status;
}

static void plan_batch_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    const XrtPlanI64Run *run = context;
    XR_DCHECK(lane < run->length, "each active Plan lane owns its admitted state index");
    run->request->callback(run->request->context, lane, run->states[lane], begin, end);
}

static XrtManagedStatus plan_for_each(XrtScheduler *scheduler, XrtPlanI64Run *run, int64_t workers,
    void *context, XrtExecutionFailure *failure) {
    (void)context;
    return xrt_sched_batch(scheduler, (uint64_t)run->request->count, 128, workers,
        plan_batch_lane, run, failure);
}

XR_FUNC XrtManagedStatus xrt_sched_plan_i64(XrtScheduler *scheduler, const XrtPlanI64Dispatch *request,
    int64_t *result, XrtExecutionFailure *failure) {
    XRT_PROVEN(request && request->callback, "a Plan dispatch names its lane body");
    return plan_dispatch(scheduler, request, plan_for_each, NULL, result, failure);
}

typedef struct XrtPlanReduceRun {
    const XrtPlanWordReduce *request;
    const XrtPlanI64Run *plan;
    int64_t result;
} XrtPlanReduceRun;

static int64_t plan_reduce_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    const XrtPlanReduceRun *run = context;
    XR_DCHECK(lane < run->plan->length, "each reduction lane owns its admitted Plan state index");
    return run->request->lane(run->request->context, lane, run->plan->states[lane], begin, end);
}

static int64_t plan_reduce_combine(void *context, int64_t left, int64_t right) {
    const XrtPlanReduceRun *run = context;
    return run->request->combine(run->request->context, left, right);
}

static XrtManagedStatus plan_reduce(XrtScheduler *scheduler, XrtPlanI64Run *plan, int64_t workers,
    void *context, XrtExecutionFailure *failure) {
    XrtPlanReduceRun *run = context;
    run->plan = plan;
    const XrtBatchWordReduce batch = {.count=(uint64_t)plan->request->count, .grain=128,
        .requested=workers, .initial=run->request->initial, .lane=plan_reduce_lane,
        .combine=plan_reduce_combine, .context=run};
    return xrt_sched_reduce_word(scheduler, &batch, &run->result, failure);
}

XR_FUNC XrtManagedStatus xrt_sched_plan_reduce_word(XrtScheduler *scheduler, const XrtPlanWordReduce *request,
    int64_t *disposition, int64_t *result, XrtExecutionFailure *failure) {
    XRT_PROVEN(request && request->lane && request->combine && result && result != disposition,
        "a Plan reduction names its lane body, its combiner and two outputs");
    XrtPlanReduceRun run = {.request=request, .result=request->initial};
    XrtManagedStatus status = plan_dispatch(scheduler, &request->dispatch, plan_reduce, &run, disposition, failure);
    if (status == XRT_MANAGED_OK && !failure->kind && *disposition == PLAN_DISPATCH_COMPLETE)
        *result = run.result;
    return status;
}
