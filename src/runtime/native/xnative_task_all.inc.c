/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include <stdlib.h>

typedef struct XrtAllInput {
    XrtTaskId id;
    bool finished;
} XrtAllInput;

typedef struct XrtTaskAll {
    struct XrtTaskAll *next;
    XrtSingleScheduler *scheduler;
    XrtManagedHeader *owner;
    XrtTaskId promise;
    uint32_t source;
    size_t bytes, distinct, remaining;
} XrtTaskAll;

/* The scheduler bills the header and all pending rows as one allocation. */
_Static_assert(_Alignof(XrtTaskAll) >= _Alignof(XrtAllInput), "pending rows follow an aligned header");
static XrtAllInput *all_inputs(XrtTaskAll *group) {
    return (XrtAllInput *)(group + 1);
}

static int all_compare_inputs(const void *left, const void *right) {
    XrtTaskId a=((const XrtAllInput *)left)->id, b=((const XrtAllInput *)right)->id;
    return (a>b)-(a<b);
}

static void all_free(XrtSingleScheduler *s, XrtTaskAll *group) {
    xrt_managed_drop(group->owner);
    xrt_managed_metadata_free(s->billing,group,group->bytes);
}
static void all_drop(XrtSingleScheduler *s, XrtTaskAll **link) {
    XrtTaskAll *group=*link;
    *link=group->next;
    all_free(s,group);
}

static void all_cancel_observation(void *context) {
    XrtTaskAll *group=context;
    XrtSingleScheduler *s=group->scheduler;
    if (!aggregate_abandoned(s,group->promise,all_cancel_observation,group)) return;
    XrtTaskAll **link=&s->all_groups;
    while (*link!=group) link=&(*link)->next;
    all_drop(s,link);
}

/* Build one ordinary Array<i64> at the point all values are available. The
 * input snapshot pins each producer throughout this single, ordered pass.
 * The last input can finish on any runner, between the steps of other tasks,
 * so the Array is built in a private frame chain: never in one a task owns,
 * the root task's included. */
static XrtManagedStatus all_collect(XrtSingleScheduler *s, const XrtArrayBacking *array,
    XrtManagedHeader **empty) {
    const XrtBackingTypes *types=NULL;
    XrtBillingOwner *billing=NULL;
    XrtManagedFrame *frame=NULL;
    XrtManagedRoot *root=NULL;
    XrtManagedStatus status=xrt_native_values_backings(s->values,&types);
    if (status==XRT_MANAGED_OK) status=xrt_native_values_prepare(s->values,&billing);
    if (status==XRT_MANAGED_OK) status=xrt_managed_root_new(billing,&root);
    if (status==XRT_MANAGED_OK) status=xrt_managed_frame_enter(root,1,&frame);
    if (status!=XRT_MANAGED_OK) {
        XR_CHECK(xrt_managed_root_destroy(&root)==XRT_MANAGED_OK,"an unused collection root is released");
        return status;
    }
    status=xrt_array_backing_i64_create(frame,0,types,NULL,0,array->length);
    if (status==XRT_MANAGED_OK) {
        status=xrt_managed_slot_take(frame,0,empty);
        XR_CHECK(status==XRT_MANAGED_OK,"constructed Array has one transferable owner");
        XrtArrayBacking *values=(XrtArrayBacking *)*empty;
        for (size_t i=0; i<array->length; ++i) {
            XrtSingleTask *task=lookup(s,task_array_row(array,i));
            XR_CHECK(task->state==TASK_DONE && task->step.result.kind==XRT_TASK_VALUE,"successful i64 input");
            memcpy(values->elements+i*sizeof(int64_t),&task->step.result.value,sizeof(int64_t));
        }
        values->length=array->length;
    }
    XR_CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK,"collection releases its empty frame");
    XR_CHECK(xrt_managed_root_destroy(&root)==XRT_MANAGED_OK,"collection releases its private frame chain");
    return status;
}

static void all_publish(XrtSingleScheduler *s, XrtSingleTask *promise, XrtSingleTask *failure,
    const XrtArrayBacking *array, uint32_t source) {
    if (failure && !xrt_task_managed_kind(failure->step.result.kind)) {
        aggregate_publish_selected(s,promise,failure,array,source);
        return;
    }
    promise->state=TASK_RESOLVING;
    promise->registration.promise.revoke=NULL;
    promise->registration.promise.context=NULL;
    XrtManagedHeader *values=NULL;
    XrtManagedStatus status=failure ? XRT_MANAGED_ARGUMENT : all_collect(s,array,&values);
    XrtTaskResult result = {.kind=XRT_TASK_ARRAY_I64,.managed=values};
    if (status == XRT_MANAGED_OK) status = task_result_publish(s, &result);
    if (status==XRT_MANAGED_OK) {
        promise->step.result=result;
    } else {
        xrt_managed_drop(values);
        promise->failure=(XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
            .detail.value={.status=xrt_managed_value_status(status),.source_id=source}};
        promise->step.result=xrt_task_failure_result(&promise->failure);
    }
    finish(s,promise);
}

static void all_finished(XrtSingleScheduler *s, XrtSingleTask *task) {
    XrtTaskAll **link=&s->all_groups;
    while (*link) {
        XrtTaskAll *group=*link;
        XrtAllInput key={.id=task->id};
        XrtAllInput *input=bsearch(&key,all_inputs(group),group->distinct,sizeof(key),all_compare_inputs);
        if (!input || input->finished) {
            link=&group->next;
            continue;
        }
        input->finished=true;
        --group->remaining;
        if (task->step.result.kind==XRT_TASK_VALUE && group->remaining) {
            link=&group->next;
            continue;
        }
        *link=group->next;
        all_publish(s,lookup(s,group->promise),task->step.result.kind==XRT_TASK_VALUE?NULL:task,
            (const XrtArrayBacking *)group->owner,group->source);
        all_free(s,group);
        /* Cancelling a losing task can revoke another aggregate synchronously. */
        link=&s->all_groups;
    }
}

static XrtManagedStatus task_all_locked(XrtManagedHeader *owner,
    uint32_t source, XrtTaskId *empty) {
    XrtSingleScheduler *s=xrt_execution_tasks();
    const XrtArrayBacking *array=task_array_backing(s,owner);
    if (!empty || *empty || !array || !xrt_task_array_matches(owner,XRT_VALUE_ARRAY_TASK_I64))
        return XRT_MANAGED_ARGUMENT;
    XrtSingleTask *failure=NULL;
    size_t pending=0;
    for (size_t i=0; i<array->length; ++i) {
        XrtSingleTask *task=lookup(s,task_array_row(array,i));
        if (!task || task->private_event) return XRT_MANAGED_ARGUMENT;
        /* From here on, every unfinished input reports its completion under the lock. */
        task_watch(task);
        if (task->state!=TASK_DONE) ++pending;
        else if (task->step.result.kind!=XRT_TASK_VALUE && (!failure || task->completion_order<failure->completion_order))
            failure=task;
    }
    if (!pending || failure) {
        XrtManagedStatus status=xrt_single_promise(s,empty);
        if (status==XRT_MANAGED_OK) all_publish(s,lookup(s,*empty),failure,array,source);
        return status;
    }
    if (pending>(SIZE_MAX-sizeof(XrtTaskAll))/sizeof(XrtAllInput)) return XRT_MANAGED_OVERFLOW;
    size_t bytes=sizeof(XrtTaskAll)+pending*sizeof(XrtAllInput);
    void *block=NULL;
    XrtManagedStatus status=xrt_managed_metadata_allocate(s->billing,bytes,&block);
    if (status!=XRT_MANAGED_OK) return status;
    /* A runner sets DONE without the lock and delivers the completion under
     * it afterwards, so inputs can finish after the first pass. This pass
     * alone decides: an input it finds unfinished reports to the group later,
     * and one it finds finished is settled here. States only advance, so the
     * first pass's count bounds the rows. */
    XrtAllInput *inputs=(XrtAllInput *)((XrtTaskAll *)block+1);
    size_t n=0;
    for (size_t i=0; i<array->length; ++i) {
        XrtTaskId id=task_array_row(array,i);
        XrtSingleTask *task=lookup(s,id);
        if (task->state!=TASK_DONE) inputs[n++]=(XrtAllInput){.id=id};
        else if (task->step.result.kind!=XRT_TASK_VALUE && (!failure || task->completion_order<failure->completion_order))
            failure=task;
    }
    XR_CHECK(n<=pending,"inputs only finish between the passes");
    if (!n || failure) {
        xrt_managed_metadata_free(s->billing,block,bytes);
        status=xrt_single_promise(s,empty);
        if (status==XRT_MANAGED_OK) all_publish(s,lookup(s,*empty),failure,array,source);
        return status;
    }
    if (!xrt_managed_retain(owner)) status=XRT_MANAGED_REFCOUNT;
    else {
        status=xrt_single_promise(s,empty);
        if (status!=XRT_MANAGED_OK) xrt_managed_drop(owner);
    }
    if (status!=XRT_MANAGED_OK) {
        xrt_managed_metadata_free(s->billing,block,bytes);
        return status;
    }
    XrtTaskAll *group=block;
    *group=(XrtTaskAll){.next=s->all_groups,.scheduler=s,.owner=owner,.promise=*empty,.source=source,.bytes=bytes};
    qsort(inputs,n,sizeof(XrtAllInput),all_compare_inputs);
    for (size_t i=0; i<n; ++i) {
        if (!i || inputs[i-1].id!=inputs[i].id)
            inputs[group->distinct++]=inputs[i];
    }
    group->remaining=group->distinct;
    s->all_groups=group;
    xrt_single_on_wait_cancel(s,*empty,all_cancel_observation,group);
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_native_task_all_i64_checked(XrtManagedHeader *owner,
    uint32_t source, XrtTaskId *empty) {
    XrtSingleScheduler *s = xrt_execution_tasks();
    xrt_single_lock(s);
    XrtManagedStatus status = task_all_locked(owner, source, empty);
    xrt_single_unlock(s);
    return status;
}

