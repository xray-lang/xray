/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
/* The references that hold a value, whichever band its count is in. */
static int32_t held_references(const XrtManagedHeader *value) {
    int32_t count=atomic_load(&value->references);
    return count<0 ? -count : count;
}

/* Registration owns a single snapshot. Refusing the notification index or the
 * private promise keeps every original handle and every producer runnable.
 * A registration shares the snapshot with the runners that may finish it, so
 * the array can leave the local band; it keeps the same references. */
static void task_all_allocation_failure(void *unused) {
    (void)unused;
    XrtScheduler *s=xrt_execution_tasks();
    XrtManagedRoot *root=xrt_native_managed_root(1);
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame)==XRT_MANAGED_OK);
    int64_t number=41;
    XrtTaskHandle input=xrt_native_task_spawn(scalar,&number,1,1,NULL,0);
    const XrtTaskHandle rows[]={input,input};
    slot_keep(frame, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,rows,2,1));
    XrtManagedHeader *owner=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&owner)==XRT_MANAGED_OK);
    XrtBillingStats before=xrt_billing_owner_stats(s->billing);
    int32_t refs=held_references(owner);
    for (size_t allowed=0; allowed<2; ++allowed) {
        XrtTaskHandle output=0;
        xrt_billing_owner_fail_after(s->billing,allowed);
        CHECK(xrt_native_task_all_i64_checked(owner,1,&output)==XRT_MANAGED_OOM);
        xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
        XrtBillingStats after=xrt_billing_owner_stats(s->billing);
        CHECK(!output && !watched(s) && xrt_sched_live(s)==1 && before.bytes==after.bytes && before.blocks==after.blocks);
        CHECK(held_references(owner)==refs);
    }
    XrtTaskHandle abandoned=0, output=0;
    CHECK(xrt_native_task_all_i64_checked(owner,1,&abandoned)==XRT_MANAGED_OK);
    xrt_native_task_release(abandoned,1);
    CHECK(!watched(s) && held_references(owner)==refs);
    CHECK(xrt_native_task_all_i64_checked(owner,1,&output)==XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,output,&result)==XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(result.kind==XRT_TASK_PANIC && result.failure && result.failure->kind==XRT_FAILURE_VALUE);
    CHECK(result.failure->detail.value.status==XR_XIR_VALUE_OOM);
    CHECK(result.failure->detail.value.source_id==1 && !watched(s) && s->fault==XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,input,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_VALUE && result.value==41);
    xrt_native_task_release(input,1);
    xrt_native_task_release(output,1);
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK && !xrt_sched_live(s));
}

static void task_all_ready_failures(void *unused) {
    (void)unused;
    XrtScheduler *s=xrt_execution_tasks();
    XrtTaskHandle gate=0, slow=0;
    CHECK(xrt_sched_promise(s,&gate)==XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s,wait_on_gate,&gate,0,NULL,0,&slow)==XRT_MANAGED_OK);
    XrtTaskHandle first=xrt_native_task_spawn(error,NULL,0,1,NULL,0);
    XrtTaskHandle second=xrt_native_task_spawn(fail,NULL,0,1,NULL,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,second,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_PANIC);
    XrtManagedRoot *root=xrt_native_managed_root(1);
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame)==XRT_MANAGED_OK);
    XrtTaskHandle ids[]={second,slow,first,first};
    slot_keep(frame, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,ids,4,1));
    XrtManagedHeader *array=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&array)==XRT_MANAGED_OK);
    XrtTaskHandle group=0;
    CHECK(xrt_native_task_all_i64_checked(array,1,&group)==XRT_MANAGED_OK);
    bool ready=false;
    CHECK(xrt_sched_poll(s,group,&ready,&result)==XRT_MANAGED_OK && ready);
    CHECK(result.kind==XRT_TASK_ERROR && result.value==456 && result.source_id==1);
    CHECK(xrt_sched_poll(s,slow,&ready,&result)==XRT_MANAGED_OK && !ready);
    CHECK(xrt_sched_await(s,slow,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_CANCELLED);
    for (size_t i=0; i<3; ++i) xrt_native_task_release(ids[i],1);
    xrt_native_task_release(group,1);
    xrt_native_task_release(gate,1);
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK && !xrt_sched_live(s));
}

static void task_all_checked_inputs(void *already_ready) {
    XrtScheduler *s=xrt_execution_tasks();
    XrtManagedRoot *root=xrt_native_managed_root(1);
    XrtManagedFrame *frame=NULL;
    CHECK(xrt_managed_frame_enter(root,3,&frame)==XRT_MANAGED_OK);
    XrtTaskHandle gate=0, group=0;
    CHECK(xrt_sched_promise(s,&gate)==XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,&gate,1,1));
    slot_keep(frame, 1, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_STRING,NULL,0,1));
    for (size_t i=0; i<2; ++i) {
        XrtManagedHeader *invalid=NULL;
        CHECK(xrt_managed_slot_borrow(frame,i,&invalid)==XRT_MANAGED_OK);
        CHECK(xrt_native_task_all_i64_checked(invalid,1,&group)==XRT_MANAGED_ARGUMENT && !group);
    }
    XrtTaskHandle wrong=xrt_native_task_spawn(complete_string,NULL,0,1,NULL,0);
    XrtTaskResult result={0};
    if (already_ready)
        CHECK(xrt_sched_await(s,wrong,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_STRING);
    int64_t n=29;
    XrtTaskHandle other=xrt_native_task_spawn(scalar,&n,1,1,NULL,0);
    XrtTaskHandle rows[]={wrong,other};
    slot_keep(frame, 2, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,rows,2,1));
    XrtManagedHeader *invalid=NULL;
    CHECK(xrt_managed_slot_borrow(frame,2,&invalid)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_all_i64_checked(invalid,1,&group)==XRT_MANAGED_OK);
    CHECK(xrt_sched_await(s,group,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_PANIC && result.failure);
    CHECK(result.failure->kind==XRT_FAILURE_VALUE && result.failure->detail.value.status==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xrt_sched_await(s,other,&result)==XRT_MANAGED_OK && result.kind==XRT_TASK_VALUE && result.value==29);
    xrt_native_task_release(wrong,1);
    xrt_native_task_release(other,1);
    xrt_native_task_release(group,1);
    xrt_native_task_release(gate,1);
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK && !xrt_sched_live(s) && !watched(s));
}

static void task_literal_aggregate_failure(void *first) {
    XrtScheduler *s = xrt_execution_tasks();
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *warm = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&warm) == XRT_MANAGED_OK);
    slot_keep(warm, 0, xrt_native_task_array_create(XRT_VALUE_ARRAY_TASK_I64,NULL,0,1));
    CHECK(xrt_managed_frame_leave(root,warm) == XRT_MANAGED_OK);

    int64_t number = 41;
    XrtTaskHandle input = xrt_native_task_spawn(scalar,&number,1,1,NULL,0);
    const XrtTaskHandle rows[] = {input,input};
    XrtBillingStats before = xrt_billing_owner_stats(s->billing);
    XrtTaskHandle output = 0;
    size_t allowed = 0;
    for (; allowed < 16; ++allowed) {
        xrt_billing_owner_fail_after(s->billing,allowed);
        XrtManagedStatus status = xrt_native_task_array_aggregate_checked(XRT_VALUE_ARRAY_TASK_I64,
            first != NULL,rows,2,1,&output);
        xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
        if (status == XRT_MANAGED_OK) break;
        CHECK(status == XRT_MANAGED_OOM && !output && !watched(s) && xrt_sched_live(s) == 1);
        XrtBillingStats after = xrt_billing_owner_stats(s->billing);
        CHECK(before.bytes == after.bytes && before.blocks == after.blocks);
    }
    CHECK(allowed >= 3 && output);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,output,&result) == XRT_MANAGED_OK);
    if (first) CHECK(result.kind == XRT_TASK_VALUE && result.value == 41);
    else {
        CHECK(result.kind == XRT_TASK_ARRAY_I64 && result.managed);
        const XrtArrayBacking *values = (const XrtArrayBacking *)result.managed;
        int64_t actual[2];
        CHECK(values->length == 2);
        memcpy(actual, values->elements, sizeof(actual));
        CHECK(actual[0] == number && actual[1] == number);
    }
    xrt_native_task_release(output,1);
    CHECK(xrt_sched_await(s,input,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_VALUE && result.value == 41);
    xrt_native_task_release(input,1);
    CHECK(!xrt_sched_live(s) && !watched(s));
}
