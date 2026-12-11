/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_first.inc.c - Select the earliest terminal input on one executor
 */
/* A race watches every row of its input snapshot, one node per row, until
 * the first of them finishes. The scheduler bills the record and its nodes
 * as one allocation. */
typedef struct XrtTaskRace {
    XrtScheduler *scheduler;
    XrtManagedHeader *array;
    XrtTaskHandle promise;
    uint32_t source;
    size_t rows, bytes;
} XrtTaskRace;
_Static_assert(_Alignof(XrtTaskRace) >= _Alignof(XrtTaskWatch), "watch nodes follow an aligned race");
static XrtTaskWatch *race_watches(XrtTaskRace *race) {
    return (XrtTaskWatch *)(race + 1);
}

/* Stops every watch and frees the race. */
static void race_drop(XrtScheduler *s, XrtTaskRace *race) {
    for (size_t i = 0; i < race->rows; ++i) watch_unlink(&race_watches(race)[i]);
    xrt_managed_drop(race->array);
    xrt_managed_metadata_free(s->billing,race,race->bytes);
}

/* A registration owns its input snapshot. Revoking a waiter retires the
 * observation only when no other owner or suspended waiter still needs it. */
static bool aggregate_abandoned(XrtScheduler *s, XrtTaskHandle id, XrtTaskFrameDrop revoke, void *context) {
    XrtTask *promise = task_of(s,id);
    if (promise->owners && (promise->owners > 1 || waiters_present(promise))) {
        xrt_sched_on_wait_cancel(s,id,revoke,context);
        return false;
    }
    promise->registration.promise.revoke = NULL;
    promise->registration.promise.context = NULL;
    if (promise->owners) xrt_sched_close_wait(s,id);
    return true;
}

static void race_cancel_observation(void *context) {
    XrtTaskRace *race = context;
    XrtScheduler *s = race->scheduler;
    if (!aggregate_abandoned(s,race->promise,race_cancel_observation,race)) return;
    race_drop(s,race);
}

static void race_cancel_rest(XrtScheduler *s, const XrtArrayBacking *array,
    XrtTaskHandle winner, uint32_t source) {
    for (size_t i = 0; i < array->length; ++i) {
        XrtTaskHandle id = task_array_row(array,i);
        if (id != winner)
            XR_CHECK(xrt_sched_cancel(s,id,source) == XRT_MANAGED_OK,"each array row holds its input task");
    }
}

static void aggregate_publish_selected(XrtScheduler *s, XrtTask *promise, XrtTask *winner,
    const XrtArrayBacking *array, uint32_t source) {
    promise->state = TASK_RESOLVING;
    promise->registration.promise.revoke = NULL;
    promise->registration.promise.context = NULL;
    XrtTaskResult result = winner->step.result;
    XrtManagedStatus status = promise_copy_result(promise,&result);
    if (status == XRT_MANAGED_OK) {
        winner->observed = true;
        race_cancel_rest(s,array,winner,source);
    } else {
        promise->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(status),.source_id=source}};
        result = xrt_task_failure_result(&promise->failure);
    }
    promise->step.result = result;
    finish(s,promise);
}

/* The first row to finish wins. The race stops watching before it
 * publishes: cancelling the losers can revoke other observations. */
static void race_notify(XrtScheduler *s, XrtTask *winner, XrtTaskWatch *w) {
    XrtTaskRace *race = w->context;
    for (size_t i = 0; i < race->rows; ++i) watch_unlink(&race_watches(race)[i]);
    if (winner)
        aggregate_publish_selected(s,task_of(s,race->promise),winner,(const XrtArrayBacking *)race->array,race->source);
    race_drop(s,race);
}

static XrtManagedStatus task_first_locked(XrtManagedHeader *owner,
    uint32_t source, XrtTaskHandle *empty) {
    XrtScheduler *s = xrt_execution_tasks();
    const XrtArrayBacking *array = task_array_backing(s,owner);
    XRT_PROVEN(empty && !*empty && array, "Task.first reads a Task Array of its scheduler into an empty output");
    /* There is no first of no tasks: the same failure as reading past the end. */
    if (!array->length) return XRT_MANAGED_BOUNDS;
    XrtTask *winner = NULL;
    for (size_t i = 0; i < array->length; ++i) {
        XrtTask *task = task_of(s,task_array_row(array,i));
        XRT_PROVEN(task && !task->private_event, "a Task Array holds language tasks");
        task_watch(task);
        if (task->state == TASK_DONE && (!winner || task->completion_order < winner->completion_order))
            winner = task;
    }
    if (winner) {
        XrtManagedStatus status = xrt_sched_promise(s,empty);
        if (status == XRT_MANAGED_OK) aggregate_publish_selected(s,task_of(s,*empty),winner,array,source);
        return status;
    }
    if (array->length > (SIZE_MAX - sizeof(XrtTaskRace)) / sizeof(XrtTaskWatch)) return XRT_MANAGED_OVERFLOW;
    size_t bytes = sizeof(XrtTaskRace) + array->length * sizeof(XrtTaskWatch);
    void *storage = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing,bytes,&storage);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskHandle promise = 0;
    if (!task_array_retain_shared(s, owner)) status = XRT_MANAGED_REFCOUNT;
    else {
        status = xrt_sched_promise(s,&promise);
        if (status != XRT_MANAGED_OK) xrt_managed_drop(owner);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(s->billing,storage,bytes);
        return status;
    }
    XrtTaskRace *race = storage;
    *race = (XrtTaskRace){.scheduler=s,.array=owner,.promise=promise,.source=source,.rows=array->length,.bytes=bytes};
    for (size_t i = 0; i < race->rows; ++i) {
        XrtTaskWatch *w = &race_watches(race)[i];
        *w = (XrtTaskWatch){.notify=race_notify,.context=race};
        watch_link(task_of(s,task_array_row(array,i)),w);
    }
    xrt_sched_on_wait_cancel(s,promise,race_cancel_observation,race);
    *empty = promise;
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_task_first_checked(XrtManagedHeader *owner,
    uint32_t source, XrtTaskHandle *empty) {
    XrtScheduler *s = xrt_execution_tasks();
    xrt_sched_lock(s);
    XrtManagedStatus status = task_first_locked(owner, source, empty);
    xrt_sched_unlock(s);
    return status;
}

