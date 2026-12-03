/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_task_array.h"
#include "xray_native_values.h"

typedef struct TaskArrayRead {
    const XrtManagedHeader *array;
    int64_t index;
} TaskArrayRead;
static void task_array_read_failure(void *context) {
    TaskArrayRead *read=context;
    (void)xrt_native_task_array_get(read->array,read->index,1);
}
static void check_task_array_read_rejected(const XrtManagedHeader *array, int64_t index) {
    TaskArrayRead read={array,index};
    XrtExecutionFailure failure={0};
    CHECK(!xrt_execution_task_guard(task_array_read_failure,&read,&failure));
    CHECK(failure.kind==XRT_FAILURE_VALUE && failure.detail.value.source_id==1);
    xrt_execution_failure_drop(&failure);
}
static void task_array_owners(void *context) {
    XrtManagedHeader **survivor=context;
    XrtManagedRoot *root=xrt_native_managed_root(1);
    XrtSingleScheduler *s=xrt_execution_tasks();
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,4,&frame)==XRT_MANAGED_OK);
    XrtPlace binding={.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtPlace snapshot={.frame=frame,.slot=1,.nulls=XRT_PLACE_NONNULL};
    int64_t arg=42;
    XrtTaskId id=xrt_native_task_spawn(scalar,&arg,1,1);
    /* A failed construction after one good row must release only that row. */
    XrtTaskId source[]={id,0};
    CHECK(xrt_native_task_array_create_checked(frame,0,XRT_VALUE_ARRAY_TASK_I64,source,2)==XRT_MANAGED_ARGUMENT);
    source[1]=id;
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,source,2,1);
    XrtManagedHeader *old=NULL,*current=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&old)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_array_length(old,1)==2 && xrt_task_array_matches(old,XRT_VALUE_ARRAY_TASK_I64));
    CHECK(!xrt_task_array_matches(old,XRT_VALUE_ARRAY_TASK_UNIT));
    CHECK(xrt_place_copy_replace(snapshot,binding,NULL)==XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,0);
    XrtManagedStatus denied=xrt_native_task_array_push_checked(binding,frame,2,id);
    CHECK(denied==XRT_MANAGED_OOM || denied==XRT_MANAGED_LIMIT);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_native_task_array_push_checked(binding,frame,2,0)==XRT_MANAGED_ARGUMENT);
    CHECK(xrt_managed_slot_borrow(frame,0,&current)==XRT_MANAGED_OK && current==old);
    current=NULL;
    CHECK(xrt_managed_slot_borrow(frame,2,&current)==XRT_MANAGED_OK && !current);
    xrt_native_task_array_push(binding,frame,2,id,1);
    CHECK(xrt_managed_slot_borrow(frame,0,&current)==XRT_MANAGED_OK && current!=old);
    CHECK(xrt_native_task_array_length(current,1)==3 && xrt_native_task_array_length(old,1)==2);
    /* Unique spare capacity needs only an additional handle owner. */
    xrt_billing_owner_fail_after(s->billing,0);
    xrt_native_task_array_push(binding,frame,2,id,1);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_native_task_array_length(current,1)==4);
    check_task_array_read_rejected(current,-1);
    check_task_array_read_rejected(current,4);
    XrtTaskId a=xrt_native_task_array_get(old,1,1), b=xrt_native_task_array_get(current,3,1);
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_drop(frame,0)==XRT_MANAGED_OK && xrt_managed_slot_drop(frame,1)==XRT_MANAGED_OK);
    CHECK(a==b && xrt_native_task_await(a,1).value==42);
    xrt_native_task_release(a,1);
    CHECK(xrt_native_task_await(b,1).value==42);
    xrt_native_task_release(b,1);
    CHECK(!s->live);
    id=xrt_native_task_spawn(scalar,&arg,1,1);
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,&id,1,1);
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_take(frame,0,survivor)==XRT_MANAGED_OK);
    xrt_native_task_array_create(frame,3,XRT_VALUE_ARRAY_TASK_UNIT,NULL,0,1);
    XrtManagedHeader *unit=NULL;
    CHECK(xrt_managed_slot_borrow(frame,3,&unit)==XRT_MANAGED_OK);
    CHECK(xrt_task_array_matches(unit,XRT_VALUE_ARRAY_TASK_UNIT) && !xrt_task_array_matches(unit,XRT_VALUE_ARRAY_TASK_I64));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
}
static void task_array_other_execution(void *context) {
    XrtManagedHeader *owner=context;
    CHECK(xrt_task_array_matches(owner,XRT_VALUE_ARRAY_TASK_I64));
    /* Equal numeric task ids from another execution cannot make this a live
     * element of the new scheduler. The old backing can still be destroyed. */
    int64_t arg=0;
    XrtTaskId id=xrt_native_task_spawn(scalar,&arg,1,1);
    check_task_array_read_rejected(owner,0);
    xrt_managed_drop(owner);
    CHECK(xrt_native_task_await(id,1).value==0);
    xrt_native_task_release(id,1);
}

static void task_array_drop_slot(void *frame) {
    CHECK(xrt_managed_slot_drop(frame,0)==XRT_MANAGED_OK);
}
static void task_array_unobserved(void) {
    XrtManagedFrame *frame=NULL;
    XrtManagedRoot *root=xrt_native_managed_root(1);
    CHECK(xrt_managed_frame_enter(root,1,&frame)==XRT_MANAGED_OK);
    XrtTaskId failed=xrt_native_task_spawn(fail,NULL,0,1);
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,&failed,1,1);
    xrt_native_task_release(failed,1);
    int64_t arg=42;
    XrtTaskId next=xrt_native_task_spawn(scalar,&arg,1,1);
    CHECK(xrt_native_task_await(next,1).value==42);
    xrt_native_task_release(next,1);
    XrtExecutionFailure failure={0};
    CHECK(xrt_execution_task_guard(task_array_drop_slot,frame,&failure));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
    /* The regular execution boundary still reports the unobserved panic. */
}

static void task_array_first(void *context) {
    (void)context;
    XrtSingleScheduler *s=xrt_execution_tasks();
    XrtManagedRoot *root=xrt_native_managed_root(1);
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame)==XRT_MANAGED_OK);
    int64_t a=17,b=29;
    XrtTaskId first=xrt_native_task_spawn(scalar,&a,1,1);
    XrtTaskId later=xrt_native_task_spawn(scalar,&b,1,1);
    XrtTaskId rows[]={later,first,first};
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,rows,3,1);
    XrtManagedHeader *array=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&array)==XRT_MANAGED_OK);
    XrtTaskId race=0,second=0;
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_native_task_first_checked(array,1,&race)==XRT_MANAGED_OOM && !race);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    XrtTaskId abandoned=0;
    CHECK(xrt_native_task_first_checked(array,1,&abandoned)==XRT_MANAGED_OK && s->races);
    xrt_native_task_release(abandoned,1);
    CHECK(!s->races);
    CHECK(xrt_native_task_first_checked(array,1,&race)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_first_checked(array,1,&second)==XRT_MANAGED_OK);
    XrtTaskResult result={0};
    bool ready=true;
    CHECK(xrt_single_poll(s,race,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_single_await(s,race,&result)==XRT_MANAGED_OK && result.value==17);
    CHECK(xrt_single_poll(s,second,&ready,&result)==XRT_MANAGED_OK && ready && result.value==17);
    CHECK(xrt_single_poll(s,later,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_single_await(s,later,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    XrtTaskId historical=0;
    CHECK(xrt_native_task_first_checked(array,1,&historical)==XRT_MANAGED_OK && historical==first);
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
    xrt_native_task_release(historical,1);
    xrt_native_task_release(first,1);
    xrt_native_task_release(later,1);
    xrt_native_task_release(race,1);
    xrt_native_task_release(second,1);
    CHECK(!s->live && !s->races);
}
