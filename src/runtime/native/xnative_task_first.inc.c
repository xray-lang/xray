/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_first.inc.c - Select the earliest terminal input on one executor
 */
typedef struct XrtTaskRace {
    struct XrtTaskRace *next;
    XrtSingleScheduler *scheduler;
    XrtManagedHeader *array;
    XrtTaskId promise;
    uint32_t source;
} XrtTaskRace;

static void race_drop(XrtSingleScheduler *s, XrtTaskRace **link) {
    XrtTaskRace *race = *link;
    *link = race->next;
    xrt_managed_drop(race->array);
    xrt_managed_metadata_free(s->billing,race,sizeof(*race));
}

/* A registration owns its input snapshot. Revoking a waiter retires the
 * observation only when no other owner or suspended waiter still needs it. */
static bool aggregate_abandoned(XrtSingleScheduler *s, XrtTaskId id, XrtTaskFrameDrop revoke, void *context) {
    XrtSingleTask *promise = lookup(s,id);
    if (promise->owners && (promise->owners > 1 || promise->waiting_first)) {
        xrt_single_on_wait_cancel(s,id,revoke,context);
        return false;
    }
    promise->registration.promise.revoke = NULL;
    promise->registration.promise.context = NULL;
    if (promise->owners) xrt_single_close_wait(s,id);
    return true;
}

static void race_cancel_observation(void *context) {
    XrtTaskRace *race = context;
    XrtSingleScheduler *s = race->scheduler;
    if (!aggregate_abandoned(s,race->promise,race_cancel_observation,race)) return;
    XrtTaskRace **link = &s->races;
    while (*link != race) link = &(*link)->next;
    race_drop(s,link);
}

static void race_cancel_rest(XrtSingleScheduler *s, const XrtArrayBacking *array,
    XrtTaskId winner, uint32_t source) {
    for (size_t i = 0; i < array->length; ++i) {
        XrtTaskId id = task_array_row(array,i);
        if (id != winner)
            XR_CHECK(xrt_single_cancel(s,id,source) == XRT_MANAGED_OK,"each array row holds its input task");
    }
}

static void aggregate_publish_selected(XrtSingleScheduler *s, XrtSingleTask *promise, XrtSingleTask *winner,
    const XrtArrayBacking *array, uint32_t source) {
    promise->state = TASK_RESOLVING;
    promise->registration.promise.revoke = NULL;
    promise->registration.promise.context = NULL;
    XrtTaskResult result = winner->step.result;
    XrtManagedStatus status = promise_copy_result(promise,&result);
    if (status == XRT_MANAGED_OK) {
        winner->observed = true;
        race_cancel_rest(s,array,winner->id,source);
    } else {
        promise->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(status),.source_id=source}};
        result = xrt_task_failure_result(&promise->failure);
    }
    promise->step.result = result;
    finish(s,promise);
}

static void race_finished(XrtSingleScheduler *s, XrtSingleTask *winner) {
    XrtTaskRace **link = &s->races;
    while (*link) {
        XrtTaskRace *race = *link;
        const XrtArrayBacking *array = (const XrtArrayBacking *)race->array;
        size_t i = 0;
        while (i < array->length && task_array_row(array,i) != winner->id) ++i;
        if (i == array->length) {
            link = &race->next;
            continue;
        }
        /* Cancelling a worker can synchronously revoke its own nested race. */
        *link = race->next;
        aggregate_publish_selected(s,lookup(s,race->promise),winner,array,race->source);
        xrt_managed_drop(race->array);
        xrt_managed_metadata_free(s->billing,race,sizeof(*race));
        link = &s->races;
    }
}

static XrtManagedStatus task_first_locked(XrtManagedHeader *owner,
    uint32_t source, XrtTaskId *empty) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    const XrtArrayBacking *array = task_array_backing(s,owner);
    if (!empty || *empty || !array || !array->length) return XRT_MANAGED_ARGUMENT;
    XrtSingleTask *winner = NULL;
    for (size_t i = 0; i < array->length; ++i) {
        XrtSingleTask *task = lookup(s,task_array_row(array,i));
        if (!task || task->private_event) return XRT_MANAGED_ARGUMENT;
        task_watch(task);
        if (task->state == TASK_DONE && (!winner || task->completion_order < winner->completion_order))
            winner = task;
    }
    if (winner) {
        XrtManagedStatus status = xrt_single_promise(s,empty);
        if (status == XRT_MANAGED_OK) aggregate_publish_selected(s,lookup(s,*empty),winner,array,source);
        return status;
    }
    void *storage = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing,sizeof(XrtTaskRace),&storage);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskId promise = 0;
    if (!xrt_managed_retain(owner)) status = XRT_MANAGED_REFCOUNT;
    else {
        status = xrt_single_promise(s,&promise);
        if (status != XRT_MANAGED_OK) xrt_managed_drop(owner);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(s->billing,storage,sizeof(XrtTaskRace));
        return status;
    }
    XrtTaskRace *race = storage;
    *race = (XrtTaskRace){s->races,s,owner,promise,source};
    s->races = race;
    xrt_single_on_wait_cancel(s,promise,race_cancel_observation,race);
    *empty = promise;
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_task_first_checked(XrtManagedHeader *owner,
    uint32_t source, XrtTaskId *empty) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_lock(s);
    XrtManagedStatus status = task_first_locked(owner, source, empty);
    xrt_single_unlock(s);
    return status;
}

