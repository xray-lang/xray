/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_parallel_plan.c - Reusable lane states and guarded Plan retirement
 */
#include "os/os_thread.h"
#include "os/os_time.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_array_backing.h"
#include "xray_native_place.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "slot_support.h"
#include "../vm/vm_death.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)

typedef struct PlanTestRow {
    XrtManagedHeader *options;
    XrtManagedHeader *states;
    int64_t lifecycle;
    XrtManagedHeader *empty;
} PlanTestRow;

static const char plan_test_names[] = "workersoptions_states_lifecycle_empty";
static const size_t plan_test_owners[] = {
    0, offsetof(PlanTestRow, options), offsetof(PlanTestRow, states), offsetof(PlanTestRow, empty)
};
static const XrtValueImageSlot plan_test_fields[] = {
    {1, XRT_VALUE_FIELD_MUTABLE, 0, 0, 7},
    {4, 0, offsetof(PlanTestRow, options), 7, 7},
    {2, XRT_VALUE_FIELD_MUTABLE, offsetof(PlanTestRow, states), 14, 7},
    {1, XRT_VALUE_FIELD_MUTABLE, offsetof(PlanTestRow, lifecycle), 21, 10},
    {2, 0, offsetof(PlanTestRow, empty), 31, 6}
};
static const XrtValueImageType plan_test_types[] = {
    {.kind=XRT_VALUE_I64, .size=sizeof(int64_t), .alignment=_Alignof(int64_t)},
    {.kind=XRT_VALUE_ARRAY_I64, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1},
    {.kind=XRT_VALUE_RECORD, .size=sizeof(int64_t), .alignment=_Alignof(int64_t), .field_count=1},
    {.kind=XRT_VALUE_CLASS, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1, .element=3},
    {.kind=XRT_VALUE_RECORD, .size=sizeof(PlanTestRow), .alignment=_Alignof(PlanTestRow),
        .first_owned=1, .owned_count=3, .first_field=1, .field_count=4},
    {.kind=XRT_VALUE_CLASS, .size=sizeof(void *), .alignment=_Alignof(void *), .owned_count=1, .element=5}
};
static const XrtValueImage plan_test_image = {
    .types=plan_test_types, .type_count=6, .slots=plan_test_fields, .slot_count=5,
    .owned_offsets=plan_test_owners, .owned_count=4, .names=plan_test_names,
    .name_bytes=sizeof(plan_test_names) - 1
};

typedef struct PlanProbe {
    XrtNativeClassField lifecycle;
    atomic_uint arrived, visits;
    uint64_t submitter;
    _Atomic(uint64_t) worker;
    bool fail, close, fatal;
} PlanProbe;

static void plan_forbidden(uintptr_t environment, int64_t state, int64_t index) {
    (void)environment; (void)state; (void)index;
    CHECK(false);
}

/* 512 items are 256 two-item blocks claimed by two lanes. The submitter is
 * lane 0 with state 101 and starts at the first block; the worker lane has
 * state 202 on one other thread. Each lane's first block waits for the other,
 * so both run before any lane takes a second block. */
static void plan_visit(PlanProbe *probe, int64_t state, int64_t index) {
    CHECK(index >= 5 && index < 517);
    CHECK(state == 101 || state == 202);
    atomic_fetch_add_explicit(&probe->visits, 1, memory_order_relaxed);
    const uint64_t thread = xr_thread_current_id();
    bool first = index == 5;
    if (state == 101) {
        CHECK(thread == probe->submitter);
    } else {
        uint64_t worker = 0;
        first = atomic_compare_exchange_strong(&probe->worker, &worker, thread);
        CHECK(thread != probe->submitter && (first || worker == thread));
    }
    if (first) {
        atomic_fetch_add_explicit(&probe->arrived, 1, memory_order_release);
        const uint64_t start = xr_time_monotonic_ns();
        while (atomic_load_explicit(&probe->arrived, memory_order_acquire) < 2) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
            xr_thread_yield();
        }
    }
}

static void plan_index(uintptr_t environment, int64_t state, int64_t index) {
    PlanProbe *probe = (PlanProbe *)environment;
    plan_visit(probe, state, index);
    if (index != 5) return;
    CHECK(xrt_native_parallel_plan_i64(&probe->lifecycle, 1, 3, 0, 200, 0, plan_forbidden, 0, 1) == 2);
    if (probe->close) {
        const int64_t closing = 2;
        xrt_native_class_scalar_field_write(&probe->lifecycle, &closing, sizeof(closing), 1);
        CHECK(xrt_native_parallel_plan_i64(&probe->lifecycle, 1, 3, 0, 0, 0, plan_forbidden, 0, 1) == 1);
    }
    if (probe->fail) {
        if (probe->fatal) xrt_fatal_typed(xrt_exec_current(), 421, 1);
        CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
    }
}

static void exercise_plan(void *context) {
    PlanProbe *probe = context;
    CHECK(xrt_native_parallel_plan_i64(&probe->lifecycle, 1, 3, 5, 512, 0,
        plan_index, (uintptr_t)probe, 1) == 0);
}

/* Lane state is private scratch: results depend on the index alone, since
 * the lane that runs a block is not part of the program's meaning. */
static int64_t plan_map_index(uintptr_t environment, int64_t state, int64_t index) {
    plan_index(environment, state, index);
    return index;
}

typedef struct PlanMapProbe {
    PlanProbe *plan;
    XrtManagedFrame *frame;
} PlanMapProbe;

static void exercise_plan_map(void *context) {
    PlanMapProbe *probe = context;
    slot_keep(probe->frame, 4, xrt_native_parallel_plan_map_scalar(XRT_BACKING_ARRAY_I64,
        &probe->plan->lifecycle, 1, 3, 5, 512, 0,
        (XrtNativePlanScalarMapper){.i64=plan_map_index}, (uintptr_t)probe->plan, 1));
}

static int64_t plan_lifecycle(const PlanProbe *probe) {
    int64_t state;
    const void *value = xrt_native_class_field(probe->lifecycle.instance, &plan_test_image, 6, 2, 1);
    memcpy(&state, value, sizeof(state));
    return state;
}

static XrtManagedHeader *plan_test_owner(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, slot, &owner) == XRT_MANAGED_OK && owner);
    return owner;
}

static void plan_single_lane(uintptr_t environment, int64_t state, int64_t index) {
    atomic_uint *visits = (atomic_uint *)environment;
    CHECK(state == 101 && index >= 7 && index < 263);
    atomic_fetch_add_explicit(visits, 1, memory_order_relaxed);
}

typedef struct PlanReduceProbe {
    PlanProbe *plan;
    unsigned merged;
    bool fail_merge;
} PlanReduceProbe;

static const int64_t reduce_initial = INT64_C(4294967296);

static int64_t plan_reduce_item(uintptr_t environment, int64_t state, int64_t index) {
    plan_index(environment, state, index);
    return index;
}

static int64_t plan_reduce_add(uintptr_t environment, int64_t left, int64_t right) {
    PlanReduceProbe *probe = (PlanReduceProbe *)environment;
    if (left < reduce_initial) return left + right;
    CHECK(xr_thread_current_id() == probe->plan->submitter);
    CHECK(xrt_native_parallel_plan_i64(&probe->plan->lifecycle, 1, 3, 0, 0, 0, plan_forbidden, 0, 1) == 2);
    /* Block b holds items 5 + 2b and 6 + 2b; partials merge in block order. */
    CHECK(probe->merged < 256 && right == 11 + 4 * (int64_t)probe->merged);
    ++probe->merged;
    if (probe->fail_merge) {
        CHECK(probe->merged == 1);
        if (probe->plan->fatal) xrt_fatal_typed(xrt_exec_current(), 422, 1);
        CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
        return 0;
    }
    return left + right;
}

static void exercise_plan_reduce(void *context) {
    PlanReduceProbe *probe = context;
    int64_t result = xrt_native_parallel_plan_reduce_i64(&probe->plan->lifecycle, 1, 3, 5, 512, 0, reduce_initial,
        plan_reduce_item, (uintptr_t)probe->plan, plan_reduce_add, (uintptr_t)probe, 1);
    if (probe->plan->fail || probe->fail_merge)
        CHECK(xrt_exec_current()->status != XRT_STATUS_OK && !result);
    else CHECK(xrt_exec_current()->status == XRT_STATUS_OK && result == reduce_initial + 133376);
}

static void check_plan_reduce(PlanProbe *plan) {
    PlanReduceProbe empty = {.plan=plan};
    CHECK(xrt_native_parallel_plan_reduce_i64(&plan->lifecycle, 1, 3, INT64_MAX, 0, 0, reduce_initial,
        plan_reduce_item, (uintptr_t)plan, plan_reduce_add, (uintptr_t)&empty, 1) == reduce_initial);
    CHECK(!empty.merged && !atomic_load(&plan->visits));
    for (unsigned run = 0; run < 4; ++run) {
        PlanReduceProbe probe = {.plan=plan, .fail_merge=run == 2};
        atomic_store(&plan->arrived, 0);
        atomic_store(&plan->worker, 0);
        atomic_store(&plan->visits, 0);
        plan->fail = run == 1;
        XrtExecutionFailure failure = {0};
        if (plan->fail || probe.fail_merge) {
            plan->fatal = true;
            VM_FATAL(exercise_plan_reduce(&probe), plan->fail ? VM_REM_ZERO : VM_OUT_OF_RANGE);
            plan->fatal = false;
        }
        exercise_plan_reduce(&probe);
        CHECK(xrt_exec_current()->status == (plan->fail || probe.fail_merge ? XRT_STATUS_CANCEL : XRT_STATUS_OK));
        CHECK(atomic_load(&plan->arrived) == 2 && plan_lifecycle(plan) == 0);
        if (plan->fail || probe.fail_merge) {
            xrt_exec_take(xrt_exec_current(), &failure);
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
                failure.detail.value.source_id == 1);
            CHECK(probe.merged == run - 1);
            xrt_execution_failure_drop(&failure);
        } else {
            CHECK(!failure.kind && atomic_load(&plan->visits) == 512 && probe.merged == 256);
        }
    }
}

typedef struct PlanMapIntoProbe {
    PlanProbe *plan;
    XrtManagedFrame *frame;
    int64_t count, bias;
} PlanMapIntoProbe;

static int64_t plan_map_into_item(uintptr_t environment, int64_t state, int64_t index) {
    const PlanMapIntoProbe *probe = (const PlanMapIntoProbe *)environment;
    plan_visit(probe->plan, state, index);
    if (probe->plan->fail && index == 5) {
        if (probe->plan->fatal) xrt_fatal_typed(xrt_exec_current(), 421, 1);
        CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
        return 0;
    }
    return index + probe->bias;
}

static void exercise_plan_map_into(void *context) {
    PlanMapIntoProbe *probe = context;
    atomic_store(&probe->plan->arrived, 0);
    atomic_store(&probe->plan->worker, 0);
    const XrtPlace binding = {.frame=probe->frame, .slot=1, .nulls=XRT_PLACE_NONNULL};
    xrt_native_parallel_plan_map_into_scalar(&binding, XRT_BACKING_ARRAY_I64,
        &probe->plan->lifecycle, 1, 3, 5, probe->count, 0,
        (XrtNativePlanScalarMapper){.i64=plan_map_into_item}, (uintptr_t)probe, 1);
}

static void check_plan_map_contents(const XrtArrayBacking *array, int64_t bias) {
    CHECK(array->length == 512);
    for (size_t position = 0; position < array->length; ++position) {
        int64_t item;
        memcpy(&item, array->elements + position * sizeof(item), sizeof(item));
        CHECK(item == 5 + (int64_t)position + bias);
    }
}

static void check_plan_map_into_failure(PlanMapIntoProbe *probe) {
    probe->plan->fail = true;
    XrtExecutionFailure failure = {0};
    probe->plan->fatal = true;
    VM_FATAL(exercise_plan_map_into(probe), VM_REM_ZERO);
    probe->plan->fatal = false;
    exercise_plan_map_into(probe);
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    xrt_exec_take(xrt_exec_current(), &failure);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    CHECK(atomic_load(&probe->plan->arrived) == 2 && plan_lifecycle(probe->plan) == 0);
    XrtManagedHeader *scratch = NULL;
    CHECK(xrt_managed_slot_borrow(probe->frame, 5, &scratch) == XRT_MANAGED_OK && !scratch);
    xrt_execution_failure_drop(&failure);
    probe->plan->fail = false;
}

static void check_plan_map_into(PlanProbe *plan, XrtManagedFrame *frame,
    const XrtBackingTypes *types, XrtBillingOwner *billing) {
    const int64_t initial[] = {77, -41};
    CHECK(SLOT_INTO(frame, 1, xrt_array_backing_i64_create(types, initial, 2, 514, &slot_out)) == XRT_MANAGED_OK);
    XrtArrayBacking *original = (XrtArrayBacking *)plan_test_owner(frame, 1);
    PlanMapIntoProbe probe = {.plan=plan, .frame=frame, .count=512};
    check_plan_map_into_failure(&probe);
    CHECK(plan_test_owner(frame, 1) == &original->managed && original->length == 2 &&
        !memcmp(original->elements, initial, sizeof(initial)));

    const size_t allocations = xrt_billing_owner_stats(billing).allocations;
    xrt_billing_owner_fail_after(billing, 0);
    exercise_plan_map_into(&probe);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(xrt_billing_owner_stats(billing).allocations == allocations);
    CHECK(plan_test_owner(frame, 1) == &original->managed && original->capacity == 514);
    CHECK(atomic_load(&plan->arrived) == 2);
    check_plan_map_contents(original, 0);

    CHECK(xrt_place_copy_borrowed((XrtPlace){.frame=frame,.slot=6,.nulls=XRT_PLACE_NONNULL}, &original->managed) == XRT_MANAGED_OK);
    probe.bias = 4000;
    check_plan_map_into_failure(&probe);
    CHECK(plan_test_owner(frame, 1) == &original->managed);
    check_plan_map_contents(original, 0);
    exercise_plan_map_into(&probe);
    const XrtArrayBacking *replacement = (const XrtArrayBacking *)plan_test_owner(frame, 1);
    CHECK(replacement != original && plan_test_owner(frame, 6) == &original->managed);
    check_plan_map_contents(original, 0);
    check_plan_map_contents(replacement, 4000);

    probe.count = 0;
    exercise_plan_map_into(&probe);
    CHECK((const XrtArrayBacking *)plan_test_owner(frame, 1) == replacement &&
        !replacement->length && !atomic_load(&plan->arrived));
}

static void parallel_plan(void *context) {
    (void)context;
    /* Each failing lane runs twice. A fatal probe cannot return. The
     * cancellation run checks retirement, rollback and reuse. */
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    scheduler->cpu_limit = NULL;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    CHECK(xrt_native_parallel_workers(0, 1) == 2 && xrt_native_parallel_workers(1, 1) == 1);
    CHECK(xrt_native_parallel_workers(INT64_MAX, 1) == 2 && !xrt_sched_threads(scheduler));

    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 7, &frame) == XRT_MANAGED_OK);
    const XrtBackingTypes *types = NULL;
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(xrt_value_root_current(1), &billing) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), &types) == XRT_MANAGED_OK);
    const int64_t workers = 2;
    const int64_t init[] = {101, 202};
    slot_keep(frame, 0, xrt_native_class_create(&plan_test_image, 4, &workers, 1));
    CHECK(SLOT_INTO(frame, 1, xrt_array_backing_i64_create(types, init, 2, 2, &slot_out)) == XRT_MANAGED_OK);
    CHECK(SLOT_INTO(frame, 2, xrt_array_backing_i64_create(types, NULL, 0, 0, &slot_out)) == XRT_MANAGED_OK);
    const PlanTestRow row = {plan_test_owner(frame, 0), plan_test_owner(frame, 1), 0, plan_test_owner(frame, 2)};
    slot_keep(frame, 3, xrt_native_class_create(&plan_test_image, 6, &row, 1));
    CHECK(xrt_managed_slot_drop(frame, 1) == XRT_MANAGED_OK);
    PlanProbe probe = {.lifecycle={plan_test_owner(frame, 3), &plan_test_image, 6, 2},
        .submitter=xr_thread_current_id()};
    CHECK(xrt_native_parallel_plan_i64(&probe.lifecycle, 1, 3, 0, 0, 0, plan_forbidden, 0, 1) == 0);

    atomic_uint single_visits = 0;
    CHECK(xrt_native_parallel_plan_i64(&probe.lifecycle, 1, 3, 7, 256, 1,
        plan_single_lane, (uintptr_t)&single_visits, 1) == 0);
    CHECK(atomic_load(&single_visits) == 256);
    check_plan_reduce(&probe);

    PlanMapProbe mapped = {&probe, frame};
    probe.fail = true;
    XrtExecutionFailure map_failure = {0};
    probe.fatal = true;
    VM_FATAL(exercise_plan_map(&mapped), VM_REM_ZERO);
    probe.fatal = false;
    exercise_plan_map(&mapped);
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    xrt_exec_take(xrt_exec_current(), &map_failure);
    CHECK(map_failure.kind == XRT_FAILURE_VALUE && map_failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        map_failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&map_failure);
    XrtManagedHeader *unpublished = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 4, &unpublished) == XRT_MANAGED_OK && !unpublished);
    CHECK(plan_lifecycle(&probe) == 0);

    probe.fail = false;
    atomic_store(&probe.arrived, 0);
    atomic_store(&probe.worker, 0);
    exercise_plan_map(&mapped);
    const XrtArrayBacking *array = (const XrtArrayBacking *)plan_test_owner(frame, 4);
    check_plan_map_contents(array, 0);
    CHECK(xrt_managed_slot_drop(frame, 4) == XRT_MANAGED_OK);
    check_plan_map_into(&probe, frame, types, billing);

    for (unsigned run = 0; run < 4; ++run) {
        atomic_store(&probe.arrived, 0);
        atomic_store(&probe.worker, 0);
        atomic_store(&probe.visits, 0);
        probe.fail = run == 1 || run == 3;
        probe.close = run == 3;
        const XrtBillingStats before = xrt_billing_owner_stats(billing);
        XrtExecutionFailure failure = {0};
        if (probe.fail) {
            probe.fatal = true;
            VM_FATAL(exercise_plan(&probe), VM_REM_ZERO);
            probe.fatal = false;
        }
        exercise_plan(&probe);
        CHECK(xrt_exec_current()->status == (probe.fail ? XRT_STATUS_CANCEL : XRT_STATUS_OK));
        CHECK(atomic_load(&probe.arrived) == 2 && atomic_load(&probe.worker) != probe.submitter);
        if (probe.fail) {
            xrt_exec_take(xrt_exec_current(), &failure);
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
                failure.detail.value.source_id == 1);
            xrt_execution_failure_drop(&failure);
        } else {
            CHECK(!failure.kind && atomic_load(&probe.visits) == 512);
        }
        CHECK(plan_lifecycle(&probe) == (probe.close ? 3 : 0));
        if (probe.close) CHECK(xrt_billing_owner_stats(billing).blocks + 1 == before.blocks);
    }
    CHECK(xrt_native_parallel_plan_i64(&probe.lifecycle, 1, 3, 0, 512, 0, plan_forbidden, 0, 1) == 1);
    XrtNativeClassField states = probe.lifecycle;
    states.field = 1;
    slot_keep(frame, 4, xrt_native_class_array_field_copy(&states, 1));
    CHECK(plan_test_owner(frame, 4) == row.empty);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

int main(int argc, char **argv) {
    bool child = vm_death_child(argc, argv);
    const XrtSourceLocation location = {.path="plan.xr", .path_length=7, .line=4, .column=2};
    const XrtSourceMap map = {.locations=&location, .count=1};
    xrt_run_standalone(&map, parallel_plan, NULL, 0, xrt_task_runtime());
    return child ? 2 : 0;
}
