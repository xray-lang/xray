/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "shared/xr_atomic_order.h"
#include "base/xsigned_rc.h"

static uint64_t atomic_worker_threads[2];
static uintptr_t atomic_worker_roots[2];

static XrtTaskStep atomic_roundtrip_step(void *context) {
    const XrtTaskArgument *args = context;
    XrtManagedHeader *phase = args[0].as.managed;
    const unsigned role = (unsigned)args[1].as.scalar;
    CHECK(!xrt_execution_tasks() && role < 2);
    atomic_worker_threads[role] = xr_thread_current_id();
    XrtManagedRoot *root = xrt_native_managed_root(1);
    atomic_worker_roots[role] = (uintptr_t)root;
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("atomic step",11,1));
    CHECK(xr_signed_rc_read(&phase->references)<0);
    if (!role) xrt_native_atomic_i64_store(phase,1,XR_ORDER_RELEASE,1);
    uint64_t start = xr_time_monotonic_ns();
    int64_t want = role ? 1 : 2;
    while (xrt_native_atomic_i64_load(phase,XR_ORDER_ACQUIRE,1) != want)
        CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
    for (unsigned i=0; i<1024; ++i) {
        CHECK(xrt_managed_retain(phase));
        xrt_managed_drop(phase);
    }
    if (role) xrt_native_atomic_i64_store(phase,2,XR_ORDER_RELEASE,1);
    if (!role && args[2].as.scalar) xrt_native_managed_failure(XRT_MANAGED_OOM,1);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    return (XrtTaskStep){.result.value=role ? 2 : 40};
}

static void ordinary_atomic_roundtrip(void *context) {
    const bool fail = context && *(const bool *)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    XrtManagedRoot *entry = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(entry,1,&frame) == XRT_MANAGED_OK);
    XrtManagedHeader *phase = xrt_native_atomic_i64_new(0,1), *adopted = phase;
    CHECK(phase && xrt_managed_slot_adopt(frame,0,&adopted) == XRT_MANAGED_OK);
    int32_t references = xr_signed_rc_read(&phase->references);
    XrtTaskArgument first[] = {{.kind=XRT_TASK_ARGUMENT_ATOMIC_I64,.as.managed=phase},
        {.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=0},{.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=fail}};
    XrtTaskArgument second[] = {{.kind=XRT_TASK_ARGUMENT_ATOMIC_I64,.as.managed=phase},
        {.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=1},{.kind=XRT_TASK_ARGUMENT_I64,.as.scalar=0}};
    XrtTaskHandle waiter = xrt_native_task_spawn_atomic_arguments(atomic_roundtrip_step,first,3,1,NULL,0);
    XrtTaskHandle publisher = xrt_native_task_spawn_atomic_arguments(atomic_roundtrip_step,second,3,1,NULL,0);
    CHECK(xr_signed_rc_read(&phase->references) == -(references+2));
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,waiter,&result) == XRT_MANAGED_OK);
    if (fail) CHECK(result.kind==XRT_TASK_PANIC && result.failure && result.failure->kind==XRT_FAILURE_VALUE &&
        result.failure->detail.value.status==XR_XIR_VALUE_OOM && result.failure->detail.value.source_id==1);
    else CHECK(result.kind == XRT_TASK_VALUE && result.value == 40);
    CHECK(xrt_native_task_await(publisher,1).value == 2);
    CHECK(atomic_worker_threads[0] != atomic_worker_threads[1] &&
        atomic_worker_threads[0] != xr_thread_current_id() && atomic_worker_threads[1] != xr_thread_current_id());
    CHECK(atomic_worker_roots[0] != atomic_worker_roots[1] && atomic_worker_roots[0] != (uintptr_t)entry &&
        atomic_worker_roots[1] != (uintptr_t)entry);
    CHECK(xrt_execution_tasks() == s && xrt_managed_frame_boundary(entry) == frame);
    CHECK(xr_signed_rc_read(&phase->references) == -references);
    xrt_native_task_release(waiter,1);
    xrt_native_task_release(publisher,1);
    /* A worker resolves its waiter before its own run ends. */
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
    CHECK(xrt_managed_frame_leave(entry,frame) == XRT_MANAGED_OK);
}

static XrtTaskStep unexpected_atomic_step(void *context) {
    (void)context;
    CHECK(false);
    return (XrtTaskStep){0};
}

static void atomic_argument_submit(void *context) {
    (void)xrt_native_task_spawn_atomic_arguments(unexpected_atomic_step,context,2,1,NULL,0);
}

static void ordinary_atomic_argument_failure(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,2,&frame) == XRT_MANAGED_OK);
    XrtManagedHeader *phase = xrt_native_atomic_i64_new(0,1), *adopted = phase;
    CHECK(phase && xrt_managed_slot_adopt(frame,0,&adopted) == XRT_MANAGED_OK);
    slot_keep(frame, 1, xrt_native_string_create("not atomic",10,1));
    XrtManagedHeader *wrong = NULL;
    CHECK(xrt_managed_slot_borrow(frame,1,&wrong) == XRT_MANAGED_OK && wrong);
    CHECK(xrt_native_values_prepare(s->values,&s->billing) == XRT_MANAGED_OK);
    XrtBillingStats before = xrt_billing_owner_stats(s->billing);
    int32_t refs = xr_signed_rc_read(&phase->references);
    XrtTaskArgument bad[] = {{.kind=XRT_TASK_ARGUMENT_ATOMIC_I64,.as.managed=phase},
        {.kind=XRT_TASK_ARGUMENT_ATOMIC_I64,.as.managed=wrong}};
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_execution_task_guard(atomic_argument_submit,bad,&failure) && failure.kind==XRT_FAILURE_VALUE &&
        failure.detail.value.status==XR_XIR_VALUE_BAD_ARGUMENT);
    xrt_execution_failure_drop(&failure);
    XrtBillingStats after = xrt_billing_owner_stats(s->billing);
    CHECK(before.bytes == after.bytes && before.blocks == after.blocks && xr_signed_rc_read(&phase->references) == refs);
    /* No runner claims the task before its cancellation. */
    xrt_sched_lock(s);
    XrtTaskHandle cancelled = xrt_native_task_spawn_atomic_arguments(unexpected_atomic_step,bad,1,1,NULL,0);
    CHECK(xrt_sched_cancel(s,cancelled,1) == XRT_MANAGED_OK);
    xrt_sched_unlock(s);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,cancelled,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED);
    CHECK(xr_signed_rc_read(&phase->references) == -refs);
    xrt_native_task_release(cancelled,1);
    CHECK(!xrt_sched_live(s) && xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
}
