/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "xray_native_values.h"
#include "slot_support.h"

/* The types of an Array<Task<T>> for the results that the cases use. The type
 * of the Array is six rows after its result. */
enum { TASKS_UNIT = 1, TASKS_I64 = 2, TASKS_STRING = 3, TASKS_ARRAY = 6 };
#define TASKS_OWNER(kind_, element_) {.kind=(kind_),.size=sizeof(void *),.alignment=_Alignof(void *), \
    .owned_count=1,.element=(element_)}
static const size_t tasks_owned[] = {0};
static const XrtValueImageType tasks_types[] = {
    {.kind=XRT_VALUE_UNIT,.alignment=1}, {.kind=XRT_VALUE_I64,.size=8,.alignment=_Alignof(int64_t)},
    TASKS_OWNER(XRT_VALUE_STRING,0),
    TASKS_OWNER(XRT_VALUE_TASK,TASKS_UNIT), TASKS_OWNER(XRT_VALUE_TASK,TASKS_I64), TASKS_OWNER(XRT_VALUE_TASK,TASKS_STRING),
    TASKS_OWNER(XRT_VALUE_ARRAY_INLINE,4), TASKS_OWNER(XRT_VALUE_ARRAY_INLINE,5), TASKS_OWNER(XRT_VALUE_ARRAY_INLINE,6)
};
#undef TASKS_OWNER
static const XrtValueImage tasks_image = {.types=tasks_types,.type_count=9,.owned_offsets=tasks_owned,.owned_count=1};

static XrtManagedHeader *make_task_array(uint32_t result, const XrtTaskHandle *items, size_t count) {
    XrtManagedHeader *array = xrt_native_array_inline_create(&tasks_image, result + TASKS_ARRAY, items, count, 1);
    CHECK(array);
    return array;
}
/* Whether ARRAY holds tasks that end with that result. */
static bool task_array_of(const XrtManagedHeader *array, uint32_t result) {
    XrtValuePlanSpec task, value;
    const XrtValuePlan *plan = xrt_array_backing_inline_element(array);
    CHECK(plan && xrt_value_plan_view(plan, &task) == XRT_MANAGED_OK && task.kind == XRT_VALUE_TASK && !task.key);
    CHECK(xrt_value_plan_view(task.element, &value) == XRT_MANAGED_OK);
    return value.kind == tasks_types[result - 1].kind;
}
static int64_t task_array_length(const XrtManagedHeader *array) {
    return (int64_t)((const XrtArrayBacking *)array)->length;
}
/* How many handles a task has. */
static uint32_t task_handle_count(XrtTaskHandle task) {
    return (uint32_t)-xr_signed_rc_read(&task->references);
}
static XrtTaskHandle read_task_array(const XrtManagedHeader *array, int64_t index) {
    const void *row = NULL;
    CHECK(xrt_array_backing_inline_at((const XrtArrayBacking *)array,
        xrt_array_backing_inline_element(array), index, &row) == XRT_MANAGED_OK);
    XrtTaskHandle task = *(const XrtTaskHandle *)row;
    CHECK(xrt_native_task_matches(task) && xrt_managed_retain(task));
    return task;
}
static XrtManagedStatus push_task(XrtPlace binding, XrtTaskHandle task) {
    XrtManagedHeader *array = NULL;
    CHECK(xrt_managed_slot_borrow(binding.frame, binding.slot, &array) == XRT_MANAGED_OK);
    const XrtValuePlan *element = xrt_array_backing_inline_element(array);
    return xrt_array_backing_inline_aggregate_append(binding, (XrtManagedOps *)array->ops, element, &task);
}
static void check_task_array_read_rejected(const XrtManagedHeader *array, int64_t index) {
    const void *task = NULL;
    XrtManagedStatus status = xrt_array_backing_inline_at((const XrtArrayBacking *)array,
        xrt_array_backing_inline_element(array), index, &task);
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
    slot_keep(frame,0,make_task_array(TASKS_I64,source,2));
    XrtManagedHeader *old=NULL,*current=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&old)==XRT_MANAGED_OK);
    CHECK(task_array_length(old)==2 && task_array_of(old,TASKS_I64));
    CHECK(!task_array_of(old,TASKS_UNIT));
    CHECK(xrt_place_copy_replace(snapshot,binding,NULL)==XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,0);
    XrtManagedStatus denied=push_task(binding,id);
    CHECK(denied==XRT_MANAGED_OOM || denied==XRT_MANAGED_LIMIT);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_managed_slot_borrow(frame,0,&current)==XRT_MANAGED_OK && current==old);
    current=NULL;
    CHECK(push_task(binding,id) == XRT_MANAGED_OK);
    CHECK(xrt_managed_slot_borrow(frame,0,&current)==XRT_MANAGED_OK && current!=old);
    CHECK(task_array_length(current)==3 && task_array_length(old)==2);
    /* Unique spare capacity needs only an additional handle owner. */
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(push_task(binding,id) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(task_array_length(current)==4);
    check_task_array_read_rejected(current,-1);
    check_task_array_read_rejected(current,4);
    /* The unique backing is full. Allocation denial must leave all four
     * existing owners intact. */
    xrt_billing_owner_fail_after(s->billing,0);
    denied=push_task(binding,id);
    CHECK(denied==XRT_MANAGED_OOM || denied==XRT_MANAGED_LIMIT);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    XrtManagedHeader *grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK && grown==current);
    CHECK(task_array_length(grown)==4);
    int64_t other_arg=7;
    XrtTaskHandle other=xrt_native_task_spawn_status(scalar,&other_arg,1,1,NULL,0);
    CHECK(push_task(binding,other) == XRT_MANAGED_OK);
    xrt_native_task_release(other,1);
    grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK);
    CHECK(task_array_length(grown)==5 && task_array_length(old)==2);
    XrtTaskHandle last=read_task_array(grown,4);
    CHECK(xrt_native_task_await(last,1).value==7);
    xrt_native_task_release(last,1);
    /* Grow again with an item already owned by multiple transferred rows. */
    for (size_t i=0;i<4;++i) CHECK(push_task(binding,id) == XRT_MANAGED_OK);
    grown=NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&grown)==XRT_MANAGED_OK && task_array_length(grown)==9);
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
    slot_keep(frame, 0, make_task_array(TASKS_I64,&id,1));
    xrt_native_task_release(id,1);
    CHECK(xrt_managed_slot_take(frame,0,survivor)==XRT_MANAGED_OK);
    slot_keep(frame, 3, make_task_array(TASKS_UNIT,NULL,0));
    XrtManagedHeader *unit=NULL;
    CHECK(xrt_managed_slot_borrow(frame,3,&unit)==XRT_MANAGED_OK);
    CHECK(task_array_of(unit,TASKS_UNIT) && !task_array_of(unit,TASKS_I64));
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
    slot_keep(frame, 0, make_task_array(TASKS_I64, &task, 1));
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

/* An owner whose last reference another thread drops: an Array of tasks, or
 * the handle of one. */
typedef struct TaskForeignRelease {
    XrtManagedHeader *owner;
    XrtTaskHandle task;
} TaskForeignRelease;

static void *task_array_release_foreign(void *context) {
    const TaskForeignRelease *release = context;
    xrt_managed_drop(release->owner);
    return NULL;
}

/* Another thread releases the last handle of a promise. It takes the handle
 * away, and passes the task on to the entry thread without touching it. */
static void task_array_published_release(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && xrt_core_hold(s->core)->solo);

    TaskForeignRelease release = {0};
    CHECK(xrt_sched_promise(s, &release.task) == XRT_MANAGED_OK);
    if (context) {
        release.owner = release.task;
    } else {
        XrtManagedRoot *root = xrt_native_managed_root(1);
        XrtManagedFrame *frame = NULL;
        CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
        slot_keep(frame, 0, make_task_array(TASKS_I64, &release.task, 1));
        CHECK(xrt_managed_slot_take(frame, 0, &release.owner) == XRT_MANAGED_OK);
        CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
        CHECK(task_handle_count(release.task) == 2);
        xrt_native_task_release(release.task, 1);
        CHECK(xrt_managed_publish(s->billing, release.owner) == XRT_MANAGED_OK);
        CHECK(task_handle_count(release.task) == 1);
    }

    xr_thread_t thread = {0};
    xrt_sched_lock(s);
    CHECK(xr_thread_create(&thread, task_array_release_foreign, &release));
    CHECK(xr_thread_join(thread, NULL) == 0);
    const XrtTask *record = record_of(release.task);
    CHECK(!task_handle_count(release.task) && !record->handles_gone && record->state == TASK_PROMISE);
    xrt_sched_unlock(s);
    CHECK(xrt_core_hold(s->core)->solo);
    CHECK(xrt_sched_live(s) == 1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && !xrt_sched_live(s));
}

/* The last handle of a task can be the result of another one, any number of
 * times over. */
static XrtTaskResult complete_with_task(const int64_t *arguments, uint32_t count) {
    CHECK(count == 1);
    return (XrtTaskResult){.kind=XRT_TASK_ARRAY, .managed=(XrtManagedHeader *)(intptr_t)arguments[0]};
}
static void task_array_deep_chain(void *context) {
    (void)context;
    enum { DEPTH = 200000 };
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    int64_t seed = 1;
    XrtTaskHandle task = xrt_native_task_spawn_status(scalar, &seed, 1, 1, NULL, 0);
    for (unsigned i = 0; i < DEPTH; ++i) {
        XrtManagedHeader *owner = NULL;
        slot_keep(frame, 0, make_task_array(TASKS_I64, &task, 1));
        CHECK(xrt_managed_slot_take(frame, 0, &owner) == XRT_MANAGED_OK);
        xrt_native_task_release(task, 1);
        const int64_t word = (int64_t)(intptr_t)owner;
        task = xrt_native_task_spawn_status(complete_with_task, &word, 1, 1, NULL, 0);
        CHECK(xrt_native_task_await(task, 1).kind == XRT_TASK_ARRAY);
    }
    CHECK(xrt_sched_live(s) == DEPTH + 1);
    xrt_native_task_release(task, 1);
    CHECK(!xrt_sched_live(s));
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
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
    slot_keep(frame, 0, make_task_array(TASKS_STRING, &release.task, 1));
    CHECK(xrt_managed_slot_take(frame, 0, &release.owner) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    xrt_native_task_release(release.task, 1);
    CHECK(xrt_managed_publish(s->billing, release.owner) == XRT_MANAGED_OK);

    xr_thread_t thread = {0};
    CHECK(xr_thread_create(&thread, task_array_release_foreign, &release));
    CHECK(xr_thread_join(thread, NULL) == 0);
    CHECK(xr_signed_rc_read(&result.string->references) == -2);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK && !xrt_sched_live(s));
    CHECK(xr_signed_rc_read(&result.string->references) == -1);
    xrt_managed_drop(result.string);
}

/* Handles that outlive their execution. */
typedef struct RetiredTaskHandles {
    TaskForeignRelease release[2];
    XrtBillingOwner *billing;
    _Atomic(unsigned) ready;
    _Atomic(bool) drop;
} RetiredTaskHandles;

/* Two handles of one task, or the handles of two tasks. */
static void task_array_handles_survive(void *context) {
    RetiredTaskHandles *test = context;
    XrtScheduler *s = xrt_execution_tasks();
    const bool apart = test->release[1].owner != NULL;
    int64_t value = 71;
    for (size_t i = 0; i < 2; ++i) {
        if (i && !apart) {
            CHECK(xrt_sched_retain(s, test->release[0].task) == XRT_MANAGED_OK);
            test->release[1] = test->release[0];
            break;
        }
        XrtTaskHandle task = xrt_native_task_spawn_status(scalar, &value, 1, 1, NULL, 0);
        CHECK(xrt_native_task_await(task, 1).value == value);
        test->release[i] = (TaskForeignRelease){.owner=task, .task=task};
    }
    test->billing = s->billing;
    CHECK(xrt_billing_owner_retain(test->billing));
}

typedef struct RetiredTaskHandleWorker {
    RetiredTaskHandles *test;
    size_t index;
} RetiredTaskHandleWorker;

static void *task_array_drop_retired_handle(void *context) {
    const RetiredTaskHandleWorker *worker = context;
    RetiredTaskHandles *test = worker->test;
    atomic_fetch_add_explicit(&test->ready, 1, memory_order_release);
    while (!atomic_load_explicit(&test->drop, memory_order_acquire)) xr_thread_yield();
    return task_array_release_foreign(&test->release[worker->index]);
}

static void task_array_retired_handle_releases(const XrtLocationOwner *locations, bool apart) {
    RetiredTaskHandles test = {0};
    XrtManagedHeader marker;
    if (apart) test.release[1].owner = &marker;
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, task_array_handles_survive, &test) == XRT_EXECUTION_COMPLETED);
    /* The storage of the tasks waits for the last handle. */
    CHECK(xrt_billing_owner_stats(test.billing).blocks > 1);
    RetiredTaskHandleWorker workers[] = {{&test, 0}, {&test, 1}};
    xr_thread_t first = {0}, second = {0};
    CHECK(xr_thread_create(&first, task_array_drop_retired_handle, &workers[0]));
    CHECK(xr_thread_create(&second, task_array_drop_retired_handle, &workers[1]));
    uint64_t started = xr_time_monotonic_ns();
    while (atomic_load_explicit(&test.ready, memory_order_acquire) != 2) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(60000000000));
        xr_thread_yield();
    }
    atomic_store_explicit(&test.drop, true, memory_order_release);
    CHECK(xr_thread_join(first, NULL) == 0 && xr_thread_join(second, NULL) == 0);
    CHECK(xrt_billing_owner_stats(test.billing).blocks == 1);
    xrt_billing_owner_drop(test.billing);
}

typedef struct TaskHandleDuringRetirement {
    TaskForeignRelease release;
    xr_thread_t thread;
    XrtBillingOwner *billing;
    _Atomic(bool) retiring_record;
    _Atomic(bool) released;
} TaskHandleDuringRetirement;

static void *task_array_release_retiring_handle(void *context) {
    TaskHandleDuringRetirement *test = context;
    uint64_t started = xr_time_monotonic_ns();
    while (!atomic_load_explicit(&test->retiring_record, memory_order_acquire)) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(60000000000));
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
    TaskHandleDuringRetirement *test = context;
    /* The failure of the root stops the queued task before it starts. The
     * scheduler no longer takes tasks back, and still destroys this one. */
    atomic_store_explicit(&test->retiring_record, true, memory_order_release);
    uint64_t started = xr_time_monotonic_ns();
    while (!atomic_load_explicit(&test->released, memory_order_acquire)) {
        CHECK(xr_time_monotonic_ns() - started < UINT64_C(60000000000));
        xr_thread_yield();
    }
}

static void task_array_open_retiring_handle(void *context) {
    TaskHandleDuringRetirement *test = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    test->release.task = spawn_owned(task_array_retirement_child, test, task_array_retiring_record);
    test->release.owner = test->release.task;
    test->billing = s->billing;
    CHECK(xrt_billing_owner_retain(test->billing));
    CHECK(xr_thread_create(&test->thread, task_array_release_retiring_handle, test));
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

static void task_array_handle_release_during_retirement(const XrtLocationOwner *locations) {
    TaskHandleDuringRetirement test = {0};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_run_embedded(locations, &failure, task_array_open_retiring_handle, &test) == XRT_EXECUTION_FAILURE);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    CHECK(xr_thread_join(test.thread, NULL) == 0 && atomic_load_explicit(&test.released, memory_order_acquire));
    xrt_execution_failure_drop(&failure);
    CHECK(xrt_billing_owner_stats(test.billing).blocks == 1);
    xrt_billing_owner_drop(test.billing);
}

static void task_array_other_execution(void *context) {
    XrtManagedHeader *owner=context;
    CHECK(task_array_of(owner,TASKS_I64));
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
    slot_keep(frame, 0, make_task_array(TASKS_I64,&failed,1));
    xrt_native_task_release(failed,1);
    int64_t arg=42;
    XrtTaskHandle next=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    CHECK(xrt_native_task_await(next,1).value==42);
    xrt_native_task_release(next,1);
    XrtExecutionFailure failure={0};
    CHECK(xrt_execution_task_guard(task_array_drop_slot,frame,&failure));
    CHECK(xrt_managed_frame_leave(root,frame)==XRT_MANAGED_OK);
}
