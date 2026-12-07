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
    XrtScheduler *s=xrt_execution_tasks();
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,4,&frame)==XRT_MANAGED_OK);
    XrtPlace binding={.frame=frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtPlace snapshot={.frame=frame,.slot=1,.nulls=XRT_PLACE_NONNULL};
    int64_t arg=42;
    XrtTaskHandle id=xrt_native_task_spawn(scalar,&arg,1,1,NULL,0);
    /* A failed construction after one good row must release only that row. */
    XrtTaskHandle source[]={id,0};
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
    /* The unique backing is full. Both allocation denial and an invalid
     * appended handle must leave all four existing owners intact. */
    xrt_billing_owner_fail_after(s->billing,0);
    denied=xrt_native_task_array_push_checked(binding,frame,2,id);
    CHECK(denied==XRT_MANAGED_OOM || denied==XRT_MANAGED_LIMIT);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_native_task_array_push_checked(binding,frame,2,0)==XRT_MANAGED_ARGUMENT);
    XrtManagedHeader *grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK && grown==current);
    CHECK(xrt_native_task_array_length(grown,1)==4);
    int64_t other_arg=7;
    XrtTaskHandle other=xrt_native_task_spawn(scalar,&other_arg,1,1,NULL,0);
    xrt_native_task_array_push(binding,frame,2,other,1);
    xrt_native_task_release(other,1);
    grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_array_length(grown,1)==5 && xrt_native_task_array_length(old,1)==2);
    XrtTaskHandle last=xrt_native_task_array_get(grown,4,1);
    CHECK(xrt_native_task_await(last,1).value==7);
    xrt_native_task_release(last,1);
    /* Grow again with an item already owned by multiple transferred rows. */
    for (size_t i=0;i<4;++i) xrt_native_task_array_push(binding,frame,2,id,1);
    grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK && xrt_native_task_array_length(grown,1)==9);
    last=xrt_native_task_array_get(grown,8,1);
    CHECK(last==id);
    xrt_native_task_release(last,1);
    XrtTaskHandle a=xrt_native_task_array_get(old,1,1), b=xrt_native_task_array_get(grown,3,1);
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_drop(frame,0)==XRT_MANAGED_OK && xrt_managed_slot_drop(frame,1)==XRT_MANAGED_OK);
    CHECK(a==b && xrt_native_task_await(a,1).value==42);
    xrt_native_task_release(a,1);
    CHECK(xrt_native_task_await(b,1).value==42);
    xrt_native_task_release(b,1);
    CHECK(!xrt_sched_live(s));
    id=xrt_native_task_spawn(scalar,&arg,1,1,NULL,0);
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,&id,1,1);
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_take(frame,0,survivor)==XRT_MANAGED_OK);
    xrt_native_task_array_create(frame,3,XRT_VALUE_ARRAY_TASK_UNIT,NULL,0,1);
    XrtManagedHeader *unit=NULL;
    CHECK(xrt_managed_slot_borrow(frame,3,&unit)==XRT_MANAGED_OK);
    CHECK(xrt_task_array_matches(unit,XRT_VALUE_ARRAY_TASK_UNIT) && !xrt_task_array_matches(unit,XRT_VALUE_ARRAY_TASK_I64));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
}
typedef struct TaskArrayPublication {
    const XrtLocationOwner *locations;
    XrtManagedHeader *array;
} TaskArrayPublication;

static void task_array_foreign_publication(void *context) {
    XrtManagedHeader *array = context;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_execution_tasks()->values, &billing) == XRT_MANAGED_OK);
    CHECK(xrt_managed_publish(billing, array) == XRT_MANAGED_ARGUMENT);
    CHECK(xr_signed_rc_read(&array->references) == 1);
}

static void task_array_publication(void *context) {
    TaskArrayPublication *test = context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    int64_t value = 45;
    XrtTaskHandle task = xrt_native_task_spawn(scalar, &value, 1, 1, NULL, 0);
    xrt_native_task_array_create(frame, 0, XRT_VALUE_ARRAY_TASK_I64, &task, 1, 1);
    CHECK(xrt_native_task_await(task, 1).value == value);
    xrt_native_task_release(task, 1);
    CHECK(xrt_managed_slot_take(frame, 0, &test->array) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);

    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(test->locations, &failure, task_array_foreign_publication, test->array) ==
        XRT_EXECUTION_COMPLETED);
    CHECK(xrt_managed_publish(xrt_execution_tasks()->billing, test->array) == XRT_MANAGED_OK);
    CHECK(xr_signed_rc_read(&test->array->references) == -1);
    task = xrt_native_task_array_get(test->array, 0, 1);
    CHECK(xrt_native_task_await(task, 1).value == value);
    xrt_native_task_release(task, 1);
}

static void task_array_other_execution(void *context) {
    XrtManagedHeader *owner=context;
    CHECK(xrt_task_array_matches(owner,XRT_VALUE_ARRAY_TASK_I64));
    /* Equal numeric task ids from another execution cannot make this a live
     * element of the new scheduler. The old backing can still be destroyed. */
    int64_t arg=0;
    XrtTaskHandle id=xrt_native_task_spawn(scalar,&arg,1,1,NULL,0);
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
    XrtTaskHandle failed=xrt_native_task_spawn(fail,NULL,0,1,NULL,0);
    xrt_native_task_array_create(frame,0,XRT_VALUE_ARRAY_TASK_I64,&failed,1,1);
    xrt_native_task_release(failed,1);
    int64_t arg=42;
    XrtTaskHandle next=xrt_native_task_spawn(scalar,&arg,1,1,NULL,0);
    CHECK(xrt_native_task_await(next,1).value==42);
    xrt_native_task_release(next,1);
    XrtExecutionFailure failure={0};
    CHECK(xrt_execution_task_guard(task_array_drop_slot,frame,&failure));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
    /* The regular execution boundary still reports the unobserved panic. */
}
