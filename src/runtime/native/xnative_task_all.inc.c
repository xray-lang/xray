/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* A group watches each row that was pending when it registered, one node
 * per row; a task listed twice reports to both. The scheduler bills the
 * header and its nodes as one allocation. */
typedef struct XrtTaskAll {
    XrtScheduler *scheduler;
    XrtManagedHeader *owner;
    /* The type of the Array that collects the results. */
    XrtManagedOps *output;
    XrtTaskHandle promise;
    uint32_t source;
    size_t bytes, rows, remaining;
} XrtTaskAll;
_Static_assert(_Alignof(XrtTaskAll) >= _Alignof(XrtTaskWatch), "watch nodes follow an aligned header");
static XrtTaskWatch *all_watches(XrtTaskAll *group) {
    return (XrtTaskWatch *)(group + 1);
}

/* Stops every watch and frees the group. */
static void all_drop(XrtScheduler *s, XrtTaskAll *group) {
    for (size_t i=0; i<group->rows; ++i) watch_unlink(&all_watches(group)[i]);
    xrt_managed_drop(group->owner);
    xrt_managed_ops_drop(group->output);
    xrt_managed_metadata_free(s->billing,group,group->bytes);
}

static void all_cancel_observation(void *context) {
    XrtTaskAll *group=context;
    XrtScheduler *s=group->scheduler;
    if (!aggregate_abandoned(s,group->promise,all_cancel_observation,group)) return;
    all_drop(s,group);
}

static bool task_result_failed(const XrtTask *task) {
    return task->step.result.kind==XRT_TASK_ERROR || task->step.result.kind==XRT_TASK_CANCELLED;
}
/* The result of one input as a row of the output. The input snapshot pins it. */
static XrtArrayRowSource all_row(void *context, size_t index) {
    const TaskRows *rows=context;
    const XrtTask *task=(const XrtTask *)rows->items[index];
    XR_CHECK(task->state==TASK_DONE && !task_result_failed(task),"every collected input succeeded");
    const XrtTaskResult *result=&task->step.result;
    return xrt_task_managed_kind(result->kind) ?
        (XrtArrayRowSource){.owner=result->managed,.lane=result->kind==XRT_TASK_ARRAY} : (XrtArrayRowSource){.word=result->value};
}
static void all_publish(XrtScheduler *s, XrtTask *promise, XrtTask *failure,
    TaskRows rows, XrtManagedOps *output, uint32_t source) {
    if (failure) {
        aggregate_publish_selected(s,promise,failure,rows,source);
        return;
    }
    promise->state=TASK_RESOLVING;
    promise->promise.revoke=NULL;
    promise->promise.context=NULL;
    XrtManagedHeader *values=NULL;
    XrtManagedStatus status=xrt_array_backing_collect(output,rows.count,all_row,&rows,&values);
    XrtTaskResult result = {.kind=XRT_TASK_ARRAY,.managed=values};
    if (status == XRT_MANAGED_OK) status = task_result_publish(s, &result);
    if (status==XRT_MANAGED_OK) {
        promise->step.result=result;
    } else {
        task_managed_fatal(s, status, source);
    }
    finish(s,promise);
}

/* A failed row, or the last pending one, settles the group. It stops
 * watching before it publishes: cancelling the other rows can revoke other
 * observations. */
static void all_notify(XrtScheduler *s, XrtTask *task, XrtTaskWatch *w) {
    XrtTaskAll *group=w->context;
    if (task && --group->remaining && !task_result_failed(task)) return;
    for (size_t i=0; i<group->rows; ++i) watch_unlink(&all_watches(group)[i]);
    if (task)
        all_publish(s,task_of(s,group->promise),task_result_failed(task)?task:NULL,
            task_rows(group->owner),group->output,group->source);
    all_drop(s,group);
}

static XrtManagedStatus task_all_locked(XrtScheduler *s, XrtManagedHeader *owner,
    XrtManagedOps *output, uint32_t source, XrtTaskHandle *empty) {
    XRT_PROVEN(empty && !*empty, "Task.all makes its task in an empty output");
    const TaskRows rows=task_rows(owner);
    XrtTask *failure=NULL;
    size_t pending=0;
    for (size_t i=0; i<rows.count; ++i) {
        XrtTask *task=task_of(s,rows.items[i]);
        XRT_PROVEN(task && !task->private_event, "an Array of tasks holds language tasks of its own execution");
        /* From here on, every unfinished input reports its completion under the lock. */
        task_watch(task);
        if (task->state!=TASK_DONE) ++pending;
        else if (task_result_failed(task) && (!failure || task->completion_order<failure->completion_order))
            failure=task;
    }
    if (!pending || failure) {
        XrtManagedStatus status=xrt_sched_promise(s,empty);
        if (status==XRT_MANAGED_OK) all_publish(s,task_of(s,*empty),failure,rows,output,source);
        return status;
    }
    if (pending>(SIZE_MAX-sizeof(XrtTaskAll))/sizeof(XrtTaskWatch)) return XRT_MANAGED_OVERFLOW;
    size_t bytes=sizeof(XrtTaskAll)+pending*sizeof(XrtTaskWatch);
    void *block=NULL;
    XrtManagedStatus status=xrt_managed_metadata_allocate(s->billing,bytes,&block);
    if (status!=XRT_MANAGED_OK) return status;
    /* A runner sets DONE without the lock and delivers the completion under
     * it afterwards, so inputs can finish after the first pass. This pass
     * alone decides: an input it finds unfinished reports to the group later,
     * and one it finds finished is settled here. States only advance, so the
     * first pass's count bounds the rows. */
    XrtTaskAll *group=block;
    size_t n=0;
    for (size_t i=0; i<rows.count; ++i) {
        XrtTask *task=task_of(s,rows.items[i]);
        if (task->state!=TASK_DONE) all_watches(group)[n++]=(XrtTaskWatch){.notify=all_notify,.context=group,.task=task};
        else if (task_result_failed(task) && (!failure || task->completion_order<failure->completion_order))
            failure=task;
    }
    XR_CHECK(n<=pending,"inputs only finish between the passes");
    if (!n || failure) {
        xrt_managed_metadata_free(s->billing,block,bytes);
        status=xrt_sched_promise(s,empty);
        if (status==XRT_MANAGED_OK) all_publish(s,task_of(s,*empty),failure,rows,output,source);
        return status;
    }
    if (!xrt_managed_ops_retain(output)) status=XRT_MANAGED_REFCOUNT;
    else {
        status=task_rows_keep(s,owner);
        if (status==XRT_MANAGED_OK) {
            status=xrt_sched_promise(s,empty);
            if (status!=XRT_MANAGED_OK) xrt_managed_drop(owner);
        }
        if (status!=XRT_MANAGED_OK) xrt_managed_ops_drop(output);
    }
    if (status!=XRT_MANAGED_OK) {
        xrt_managed_metadata_free(s->billing,block,bytes);
        return status;
    }
    *group=(XrtTaskAll){.scheduler=s,.owner=owner,.output=output,.promise=*empty,.source=source,.bytes=bytes,.rows=n,.remaining=n};
    for (size_t i=0; i<n; ++i) watch_link(all_watches(group)[i].task,&all_watches(group)[i]);
    xrt_sched_on_wait_cancel(s,*empty,all_cancel_observation,group);
    return XRT_MANAGED_OK;
}

XR_FUNC XrtManagedStatus xrt_sched_task_all(XrtScheduler *s, XrtManagedHeader *tasks, XrtManagedOps *output,
    uint32_t source, XrtTaskHandle *empty) {
    xrt_sched_lock(s);
    XrtManagedStatus status = task_all_locked(s, tasks, output, source, empty);
    xrt_sched_unlock(s);
    return status;
}
