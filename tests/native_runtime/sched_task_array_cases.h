/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_task_array.h"
#include "xray_native_values.h"
#include "slot_support.h"

static XrtManagedHeader *make_task_array(XrtValueKind kind, const XrtTaskHandle *items, size_t count) {
    XrtManagedHeader *array = NULL;
    CHECK(xrt_native_task_array_create_checked(kind, items, count, &array) == XRT_MANAGED_OK && array);
    return array;
}
static XrtTaskHandle read_task_array(const XrtManagedHeader *array, int64_t index) {
    XrtTaskHandle task = 0;
    CHECK(xrt_native_task_array_get_checked(array, index, &task) == XRT_MANAGED_OK && task);
    return task;
}
static void check_task_array_read_rejected(const XrtManagedHeader *array, int64_t index) {
    XrtTaskHandle task = 0;
    XrtManagedStatus status = xrt_native_task_array_get_checked(array, index, &task);
    CHECK(status == XRT_MANAGED_BOUNDS && !task);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    if (vm_death_name && index == (vm_death_argument[0] == 'l' ? -1 : 4))
        xrt_fatal_managed(xrt_exec_current(), status, 1);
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
    XrtTaskHandle id=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    XrtTaskHandle source[]={id,id};
    slot_keep(frame,0,make_task_array(XRT_VALUE_ARRAY_TASK_I64,source,2));
    XrtManagedHeader *old=NULL,*current=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&old)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_array_length(old,1)==2 && xrt_task_array_matches(old,XRT_VALUE_ARRAY_TASK_I64));
    CHECK(!xrt_task_array_matches(old,XRT_VALUE_ARRAY_TASK_UNIT));
    CHECK(xrt_place_copy_replace(snapshot,binding,NULL)==XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,0);
    XrtManagedStatus denied=xrt_native_task_array_push_checked(binding,id);
    CHECK(denied==XRT_MANAGED_OOM || denied==XRT_MANAGED_LIMIT);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_managed_slot_borrow(frame,0,&current)==XRT_MANAGED_OK && current==old);
    current=NULL;
    CHECK(xrt_native_task_array_push_checked(binding,id) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame,0,&current)==XRT_MANAGED_OK && current!=old);
    CHECK(xrt_native_task_array_length(current,1)==3 && xrt_native_task_array_length(old,1)==2);
    /* Unique spare capacity needs only an additional handle owner. */
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_native_task_array_push_checked(binding,id) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_native_task_array_length(current,1)==4);
    check_task_array_read_rejected(current,-1);
    check_task_array_read_rejected(current,4);
    /* The unique backing is full. Allocation denial must leave all four
     * existing owners intact. */
    xrt_billing_owner_fail_after(s->billing,0);
    denied=xrt_native_task_array_push_checked(binding,id);
    CHECK(denied==XRT_MANAGED_OOM || denied==XRT_MANAGED_LIMIT);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    XrtManagedHeader *grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK && grown==current);
    CHECK(xrt_native_task_array_length(grown,1)==4);
    int64_t other_arg=7;
    XrtTaskHandle other=xrt_native_task_spawn_status(scalar,&other_arg,1,1,NULL,0);
    CHECK(xrt_native_task_array_push_checked(binding,other) == XRT_MANAGED_OK);
    xrt_native_task_release(other,1);
    grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_array_length(grown,1)==5 && xrt_native_task_array_length(old,1)==2);
    XrtTaskHandle last=read_task_array(grown,4);
    CHECK(xrt_native_task_await(last,1).value==7);
    xrt_native_task_release(last,1);
    /* Grow again with an item already owned by multiple transferred rows. */
    for (size_t i=0;i<4;++i) CHECK(xrt_native_task_array_push_checked(binding,id) == XRT_MANAGED_OK);
    grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK && xrt_native_task_array_length(grown,1)==9);
    last=read_task_array(grown,8);
    CHECK(last==id);
    xrt_native_task_release(last,1);
    XrtTaskHandle a=read_task_array(old,1), b=read_task_array(grown,3);
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_drop(frame,0)==XRT_MANAGED_OK && xrt_managed_slot_drop(frame,1)==XRT_MANAGED_OK);
    CHECK(a==b && xrt_native_task_await(a,1).value==42);
    xrt_native_task_release(a,1);
    CHECK(xrt_native_task_await(b,1).value==42);
    xrt_native_task_release(b,1);
    CHECK(!xrt_sched_live(s));
    id=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    slot_keep(frame, 0, make_task_array(XRT_VALUE_ARRAY_TASK_I64,&id,1));
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_take(frame,0,survivor)==XRT_MANAGED_OK);
    slot_keep(frame, 3, make_task_array(XRT_VALUE_ARRAY_TASK_UNIT,NULL,0));
    XrtManagedHeader *unit=NULL;
    CHECK(xrt_managed_slot_borrow(frame,3,&unit)==XRT_MANAGED_OK);
    CHECK(xrt_task_array_matches(unit,XRT_VALUE_ARRAY_TASK_UNIT) && !xrt_task_array_matches(unit,XRT_VALUE_ARRAY_TASK_I64));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
}
static void task_array_deaths(const XrtLocationOwner *locations) {
    XrtExecutionFailure failure = {0};
    XrtManagedHeader *survivor = NULL;
    VM_FATAL_ARG(xrt_run_embedded(locations, &failure, task_array_owners, &survivor),
        VM_VALUE_FAILURE(6,"task.xr:4:2"), "lower");
    VM_FATAL_ARG(xrt_run_embedded(locations, &failure, task_array_owners, &survivor),
        VM_VALUE_FAILURE(6,"task.xr:4:2"), "upper");
}

typedef struct TaskArrayPublication {
    const XrtLocationOwner *locations;
    XrtManagedHeader *array;
} TaskArrayPublication;

static void task_array_publication(void *context) {
    TaskArrayPublication *test = context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    int64_t value = 45;
    XrtTaskHandle task = xrt_native_task_spawn_status(scalar, &value, 1, 1, NULL, 0);
    slot_keep(frame, 0, make_task_array(XRT_VALUE_ARRAY_TASK_I64, &task, 1));
    CHECK(xrt_native_task_await(task, 1).value == value);
    CHECK(xrt_managed_slot_take(frame, 0, &test->array) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);

    xrt_native_task_release(task, 1);
    CHECK(xrt_managed_publish(xrt_execution_tasks()->billing, test->array) == XRT_MANAGED_OK);
    CHECK(xr_signed_rc_read(&test->array->references) == -1);
    task = read_task_array(test->array, 0);
    CHECK(xrt_native_task_await(task, 1).value == value);
    xrt_native_task_release(task, 1);
}

typedef struct TaskForeignRelease {
    XrtManagedHeader *array;
    void *lease;
    XrtTaskHandle task;
} TaskForeignRelease;

static void *task_array_release_foreign(void *context) {
    const TaskForeignRelease *release = context;
    if (release->array) xrt_managed_drop(release->array);
    else xrt_sched_handles_release(release->lease, &release->task, 1);
    return NULL;
}

static void task_array_published_release(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && xrt_core_hold(s->core)->solo);

    TaskForeignRelease release = {0};
    CHECK(xrt_sched_promise(s, &release.task) == XRT_MANAGED_OK);
    if (context) {
        CHECK(xrt_sched_handles_lease(s, &release.lease) == XRT_MANAGED_OK);
    } else {
        XrtManagedRoot *root = xrt_native_managed_root(1);
        XrtManagedFrame *frame = NULL;
        CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
        slot_keep(frame, 0, make_task_array(XRT_VALUE_ARRAY_TASK_I64, &release.task, 1));
        CHECK(xrt_managed_slot_take(frame, 0, &release.array) == XRT_MANAGED_OK);
        CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
        xrt_native_task_release(release.task, 1);
        CHECK(xrt_core_hold(s->core)->solo);
        CHECK(xrt_managed_publish(s->billing, release.array) == XRT_MANAGED_OK);
    }
    CHECK(!xrt_core_hold(s->core)->solo);

    xr_thread_t thread = {0};
    xrt_sched_lock(s);
    CHECK(xr_thread_create(&thread, task_array_release_foreign, &release));
    /* The final owner drops before the Promise cancellation acquires the
     * core lock. Keep the record live until the foreign release reaches it. */
    uint64_t started = xr_time_monotonic_ns();
    while (atomic_load_explicit(&release.task->owners, memory_order_acquire)) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(5000000000));
        xr_thread_yield();
    }
    CHECK(atomic_load_explicit(&release.task->state, memory_order_acquire) == TASK_PROMISE);
    xrt_sched_unlock(s);
    CHECK(xr_thread_join(thread, NULL) == 0);
    CHECK(xrt_sched_live(s) == 1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && !xrt_sched_live(s));
}

static XrtTaskResult complete_string(const int64_t *, uint32_t);
static void task_array_release_local_result(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && xrt_sched_solo(s));

    TaskForeignRelease release = {.task=xrt_native_task_spawn_status(complete_string, NULL, 0, 1, NULL, 0)};
    XrtTaskResult result = xrt_native_task_await(release.task, 1);
    CHECK(result.kind == XRT_TASK_STRING && xrt_managed_retain(result.string));
    CHECK(xr_signed_rc_read(&result.string->references) == -2);

    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, make_task_array(XRT_VALUE_ARRAY_TASK_STRING, &release.task, 1));
    CHECK(xrt_managed_slot_take(frame, 0, &release.array) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_native_task_release(release.task, 1);
    CHECK(xrt_managed_publish(s->billing, release.array) == XRT_MANAGED_OK);

    xr_thread_t thread = {0};
    CHECK(xr_thread_create(&thread, task_array_release_foreign, &release));
    CHECK(xr_thread_join(thread, NULL) == 0);
    CHECK(xr_signed_rc_read(&result.string->references) == -2);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && !xrt_sched_live(s));
    CHECK(xr_signed_rc_read(&result.string->references) == -1);
    xrt_managed_drop(result.string);
}

typedef struct RetiredTaskLeases {
    TaskForeignRelease release[2];
    XrtBillingOwner *billing;
    _Atomic(unsigned) ready;
    _Atomic(bool) drop;
} RetiredTaskLeases;

static void task_array_leases_survive(void *context) {
    RetiredTaskLeases *test = context;
    XrtScheduler *s = xrt_execution_tasks();
    int64_t value = 71;
    XrtTaskHandle task = xrt_native_task_spawn_status(scalar, &value, 1, 1, NULL, 0);
    CHECK(xrt_native_task_await(task, 1).value == value);
    CHECK(xrt_sched_retain(s, task) == XRT_MANAGED_OK);
    for (size_t i = 0; i < 2; ++i) {
        test->release[i].task = task;
        CHECK(xrt_sched_handles_lease(s, &test->release[i].lease) == XRT_MANAGED_OK);
    }
    test->billing = s->billing;
    CHECK(xrt_billing_owner_retain(test->billing));
}

typedef struct RetiredTaskLeaseWorker {
    RetiredTaskLeases *test;
    size_t index;
} RetiredTaskLeaseWorker;

static void *task_array_drop_retired_lease(void *context) {
    const RetiredTaskLeaseWorker *worker = context;
    RetiredTaskLeases *test = worker->test;
    atomic_fetch_add_explicit(&test->ready, 1, memory_order_release);
    while (!atomic_load_explicit(&test->drop, memory_order_acquire)) xr_thread_yield();
    return task_array_release_foreign(&test->release[worker->index]);
}

static void task_array_retired_lease_releases(const XrtLocationOwner *locations) {
    RetiredTaskLeases test = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, task_array_leases_survive, &test) == XRT_EXECUTION_COMPLETED);
    RetiredTaskLeaseWorker workers[] = {{&test, 0}, {&test, 1}};
    xr_thread_t first = {0}, second = {0};
    CHECK(xr_thread_create(&first, task_array_drop_retired_lease, &workers[0]));
    CHECK(xr_thread_create(&second, task_array_drop_retired_lease, &workers[1]));
    uint64_t started = xr_time_monotonic_ns();
    while (atomic_load_explicit(&test.ready, memory_order_acquire) != 2) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(5000000000));
        xr_thread_yield();
    }
    atomic_store_explicit(&test.drop, true, memory_order_release);
    CHECK(xr_thread_join(first, NULL) == 0 && xr_thread_join(second, NULL) == 0);
    CHECK(xrt_billing_owner_stats(test.billing).blocks == 1);
    xrt_billing_owner_drop(test.billing);
}

typedef struct TaskLeaseDuringRetirement {
    TaskForeignRelease release;
    xr_thread_t thread;
    _Atomic(bool) retiring_record;
    _Atomic(bool) released;
} TaskLeaseDuringRetirement;

static void *task_array_release_retiring_lease(void *context) {
    TaskLeaseDuringRetirement *test = context;
    uint64_t started = xr_time_monotonic_ns();
    while (!atomic_load_explicit(&test->retiring_record, memory_order_acquire)) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(5000000000));
        xr_thread_yield();
    }
    (void)task_array_release_foreign(&test->release);
    atomic_store_explicit(&test->released, true, memory_order_release);
    return NULL;
}

static XrtTaskStep task_array_retirement_child(void *context) {
    (void)context;
    CHECK(0);
    return (XrtTaskStep){0};
}

static void task_array_retiring_record(void *context) {
    TaskLeaseDuringRetirement *test = context;
    /* Root failure stops the queued Task before first entry. Disposal has
     * detached the lease, and the record is still in its destructor here. */
    atomic_store_explicit(&test->retiring_record, true, memory_order_release);
    uint64_t started = xr_time_monotonic_ns();
    while (!atomic_load_explicit(&test->released, memory_order_acquire)) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(5000000000));
        xr_thread_yield();
    }
}

static void task_array_open_retiring_lease(void *context) {
    TaskLeaseDuringRetirement *test = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    test->release.task = xrt_native_task_spawn_owned_status(task_array_retirement_child, test,
        task_array_retiring_record, 1, NULL, 0);
    CHECK(xrt_sched_handles_lease(s, &test->release.lease) == XRT_MANAGED_OK);
    CHECK(xr_thread_create(&test->thread, task_array_release_retiring_lease, test));
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

static void task_array_lease_release_during_retirement(const XrtLocationOwner *locations) {
    TaskLeaseDuringRetirement test = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, task_array_open_retiring_lease, &test) == XRT_EXECUTION_FAILURE);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    CHECK(xr_thread_join(test.thread, NULL) == 0 && atomic_load_explicit(&test.released, memory_order_acquire));
    xrt_execution_failure_drop(&failure);
}

static void task_array_other_execution(void *context) {
    XrtManagedHeader *owner=context;
    CHECK(xrt_task_array_matches(owner,XRT_VALUE_ARRAY_TASK_I64));
    /* Generated code never reads another execution's task Array; the old
     * backing can still be destroyed while a new scheduler runs. */
    int64_t arg=0;
    XrtTaskHandle id=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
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
    XrtTaskHandle failed=xrt_native_task_spawn_status(fail,NULL,0,1,NULL,0);
    slot_keep(frame, 0, make_task_array(XRT_VALUE_ARRAY_TASK_I64,&failed,1));
    xrt_native_task_release(failed,1);
    int64_t arg=42;
    XrtTaskHandle next=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    CHECK(xrt_native_task_await(next,1).value==42);
    xrt_native_task_release(next,1);
    XrtExecutionFailure failure={0};
    CHECK(xrt_execution_task_guard(task_array_drop_slot,frame,&failure));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
}
