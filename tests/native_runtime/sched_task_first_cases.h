/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
static void task_array_first(void *context) {
    (void)context;
    XrtScheduler *s=xrt_execution_tasks();
    XrtManagedRoot *root=xrt_native_managed_root(1);
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame)==XRT_MANAGED_OK);
    int64_t a=17,b=29;
    XrtTaskHandle first=xrt_native_task_spawn(scalar,&a,1,1,NULL,0);
    XrtTaskHandle later=xrt_native_task_spawn(scalar,&b,1,1,NULL,0);
    XrtTaskHandle rows[]={later,first,first};
    slot_keep(frame, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,rows,3,1));
    XrtManagedHeader *array=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&array)==XRT_MANAGED_OK);
    XrtTaskHandle race=0,second=0;
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_native_task_first_checked(array,1,&race)==XRT_MANAGED_OOM && !race);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    XrtTaskHandle abandoned=0;
    CHECK(xrt_native_task_first_checked(array,1,&abandoned)==XRT_MANAGED_OK && watched(s));
    xrt_native_task_release(abandoned,1);
    CHECK(!watched(s));
    CHECK(xrt_native_task_first_checked(array,1,&race)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_first_checked(array,1,&second)==XRT_MANAGED_OK);
    XrtTaskResult result={0};
    bool ready=true;
    CHECK(xrt_sched_poll(s,race,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_sched_await(s,race,&result)==XRT_MANAGED_OK && result.value==17);
    CHECK(xrt_sched_poll(s,second,&ready,&result)==XRT_MANAGED_OK && ready && result.value==17);
    CHECK(xrt_sched_poll(s,later,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_sched_await(s,later,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    XrtTaskHandle historical=0;
    CHECK(xrt_native_task_first_checked(array,1,&historical)==XRT_MANAGED_OK);
    CHECK(xrt_sched_poll(s,historical,&ready,&result)==XRT_MANAGED_OK && ready && result.value==17);
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
    xrt_native_task_release(historical,1);
    xrt_native_task_release(first,1);
    xrt_native_task_release(later,1);
    xrt_native_task_release(race,1);
    xrt_native_task_release(second,1);
    CHECK(!xrt_sched_live(s) && !watched(s));
}

/* Give the task its single real owner, but prevent the aggregate from taking
 * another. Restore that count before releasing the producer's task handle. */
static XrtManagedHeader *saturated_string;
static XrtTaskResult complete_saturated_string(const int64_t *args, uint32_t count) {
    XrtTaskResult result = complete_string(args,count);
    saturated_string = result.string;
    CHECK(atomic_exchange(&saturated_string->references, INT32_MAX) == 1);
    return result;
}

static void first_copy_failure(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    XrtTaskHandle inputs[] = {xrt_native_task_spawn(complete_saturated_string,NULL,0,1,NULL,0),0};
    inputs[1] = xrt_native_task_spawn(complete_string,NULL,0,1,NULL,0);
    slot_keep(frame, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_STRING,inputs,2,1));
    XrtManagedHeader *rows = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&rows) == XRT_MANAGED_OK);
    XrtTaskHandle race = 0;
    CHECK(xrt_native_task_first_checked(rows,1,&race) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,race,&result) == XRT_MANAGED_OK);
    CHECK(result.kind == XRT_TASK_PANIC && result.failure && result.failure->kind == XRT_FAILURE_VALUE);
    CHECK(result.failure->detail.value.status == XR_XIR_VALUE_REFCOUNT_LIMIT && result.failure->detail.value.source_id == 1);
    CHECK(s->fault == XRT_MANAGED_OK && !watched(s));
    XrtTaskHandle ready_race=0;
    CHECK(xrt_native_task_first_checked(rows,1,&ready_race) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,ready_race,&result) == XRT_MANAGED_OK);
    CHECK(result.kind == XRT_TASK_PANIC && result.failure && result.failure->kind == XRT_FAILURE_VALUE);
    CHECK(result.failure->detail.value.status == XR_XIR_VALUE_REFCOUNT_LIMIT);
    xrt_native_task_release(ready_race,1);
    CHECK(atomic_exchange(&saturated_string->references, 1) == INT32_MAX);
    CHECK(xrt_sched_await(s,inputs[0],&result) == XRT_MANAGED_OK && result.string == saturated_string);
    CHECK(xrt_sched_await(s,inputs[1],&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_STRING);
    xrt_native_task_release(race,1);
    xrt_native_task_release(inputs[0],1);
    xrt_native_task_release(inputs[1],1);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK && !xrt_sched_live(s));
}
static XrtTaskStep pass_gate(void *borrowed, XrtTaskResult ready) {
    (void)borrowed;
    return (XrtTaskStep){.result=ready};
}
static XrtTaskStep wait_on_gate(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; CHECK(!count);
    return (XrtTaskStep){.frame=context, .wait_for=*(XrtTaskHandle *)context,
        .resume=pass_gate, .drop_frame=observer_frame_drop};
}
static void first_cancel_waiter(void *second_waiter) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    XrtTaskHandle gates[2] = {0}, inputs[2] = {0};
    for (size_t i=0; i<2; ++i) {
        CHECK(xrt_sched_promise(s,&gates[i]) == XRT_MANAGED_OK);
        CHECK(xrt_sched_spawn(s,wait_on_gate,&gates[i],0,NULL,0,&inputs[i]) == XRT_MANAGED_OK);
    }
    slot_keep(frame, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,inputs,2,1));
    XrtManagedHeader *array = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&array) == XRT_MANAGED_OK);
    XrtTaskHandle race=0, waiter=0, survivor=0;
    CHECK(xrt_native_task_first_checked(array,1,&race) == XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s,wait_on_gate,&race,0,NULL,0,&waiter) == XRT_MANAGED_OK);
    if (second_waiter)
        CHECK(xrt_sched_spawn(s,wait_on_gate,&race,0,NULL,0,&survivor) == XRT_MANAGED_OK);
    /* Ready-queue FIFO puts both inputs and all observers on their wait lists
     * before the marker completes. Neither input gate is ready yet. */
    int64_t marker_value=77;
    XrtTaskHandle marker=xrt_native_task_spawn(scalar,&marker_value,1,1,NULL,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,marker,&result) == XRT_MANAGED_OK && result.value==77);
    CHECK(xrt_sched_cancel(s,waiter,1) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,waiter,&result) == XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    CHECK(watched(s) == (survivor!=0));
    CHECK(xrt_sched_resolve(s,gates[0],(XrtTaskResult){.value=11}) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,inputs[0],&result) == XRT_MANAGED_OK && result.kind==XRT_TASK_VALUE && result.value==11);
    if (survivor) {
        CHECK(xrt_sched_await(s,survivor,&result) == XRT_MANAGED_OK && result.kind==XRT_TASK_VALUE && result.value==11);
        xrt_native_task_release(survivor,1);
    } else {
        CHECK(xrt_sched_await(s,race,&result) == XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    }
    CHECK(xrt_sched_resolve(s,gates[1],(XrtTaskResult){.value=22}) == XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,inputs[1],&result) == XRT_MANAGED_OK);
    if (survivor) CHECK(result.kind==XRT_TASK_CANCELLED);
    else CHECK(result.kind==XRT_TASK_VALUE && result.value==22);
    for (size_t i=0; i<2; ++i) {
        xrt_native_task_release(gates[i],1);
        xrt_native_task_release(inputs[i],1);
    }
    xrt_native_task_release(marker,1);
    xrt_native_task_release(waiter,1);
    xrt_native_task_release(race,1);
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK && !xrt_sched_live(s) && !watched(s));
}
