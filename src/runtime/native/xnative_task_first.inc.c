/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_task_first.inc.c - Select the earliest terminal input on one executor
 */
/* The rows of an Array of tasks. */
typedef struct TaskRows {
    const XrtTaskHandle *items;
    size_t count;
} TaskRows;
static TaskRows task_rows(const XrtManagedHeader *owner) {
    XrtValuePlanSpec element;
    const XrtValuePlan *plan = xrt_array_backing_inline_element(owner);
    XRT_PROVEN(plan && xrt_value_plan_view(plan, &element) == XRT_MANAGED_OK && element.kind == XRT_VALUE_TASK,
        "an aggregate waits for the rows of an Array of tasks");
    (void)element;
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    return (TaskRows){(const XrtTaskHandle *)(const void *)array->elements, array->length};
}
/* An aggregate keeps its input until a row finishes or the wait is cancelled,
 * and either can happen on another runner, so the count becomes shared. */
static XrtManagedStatus task_rows_keep(XrtScheduler *s, XrtManagedHeader *owner) {
    XrtManagedStatus status = xrt_managed_publish(s->billing, owner);
    return status != XRT_MANAGED_OK ? status : xrt_managed_retain(owner) ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;
}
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
    const uint32_t handles = task_handles(promise);
    if (handles && (handles > 1 || waiters_present(promise))) {
        xrt_sched_on_wait_cancel(s,id,revoke,context);
        return false;
    }
    promise->promise.revoke = NULL;
    promise->promise.context = NULL;
    if (handles) xrt_sched_close_wait(s,id);
    return true;
}

static void race_cancel_observation(void *context) {
    XrtTaskRace *race = context;
    XrtScheduler *s = race->scheduler;
    if (!aggregate_abandoned(s,race->promise,race_cancel_observation,race)) return;
    race_drop(s,race);
}

static void race_cancel_rest(XrtScheduler *s, TaskRows rows, XrtTask *winner, uint32_t source) {
    for (size_t i = 0; i < rows.count; ++i) {
        XrtTaskHandle id = rows.items[i];
        if (id != handle_of(winner))
            XR_CHECK(xrt_sched_cancel(s,id,source) == XRT_MANAGED_OK,"each array row holds its input task");
    }
}

static void aggregate_publish_selected(XrtScheduler *s, XrtTask *promise, XrtTask *winner,
    TaskRows rows, uint32_t source) {
    promise->state = TASK_RESOLVING;
    promise->promise.revoke = NULL;
    promise->promise.context = NULL;
    XrtTaskResult result = winner->step.result;
    XrtManagedStatus status = promise_copy_result(s,promise,&result);
    if (status == XRT_MANAGED_OK) {
        winner->observed = true;
        race_cancel_rest(s,rows,winner,source);
    } else task_managed_fatal(s, status, source);
    promise->step.result = result;
    finish(s,promise);
}

/* The first row to finish wins. The race stops watching before it
 * publishes: cancelling the losers can revoke other observations. */
static void race_notify(XrtScheduler *s, XrtTask *winner, XrtTaskWatch *w) {
    XrtTaskRace *race = w->context;
    for (size_t i = 0; i < race->rows; ++i) watch_unlink(&race_watches(race)[i]);
    if (winner)
        aggregate_publish_selected(s,task_of(s,race->promise),winner,task_rows(race->array),race->source);
    race_drop(s,race);
}

static XrtManagedStatus task_first_locked(XrtScheduler *s, XrtManagedHeader *owner,
    uint32_t source, XrtTaskHandle *empty) {
    XRT_PROVEN(empty && !*empty, "Task.first makes its task in an empty output");
    const TaskRows rows = task_rows(owner);
    /* There is no first of no tasks: the same failure as reading past the end. */
    if (!rows.count) return XRT_MANAGED_BOUNDS;
    XrtTask *winner = NULL;
    for (size_t i = 0; i < rows.count; ++i) {
        XrtTask *task = task_of(s,rows.items[i]);
        XRT_PROVEN(task && !task->private_event, "an Array of tasks holds language tasks of its own execution");
        task_watch(task);
        if (task->state == TASK_DONE && (!winner || task->completion_order < winner->completion_order))
            winner = task;
    }
    if (winner) {
        XrtManagedStatus status = xrt_sched_promise(s,empty);
        if (status == XRT_MANAGED_OK) aggregate_publish_selected(s,task_of(s,*empty),winner,rows,source);
        return status;
    }
    if (rows.count > (SIZE_MAX - sizeof(XrtTaskRace)) / sizeof(XrtTaskWatch)) return XRT_MANAGED_OVERFLOW;
    size_t bytes = sizeof(XrtTaskRace) + rows.count * sizeof(XrtTaskWatch);
    void *storage = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(s->billing,bytes,&storage);
    if (status != XRT_MANAGED_OK) return status;
    XrtTaskHandle promise = 0;
    status = task_rows_keep(s, owner);
    if (status == XRT_MANAGED_OK) {
        status = xrt_sched_promise(s,&promise);
        if (status != XRT_MANAGED_OK) xrt_managed_drop(owner);
    }
    if (status != XRT_MANAGED_OK) {
        xrt_managed_metadata_free(s->billing,storage,bytes);
        return status;
    }
    XrtTaskRace *race = storage;
    *race = (XrtTaskRace){.scheduler=s,.array=owner,.promise=promise,.source=source,.rows=rows.count,.bytes=bytes};
    for (size_t i = 0; i < race->rows; ++i) {
        XrtTaskWatch *w = &race_watches(race)[i];
        *w = (XrtTaskWatch){.notify=race_notify,.context=race};
        watch_link(task_of(s,rows.items[i]),w);
    }
    xrt_sched_on_wait_cancel(s,promise,race_cancel_observation,race);
    *empty = promise;
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_sched_task_first(XrtScheduler *s, XrtManagedHeader *tasks,
    uint32_t source, XrtTaskHandle *empty) {
    xrt_sched_lock(s);
    XrtManagedStatus status = task_first_locked(s, tasks, source, empty);
    xrt_sched_unlock(s);
    return status;
}
