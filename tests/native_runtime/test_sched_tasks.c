/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#include "os/os_thread.h"
#include "slot_support.h"
#include "proven_rejection.h"
#include "../vm/vm_death.h"
#include "os/os_time.h"
#include "base/xconstants.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_task_record.h"
#include "runtime/native/xnative_values.h"
#include "runtime/native/xnative_array_backing.h"
#include "xray_native_entries.h"
#include "xray_native_array.h"
#include "xray_native_channel.h"
#include "xray_native_place.h"
#include "xray_native_values.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define test_dup _dup
#define test_dup2 _dup2
#define test_fileno _fileno
#else
#include <unistd.h>
#define test_dup dup
#define test_dup2 dup2
#define test_fileno fileno
#endif

#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
/* Once every task has finished, the scheduler goes quiet. A worker that a
 * reclaim woke may still be on its way back to sleep with its processor,
 * so quiet is a state the scheduler reaches, not one it is in the moment a
 * wait returns. */
static bool sched_settles(const XrtScheduler *s) {
    uint64_t start = xr_time_monotonic_ns();
    while (xrt_sched_has_runnable(s)) {
        if (xr_time_monotonic_ns() - start >= UINT64_C(5000000000)) return false;
        xr_thread_yield();
    }
    return true;
}
static unsigned runs, drops;

/* 17 items make 17 one-item blocks. A lane's first block waits until every
 * lane has started one, which proves the lanes run on distinct threads at
 * once; later blocks go to whichever lane claims them. */
typedef struct BatchProbe {
    atomic_uint arrived, nested, calls;
    atomic_uint seen[17];
    _Atomic(uint64_t) threads[4];
    uint32_t lanes;
    bool fail;
} BatchProbe;

/* Exercise cancellation rollback on the returning path and the identical
 * failure sites in child processes for fatal diagnostics. */
static unsigned fatal_lane_code;
static void batch_failure(uint32_t code, uint32_t source) {
    if (fatal_lane_code == code) xrt_fatal_typed(xrt_exec_current(), code, source);
    CHECK(xrt_fail_cancel(xrt_exec_current(), source) == XRT_STATUS_CANCEL);
}

static void batch_nested(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    BatchProbe *probe = context;
    CHECK(lane < 2 && end == begin + 1 && end <= 4);
    atomic_fetch_add_explicit(&probe->nested, (unsigned)(end - begin), memory_order_relaxed);
}

static void batch_lanes(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    BatchProbe *probe = context;
    CHECK(lane < probe->lanes && end == begin + 1 && end <= 17);
    CHECK(atomic_fetch_add_explicit(&probe->seen[begin], 1, memory_order_relaxed) == 0);
    atomic_fetch_add_explicit(&probe->calls, 1, memory_order_relaxed);
    uint64_t thread = 0;
    const uint64_t current = xr_thread_current_id();
    if (atomic_compare_exchange_strong(&probe->threads[lane], &thread, current)) {
        atomic_fetch_add_explicit(&probe->arrived, 1, memory_order_release);
        const uint64_t start = xr_time_monotonic_ns();
        while (atomic_load_explicit(&probe->arrived, memory_order_acquire) != probe->lanes) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
            xr_thread_yield();
        }
        if (lane == 1 && probe->fail) {
            XrtManagedFrame *frame = NULL;
            CHECK(xrt_managed_frame_enter(xrt_native_managed_root(1), 1, &frame) == XRT_MANAGED_OK);
            slot_keep(frame, 0, xrt_native_string_create("failed lane", 11, 1));
            batch_failure(420, 1);
            return;
        }
    } else CHECK(thread == current);
    XrtExecutionFailure failure = {0};
    CHECK(xrt_sched_batch(xrt_execution_tasks(), 4, 2, batch_nested, probe, &failure) == XRT_MANAGED_OK);
    CHECK(!failure.kind);
}

static void parallel_batch(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 4;
    s->cpu_limit = NULL;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    uint64_t caller = xr_thread_current_id();
    for (unsigned fail = 0; fail < 2; ++fail) {
        BatchProbe probe = {.lanes=fail ? 2u : 4u,.fail=fail != 0};
        XrtExecutionFailure failure = {0};
        CHECK(xrt_sched_batch(s, 17, fail ? 2 : 0, batch_lanes, &probe, &failure) == XRT_MANAGED_OK);
        CHECK(atomic_load(&probe.threads[0]) == caller && atomic_load(&probe.arrived) == probe.lanes);
        for (uint32_t lane = 1; lane < probe.lanes; ++lane)
            for (uint32_t earlier = 0; earlier < lane; ++earlier)
                CHECK(atomic_load(&probe.threads[lane]) != atomic_load(&probe.threads[earlier]));
        const unsigned calls = atomic_load(&probe.calls);
        if (fail) {
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
            xrt_execution_failure_drop(&failure);
            CHECK(calls >= probe.lanes && atomic_load(&probe.nested) == 4 * (calls - 1));
        } else {
            CHECK(!failure.kind && calls == 17 && atomic_load(&probe.nested) == 68);
            for (uint32_t block = 0; block < 17; ++block) CHECK(atomic_load(&probe.seen[block]) == 1);
        }
        const unsigned nested = atomic_load(&probe.nested);
        CHECK(xrt_sched_batch(s, 0, 2, batch_nested, &probe, &failure) == XRT_MANAGED_OK);
        CHECK(xrt_sched_batch(s, 4, 1, batch_nested, &probe, &failure) == XRT_MANAGED_OK);
        CHECK(!failure.kind && atomic_load(&probe.nested) == nested + 4);
        CHECK(!xrt_sched_live(s) && !xrt_sched_suspensions(s) && !xrt_sched_frames_held(s));
    }
}

typedef struct MapProbe {
    atomic_uint arrived;
    XrtManagedFrame *frame;
    bool fail;
} MapProbe;

static int64_t map_range_index(uintptr_t environment, int64_t index) {
    MapProbe *probe = (MapProbe *)environment;
    if (index == -512 || index == 0) {
        atomic_fetch_add_explicit(&probe->arrived, 1, memory_order_release);
        uint64_t start = xr_time_monotonic_ns();
        while (atomic_load_explicit(&probe->arrived, memory_order_acquire) != 2) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
            xr_thread_yield();
        }
        if (index == 0 && probe->fail) {
            batch_failure(421, 1);
            return 0;
        }
    }
    return index * 3 + 7;
}

static void exercise_map(void *context) {
    MapProbe *probe = context;
    slot_keep(probe->frame, 0, xrt_native_parallel_map_scalar(XRT_BACKING_ARRAY_I64, -512, 1024, 2,
        (XrtNativeScalarMapper){.i64=map_range_index}, (uintptr_t)probe, 1));
}

static void invalid_map_lane(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output) {
    (void)context; (void)lane; (void)start; (void)begin; (void)end; (void)output;
    CHECK(false);
}

static void parallel_map(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    scheduler->cpu_limit = NULL;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_backings(xrt_value_root_current(1), &types) == XRT_MANAGED_OK);

    MapProbe probe = {.frame = frame, .fail = true};
    XrtExecutionFailure failure = {0};
    exercise_map(&probe);
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    xrt_exec_take(xrt_exec_current(), &failure);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && !owner);

    XrtManagedHeader *refused = NULL;
    CHECK(xrt_parallel_map_scalar(&refused, types, XRT_BACKING_ARRAY_I64, INT64_MAX, 2, 2, invalid_map_lane, NULL,
        &failure) == XRT_MANAGED_OVERFLOW && !refused);
    CHECK(xrt_parallel_map_scalar(&refused, types, XRT_BACKING_ARRAY_I64, 0, INT64_MAX, 2, invalid_map_lane, NULL,
        &failure) == XRT_MANAGED_OVERFLOW && !refused);

    atomic_store(&probe.arrived, 0);
    probe.fail = false;
    exercise_map(&probe);
    CHECK(atomic_load(&probe.arrived) == 2);
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && owner);
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    CHECK(array->length == 1024 && array->capacity == 1024);
    for (size_t i = 0; i < array->length; ++i) {
        int64_t item;
        memcpy(&item, array->elements + i * sizeof(item), sizeof(item));
        CHECK(item == ((int64_t)i - 512) * 3 + 7);
    }
    CHECK(xrt_managed_slot_drop(frame, 0) == XRT_MANAGED_OK);

    slot_keep(frame, 0, xrt_native_parallel_map_scalar(XRT_BACKING_ARRAY_I64, 0, 0, 2,
        (XrtNativeScalarMapper){.i64=map_range_index}, (uintptr_t)&probe, 1));
    owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && owner &&
        !((const XrtArrayBacking *)owner)->length);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

typedef struct StringMapProbe {
    XrtManagedFrame *destination;
    atomic_uint arrived;
    XrtManagedHeader *observed[256];
    bool fail;
} StringMapProbe;

static void string_map_lane(const XrtFunction *body, XrtInlineValueHome home,
    int64_t start, uint64_t begin, uint64_t end, unsigned char *output, uint32_t source) {
    StringMapProbe *probe = (StringMapProbe *)body->environment;
    XrtManagedFrame *frame = home.frame;
    XrtManagedRoot *root = xrt_native_managed_root(source);
    CHECK(root && xrt_managed_frame_root(frame) == root && home.first_owner == 0);
    size_t bytes = 0;
    void *payload = NULL;
    CHECK(xrt_managed_frame_payload(frame, &payload, &bytes) == XRT_MANAGED_OK);
    XrtManagedHeader **slots = home.value;
    CHECK(payload == slots && bytes == sizeof(*slots));
    for (uint64_t index = begin; index < end; ++index) {
        CHECK(!slots[0]);
        char label = (char)('A' + (start + (int64_t)index) % 26);
        slot_keep(frame, 0, xrt_native_string_create(&label, sizeof(label), source));
        if (index == begin) {
            XrtManagedHeader *held = slots[0];
            XrtManagedFrame *nested = NULL;
            CHECK(held && xrt_managed_frame_enter(root, 1, &nested) == XRT_MANAGED_OK);
            CHECK(xrt_managed_root_has_active_frame(root, frame) && slots[0] == held);
            CHECK(xrt_managed_frame_leave(root, nested) == XRT_MANAGED_OK && slots[0] == held);
        }
        if (probe->fail) {
            CHECK(xrt_managed_retain(slots[0]));
            probe->observed[index] = slots[0];
            if (index == 128) {
                batch_failure(421, source);
                return;
            }
        }
        XrtManagedHeader *value = NULL;
        CHECK(xrt_managed_slot_take(frame, 0, &value) == XRT_MANAGED_OK);
        memcpy(output + (size_t)index * sizeof(value), &value, sizeof(value));
        /* 256 items are 256 one-item blocks: the first block of each lane
         * waits for the other, so both lanes have output before item 128. */
        if (index == begin) {
            atomic_fetch_add_explicit(&probe->arrived, 1, memory_order_release);
            uint64_t entered = xr_time_monotonic_ns();
            while (atomic_load_explicit(&probe->arrived, memory_order_acquire) < 2) {
                CHECK(xr_time_monotonic_ns() - entered < UINT64_C(5000000000));
                xr_thread_yield();
            }
        }
    }
}

static void exercise_string_map(void *context) {
    StringMapProbe *probe = context;
    const XrtFunction body = {.entry=probe, .environment=(uintptr_t)probe};
    slot_keep(probe->destination, 0, xrt_native_parallel_map_string(3, 256, 2, body, string_map_lane, 1));
}

static void parallel_map_string(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    scheduler->cpu_limit = NULL;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    StringMapProbe probe = {.destination=frame};

    exercise_string_map(&probe);
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && owner);
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    CHECK(array->length == 256 && array->capacity == 256);
    for (size_t i = 0; i < array->length; ++i) {
        const XrtStringBacking *item = NULL;
        CHECK(xrt_array_backing_string_at(array, i, &item) == XRT_MANAGED_OK);
        CHECK(item->length == 1 && item->bytes[0] == (char)('A' + (3 + i) % 26));
    }
    CHECK(xrt_managed_slot_drop(frame, 0) == XRT_MANAGED_OK);
    atomic_store(&probe.arrived, 0);
    probe.fail = true;
    XrtExecutionFailure failure = {0};
    exercise_string_map(&probe);
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    xrt_exec_take(xrt_exec_current(), &failure);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && !owner);
    CHECK(probe.observed[0] && probe.observed[1] && probe.observed[128]);
    for (size_t i = 0; i < sizeof(probe.observed) / sizeof(probe.observed[0]); ++i) {
        XrtManagedHeader *item = probe.observed[i];
        if (item) {
            CHECK(xr_signed_rc_unique(&item->references));
            xrt_managed_drop(item);
        }
    }

    atomic_store(&probe.arrived, 0);
    probe.fail = false;
    exercise_string_map(&probe);
    CHECK(xrt_managed_slot_borrow(frame, 0, &owner) == XRT_MANAGED_OK && owner);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

/* 17 items reduce as 17 one-item blocks whose partials merge in block
 * order, whichever lane computed them. */
typedef struct ReductionProbe {
    atomic_uint lanes;
    uint64_t caller;
    int64_t merged[17];
    uint32_t merge_count;
    bool rendezvous, fail_lane, fail_merge;
} ReductionProbe;

static int64_t reduction_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    ReductionProbe *probe = context;
    CHECK(lane < 4 && end == begin + 1 && end <= 17);
    atomic_fetch_add_explicit(&probe->lanes, 1, memory_order_release);
    if (probe->rendezvous) {
        const uint64_t start = xr_time_monotonic_ns();
        while (atomic_load_explicit(&probe->lanes, memory_order_acquire) < 4) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
            xr_thread_yield();
        }
    }
    if (begin == 5 && probe->fail_lane) {
        XrtManagedFrame *frame = NULL;
        CHECK(xrt_managed_frame_enter(xrt_native_managed_root(1), 1, &frame) == XRT_MANAGED_OK);
        slot_keep(frame, 0, xrt_native_string_create("lane panic", 10, 1));
        batch_failure(421, 1);
        return 0;
    }
    return (int64_t)begin + 1;
}

static int64_t reduction_combine(void *context, int64_t left, int64_t right) {
    ReductionProbe *probe = context;
    CHECK(xr_thread_current_id() == probe->caller);
    CHECK(probe->merge_count < 17);
    probe->merged[probe->merge_count++] = right;
    if (probe->fail_merge) {
        XrtManagedFrame *frame = NULL;
        CHECK(xrt_managed_frame_enter(xrt_native_managed_root(1), 1, &frame) == XRT_MANAGED_OK);
        slot_keep(frame, 0, xrt_native_string_create("merge panic", 11, 1));
        batch_failure(422, 1);
        return 0;
    }
    return left + right;
}

static int64_t reduction_item(uintptr_t context, int64_t index) {
    const int64_t *bias = (const int64_t *)context;
    return index + *bias;
}

static int64_t reduction_add(uintptr_t context, int64_t left, int64_t right) {
    atomic_uint *calls = (atomic_uint *)context;
    atomic_fetch_add_explicit(calls, 1, memory_order_relaxed);
    return left + right;
}

static void parallel_reduce(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 4;
    scheduler->cpu_limit = NULL;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    const uint64_t caller = xr_thread_current_id();

    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        ReductionProbe probe = {.caller=caller, .rendezvous=attempt==0,
            .fail_lane=attempt==1, .fail_merge=attempt==2};
        const XrtBatchWordReduce request = {.count=17, .requested=0, .initial=103,
            .lane=reduction_lane, .combine=reduction_combine, .context=&probe};
        XrtExecutionFailure failure = {0};
        int64_t result = -1;
        CHECK(xrt_sched_reduce_word(scheduler, &request, &result, &failure) == XRT_MANAGED_OK);
        if (!attempt) {
            CHECK(!failure.kind && result == 103 + 17 * 18 / 2);
            CHECK(atomic_load(&probe.lanes) == 17 && probe.merge_count == 17);
            for (uint32_t block = 0; block < 17; ++block) CHECK(probe.merged[block] == (int64_t)block + 1);
        } else {
            CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
            CHECK(result == -1 && probe.merge_count == attempt - 1);
            xrt_execution_failure_drop(&failure);
        }
        CHECK(!xrt_sched_live(scheduler) && !xrt_sched_suspensions(scheduler) && !xrt_sched_frames_held(scheduler));
    }

    ReductionProbe untouched = {.caller=caller};
    XrtBatchWordReduce empty = {.requested=4, .initial=103,
        .lane=reduction_lane, .combine=reduction_combine, .context=&untouched};
    XrtExecutionFailure failure = {0};
    int64_t result = -1;
    CHECK(xrt_sched_reduce_word(scheduler, &empty, &result, &failure) == XRT_MANAGED_OK && result == 103);
    CHECK(!failure.kind && !atomic_load(&untouched.lanes) && !untouched.merge_count);

    int64_t bias = 3;
    atomic_uint combines = 0;
    CHECK(xrt_native_parallel_reduce_i64(-100, 384, 4, 13, reduction_item, (uintptr_t)&bias,
        reduction_add, (uintptr_t)&combines, 1) == 36301);
    CHECK(atomic_load(&combines) == 384);
    CHECK(xrt_native_parallel_reduce_i64(INT64_MAX, 0, 1, 81, reduction_item, (uintptr_t)&bias,
        reduction_add, (uintptr_t)&combines, 1) == 81);
    CHECK(atomic_load(&combines) == 384);
    bias = 0;
    CHECK(xrt_native_parallel_reduce_i64(INT64_MAX, 1, 4, 0, reduction_item, (uintptr_t)&bias,
        reduction_add, (uintptr_t)&combines, 1) == INT64_MAX);
    CHECK(atomic_load(&combines) == 385);
}

static void parallel_reduce_overflow(void *context) {
    (void)context;
    int64_t bias = 0;
    atomic_uint combines = 0;
    CHECK(xrt_native_parallel_reduce_i64(INT64_MAX, 2, 4, 0, reduction_item, (uintptr_t)&bias,
        reduction_add, (uintptr_t)&combines, 1) == 0);
    CHECK(false);
}

typedef struct MapIntoProbe {
    atomic_uint arrived;
    atomic_bool retained;
    const XrtArrayBacking *array;
    const unsigned char *expected_output;
    size_t original_length;
    bool rendezvous, retain_alias, fail;
} MapIntoProbe;

static void map_into_lane(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output) {
    MapIntoProbe *probe = context;
    CHECK(lane < 2);
    CHECK(probe->array && probe->array->length == probe->original_length);
    if (probe->expected_output) CHECK(output == probe->expected_output);
    bool retained = false;
    if (probe->retain_alias && atomic_compare_exchange_strong(&probe->retained, &retained, true))
        CHECK(xrt_managed_retain((XrtManagedHeader *)&probe->array->managed));
    atomic_fetch_add_explicit(&probe->arrived, 1, memory_order_release);
    if (probe->rendezvous) {
        const uint64_t started = xr_time_monotonic_ns();
        while (atomic_load_explicit(&probe->arrived, memory_order_acquire) < 2) {
            CHECK(xr_time_monotonic_ns() - started < UINT64_C(5000000000));
            xr_thread_yield();
        }
    }
    for (uint64_t i = begin; i < end; ++i) {
        const int64_t value = start + (int64_t)i;
        memcpy(output + (size_t)i * sizeof(value), &value, sizeof(value));
        /* One lane can claim both items before the other lane starts. */
        if (i == 0 && probe->fail) {
            batch_failure(421, 1);
            return;
        }
    }
}

static const XrtArrayBacking *map_into_slot(XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *owner = NULL;
    CHECK(xrt_managed_slot_borrow(frame, slot, &owner) == XRT_MANAGED_OK);
    return (const XrtArrayBacking *)owner;
}

static int64_t map_into_at(const XrtArrayBacking *array, size_t index) {
    int64_t value;
    CHECK(index < array->length);
    memcpy(&value, array->elements + index * sizeof(value), sizeof(value));
    return value;
}

static void test_map_into_unique(XrtManagedFrame *frame, const XrtBackingTypes *types,
    XrtBillingOwner *billing, const XrtPlace *binding, MapIntoProbe *probe) {
    XrtParallelMapRequest request = {40, 1024, 2, map_into_lane, probe};
    XrtExecutionFailure failure = {0};
    const XrtArrayBacking *original = probe->array;
    probe->expected_output = original->elements + original->length * sizeof(int64_t);
    probe->rendezvous = true;

    const size_t allocated = xrt_billing_owner_stats(billing).allocations;
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(!failure.kind && xrt_billing_owner_stats(billing).allocations == allocated);
    CHECK(atomic_load(&probe->arrived) == 256 && map_into_slot(frame, 0) == original);
    CHECK(original->length == 1024 && original->capacity == 1026 && !map_into_slot(frame, 1));
    for (size_t i = 0; i < original->length; ++i) CHECK(map_into_at(original, i) == 40 + (int64_t)i);
    probe->expected_output = NULL;
    probe->original_length = original->length;
    probe->rendezvous = false;
    probe->fail = true;
    request.start = 500;
    request.count = 2;
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&failure);
    CHECK(map_into_slot(frame, 0) == original && !map_into_slot(frame, 1));
    CHECK(original->length == 1024 && map_into_at(original, 0) == 40 && map_into_at(original, 1023) == 1063);

    request.count = 1024;
    /* There is space for the result but not for a full tail stage. A failed
     * overlapping write must not overwrite any still-live scalar. */
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED);
    xrt_execution_failure_drop(&failure);
    CHECK(map_into_slot(frame, 0) == original && !map_into_slot(frame, 1));
    CHECK(original->length == 1024 && map_into_at(original, 0) == 40 && map_into_at(original, 1023) == 1063);

    probe->fail = false;
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    CHECK(!failure.kind && map_into_slot(frame, 0) == original);
    CHECK(original->length == 1024 && map_into_at(original, 0) == 500 && map_into_at(original, 1023) == 1523);
}

static void test_map_into_shared(XrtManagedFrame *frame, const XrtBackingTypes *types,
    XrtBillingOwner *billing, const XrtPlace *binding, MapIntoProbe *probe) {
    XrtParallelMapRequest request = {90, 1024, 2, map_into_lane, probe};
    XrtExecutionFailure failure = {0};
    const XrtArrayBacking *original = probe->array;
    CHECK(xrt_place_copy_borrowed((XrtPlace){.frame=frame,.slot=2,.nulls=XRT_PLACE_NONNULL}, &original->managed) == XRT_MANAGED_OK);
    const unsigned arrived = atomic_load(&probe->arrived);
    xrt_billing_owner_fail_after(billing, 0);
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(billing, SIZE_MAX);
    CHECK(atomic_load(&probe->arrived) == arrived && map_into_slot(frame, 0) == original);
    CHECK(!failure.kind && !map_into_slot(frame, 1));

    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    const XrtArrayBacking *next = map_into_slot(frame, 0);
    CHECK(!failure.kind && next && next != original && map_into_slot(frame, 2) == original);
    CHECK(original->length == 1024 && map_into_at(original, 0) == 500 && map_into_at(original, 1023) == 1523);
    CHECK(next->length == 1024 && map_into_at(next, 0) == 90 && map_into_at(next, 1023) == 1113);
    CHECK(xrt_managed_slot_drop(frame, 2) == XRT_MANAGED_OK);

    probe->array = next;
    probe->original_length = next->length;
    request.count = 2048;
    const uintptr_t old_address = (uintptr_t)next;
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    next = map_into_slot(frame, 0);
    CHECK(!failure.kind && (uintptr_t)next != old_address && next->capacity >= 2048);
    CHECK(next->length == 2048 && map_into_at(next, 0) == 90 && map_into_at(next, 2047) == 2137);

    request.callback = invalid_map_lane;
    request.count = 0;
    CHECK(xrt_parallel_map_into_scalar(binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    CHECK(!failure.kind && map_into_slot(frame, 0) == next && !next->length && next->capacity >= 2048);
}

static void output_failure_lane(void *context, uint32_t lane, int64_t start,
    uint64_t begin, uint64_t end, unsigned char *output) {
    (void)context;
    CHECK(!lane && !start && !begin && end == 1 && output);
    XrtIoResult failure = {.failed=true, .domain=XRT_IO_ERRNO, .code=5};
    xrt_fatal_output(xrt_exec_current(), failure, XRT_OUTPUT_WRITE, 1);
}

static void parallel_map_output(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtValueRoot *values = xrt_value_root_current(1);
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_share(values) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_backings(values, &types) == XRT_MANAGED_OK);
    XrtExecutionFailure failure = {0};
    /* A failed producer must never publish an uninitialized array. */
    XrtManagedHeader *unpublished = NULL;
    CHECK(xrt_parallel_map_scalar(&unpublished,types,XRT_BACKING_ARRAY_I64,0,1,1,
        output_failure_lane,NULL,&failure) == XRT_MANAGED_OK);
    CHECK(false);
}

static void parallel_map_into(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    scheduler->cpu_limit = NULL;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtValueRoot *values = xrt_value_root_current(1);
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    CHECK(xrt_native_values_share(values) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_prepare(values, &billing) == XRT_MANAGED_OK);
    CHECK(xrt_native_values_backings(values, &types) == XRT_MANAGED_OK);
    BatchProbe warm = {.lanes=2};
    XrtExecutionFailure warm_failure = {0};
    CHECK(xrt_sched_batch(scheduler, 17, 2, batch_lanes, &warm, &warm_failure) == XRT_MANAGED_OK);
    CHECK(!warm_failure.kind && atomic_load(&warm.arrived) == 2);

    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 3, &frame) == XRT_MANAGED_OK);
    const int64_t initial[] = {77, -41};
    CHECK(SLOT_INTO(frame, 0, xrt_array_backing_i64_create(types, initial, 2, 1026, &slot_out)) == XRT_MANAGED_OK);
    const XrtPlace binding = {.frame=frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    MapIntoProbe probe = {.array=map_into_slot(frame, 0), .original_length=2};
    test_map_into_unique(frame, types, billing, &binding, &probe);
    test_map_into_shared(frame, types, billing, &binding, &probe);

    MapProbe native = {0};
    xrt_native_parallel_map_into_scalar(&binding, XRT_BACKING_ARRAY_I64, 5, 1, 1,
        (XrtNativeScalarMapper){.i64=map_range_index}, (uintptr_t)&native, 1);
    const XrtArrayBacking *before_alias = map_into_slot(frame, 0);
    CHECK(map_into_at(before_alias, 0) == 22);
    probe.array = before_alias;
    probe.original_length = 1;
    probe.retain_alias = true;
    const XrtParallelMapRequest request = {9, 1024, 2, map_into_lane, &probe};
    XrtExecutionFailure failure = {0};
    CHECK(xrt_parallel_map_into_scalar(&binding, types, XRT_BACKING_ARRAY_I64, &request, &failure) == XRT_MANAGED_OK);
    CHECK(!failure.kind && map_into_slot(frame, 0) != before_alias);
    CHECK(before_alias->length == 1 && map_into_at(before_alias, 0) == 22);
    xrt_managed_drop((XrtManagedHeader *)&before_alias->managed);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
}

static XrtTaskResult scalar(const int64_t *args,uint32_t count) {
    CHECK(count==1);
    ++runs;
    return (XrtTaskResult){.value=args[0]};
}
static XrtTaskResult error(const int64_t *args,uint32_t count) {
    CHECK(!count);
    (void)args;
    return (XrtTaskResult){.kind=XRT_TASK_ERROR,.value=456,.source_id=1};
}
static XrtTaskResult fail(const int64_t *args,uint32_t count) {
    CHECK(!count);
    (void)args;
    xrt_fatal_typed(xrt_exec_current(), 420, 1);
}
typedef struct Frame {
    XrtTaskHandle child;
} Frame;
static void release_frame(void *owned) {
    Frame *f=owned;
    xrt_native_task_release(f->child,1);
    xrt_native_task_frame_free(f);
    ++drops;
}
static XrtTaskStep resumed(void *frame,XrtTaskResult dep) {
    CHECK(((Frame *)frame)->child);
    if (xrt_native_task_result_status(dep,1)) return (XrtTaskStep){.failed=true};
    return (XrtTaskStep){.result={.value=dep.value+1}};
}
static XrtTaskStep chain(const int64_t *args,uint32_t count) {
    CHECK(count==1 && args[0]>=0);
    if (!args[0]) return (XrtTaskStep){.result={.value=17}};
    int64_t child_argument=args[0]-1;
    XrtTaskHandle child=xrt_native_task_spawn_step_status(chain,&child_argument,1,1,NULL,0);
    XrtTaskResult ignored={.value=99};
    bool ready = true;
    CHECK(xrt_native_task_probe(child,false,&ready,&ignored,1)==XRT_MANAGED_OK && !ready && ignored.value==99);
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(Frame), &storage) == XRT_MANAGED_OK);
    Frame *frame = storage;
    CHECK(!frame->child);
    frame->child=child;
    return (XrtTaskStep){.wait_for=child,.resume=resumed,.frame=frame,.drop_frame=release_frame};
}

static void basic(void *context) {
    (void)context;
    XrtScheduler *s=xrt_execution_tasks();
    CHECK(s && !xrt_sched_live(s) && !s->billing);
    int64_t arg=42;
    XrtTaskHandle first=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    CHECK(first && xrt_exec_current()->status==XRT_STATUS_OK);
    xrt_native_task_retain(first,1);
    arg=7;
    XrtTaskHandle second=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    arg=0;
    XrtTaskResult r={.value=-1};
    bool ready = true;
    CHECK(xrt_native_task_probe(first,false,&ready,&r,1)==XRT_MANAGED_OK && !ready && runs==0 && r.value==-1);
    CHECK(xrt_native_task_await(second,1).value==7 && runs==2);
    CHECK(xrt_native_task_probe(first,false,&ready,&r,1)==XRT_MANAGED_OK && ready && r.value==42);
    xrt_native_task_release(first,1);
    CHECK(xrt_native_task_await(first,1).value==42 && runs==2);
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    CHECK(xrt_sched_live(s)==0 && !xrt_sched_suspensions(s) && !xrt_sched_frames_held(s));
    XrtTaskHandle failed=xrt_native_task_spawn_status(error,NULL,0,1,NULL,0);
    for (unsigned i=0;i<2;++i) {
        r=xrt_native_task_await(failed,1);
        CHECK(r.kind==XRT_TASK_ERROR && r.value==456 && r.source_id==1);
    }
    xrt_native_task_release(failed,1);
    int64_t depth=4096;
    XrtTaskHandle root=xrt_native_task_spawn_step_status(chain,&depth,1,1,NULL,0);
    r=xrt_native_task_await(root,1);
    CHECK(r.kind==XRT_TASK_VALUE && r.value==depth+17 && drops==(unsigned)depth);
    CHECK(xrt_sched_suspensions(s)==(uint64_t)depth && !xrt_sched_frames_held(s));
    CHECK(xrt_native_task_await(root,1).value==depth+17 && xrt_sched_suspensions(s)==(uint64_t)depth);
    xrt_native_task_release(root,1);
    depth=5;
    CHECK(xrt_native_task_drive_step(chain(&depth,1),1).value==22);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
    /* A queued task keeps running when its last external owner goes away. */
    XrtTaskHandle detached=xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0);
    xrt_native_task_release(detached,1);
    CHECK(xrt_sched_live(s)==1 && runs==2);
}
/* Even an unobserved worker terminates at the panic site. */
static void unobserved_task(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_native_task_spawn_status(fail, NULL, 0, 1, NULL, 0));
    (void)xrt_sched_drain(s);
    CHECK(false);
}
static void detached_during_wait(void *context) {
    (void)context;
    XrtScheduler *s=xrt_execution_tasks();
    s->requested_workers=1;
    XrtTaskHandle detached=xrt_native_task_spawn_status(fail,NULL,0,1,NULL,0);
    CHECK(detached && xrt_sched_release(s,detached)==XRT_MANAGED_OK);
    XrtTaskHandle pending=NULL;
    CHECK(xrt_sched_promise(s,&pending)==XRT_MANAGED_OK);
    XrtTaskResult result={.value=73};
    CHECK(xrt_sched_await(s,pending,&result)==XRT_MANAGED_OK);
    CHECK(false);
}
static void panic_task(void *context) {
    (void)context;
    XrtScheduler *s=xrt_execution_tasks();
    XrtTaskHandle id=xrt_native_task_spawn_status(fail,NULL,0,1,NULL,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(s,id,&result)==XRT_MANAGED_OK);
    CHECK(false);
}
typedef struct SharedWait {
    XrtTaskHandle child;
    uint32_t visits;
} SharedWait;
static XrtTaskStep waiter(void *context,uint32_t worker_id,const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(count==0 && worker_id==7);
    SharedWait *shared=context;
    void *storage = NULL;
    CHECK(xrt_native_task_frame_allocate_checked(sizeof(Frame), &storage) == XRT_MANAGED_OK);
    Frame *f = storage;
    f->child=shared->child;
    xrt_native_task_retain(f->child,1);
    ++shared->visits;
    return (XrtTaskStep){.wait_for=f->child,.resume=resumed,.frame=f,.drop_frame=release_frame};
}
static void fanout(void *context) {
    (void)context;
    XrtScheduler *s=xrt_execution_tasks();
    SharedWait shared={0};
    XrtTaskHandle a=0,b=0;
    CHECK(xrt_sched_spawn(s,waiter,&shared,7,NULL,0,&a)==XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s,waiter,&shared,7,NULL,0,&b)==XRT_MANAGED_OK);
    int64_t value=28;
    shared.child=xrt_native_task_spawn_status(scalar,&value,1,1,NULL,0);
    CHECK(xrt_native_task_await(b,1).value==29);
    CHECK(xrt_native_task_await(a,1).value==29 && shared.visits==2);
    CHECK(xrt_sched_suspensions(s)==2 && !xrt_sched_frames_held(s));
    xrt_native_task_release(a,1);
    xrt_native_task_release(b,1);
    xrt_native_task_release(shared.child,1);
    CHECK(!xrt_sched_live(s));
}
static XrtTaskStep resolver(void *context,uint32_t worker_id,const int64_t *args,uint32_t count) {
    (void)worker_id;
    (void)args;
    CHECK(count==0);
    SharedWait *shared=context;
    XrtScheduler *s=xrt_execution_tasks();
    CHECK(shared->visits==2 && xrt_sched_suspensions(s)==2);
    CHECK(xrt_sched_resolve(s,shared->child,(XrtTaskResult){.value=30})==XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}
static XrtTaskStep observed_cancel(void *unused,XrtTaskResult dep) {
    (void)unused;
    CHECK(dep.kind==XRT_TASK_CANCELLED);
    return (XrtTaskStep){.result={.value=91}};
}
static XrtTaskStep wait_or_abandon(void *context,uint32_t worker_id,const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(count==0);
    XrtTaskHandle id=*(XrtTaskHandle *)context;
    if (worker_id==1) return (XrtTaskStep){.wait_for=id,.resume=observed_cancel};
    CHECK(xrt_sched_release(xrt_execution_tasks(),id)==XRT_MANAGED_OK);
    return (XrtTaskStep){0};
}
static void promise_fanout(void *context) {
    (void)context;
    SharedWait shared={0};
    XrtTaskHandle first=0,second=0,signal=0;
    XrtScheduler *s=xrt_execution_tasks();
    CHECK(xrt_sched_promise(s,&shared.child)==XRT_MANAGED_OK && !s->first);
    CHECK(xrt_sched_spawn(s,waiter,&shared,7,NULL,0,&first)==XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s,waiter,&shared,7,NULL,0,&second)==XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s,resolver,&shared,9,NULL,0,&signal)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(second,1).value==31 && xrt_native_task_await(first,1).value==31);
    CHECK(xrt_native_task_await(shared.child,1).value==30);
    xrt_native_task_release(shared.child,1);
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    xrt_native_task_release(signal,1);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
    /* Reuse charges the same budget as a fresh event. A released handle is
     * dead even when a new record occupies the same allocation. */
    XrtBillingStats idle = xrt_billing_owner_stats(s->billing);
    XrtTaskHandle next = 0;
    xrt_billing_owner_fail_after(s->billing,0);
    CHECK(xrt_sched_promise(s,&next)==XRT_MANAGED_OOM && !next && !xrt_sched_live(s));
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(xrt_sched_promise(s,&next)==XRT_MANAGED_OK && next);
    CHECK(xrt_sched_resolve(s,next,(XrtTaskResult){.value=42})==XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(next,1).value==42);
    xrt_native_task_release(next,1);
    XrtBillingStats after = xrt_billing_owner_stats(s->billing);
    /* An event takes its record and its cold block; the block may come from
     * a processor's cache, which charges no new allocation. */
    CHECK(after.blocks==idle.blocks && after.bytes==idle.bytes);
    CHECK(after.allocations==idle.allocations+1 || after.allocations==idle.allocations+2);
    XrtTaskHandle abandoned=0;
    CHECK(xrt_sched_promise(s,&abandoned)==XRT_MANAGED_OK);
    first=second=0;
    CHECK(xrt_sched_spawn(s,wait_or_abandon,&abandoned,1,NULL,0,&first)==XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(s,wait_or_abandon,&abandoned,2,NULL,0,&second)==XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(first,1).value==91);
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    CHECK(!xrt_sched_live(s));
}
static XrtTaskResult cancelled(const int64_t *args,uint32_t count) {
    (void)args;
    CHECK(!count);
    return (XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=1};
}
static void cancel_task(void *context) {
    (void)context;
    XrtTaskHandle id=xrt_native_task_spawn_status(cancelled,NULL,0,1,NULL,0);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(xrt_execution_tasks(),id,&result)==XRT_MANAGED_OK);
    CHECK(result.kind==XRT_TASK_CANCELLED && result.source_id==1);
    (void)xrt_native_task_await(id,1);
    CHECK(xrt_exec_current()->status==XRT_STATUS_CANCEL);
}
#include "sched_task_array_cases.h"
static XrtTaskResult complete_string(const int64_t *args, uint32_t count) {
    (void)args; CHECK(!count);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_frame_enter(root, 1, &frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("done", 4, 1));
    CHECK(xrt_managed_slot_take(frame, 0, &owned) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    return (XrtTaskResult){.kind=XRT_TASK_STRING, .string=owned};
}
static void array_result_promise(void *context) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = context ? 2 : 1;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root, 3, &frame) == XRT_MANAGED_OK);
    int64_t input[] = {17, 31};
    slot_keep(frame, 0, xrt_native_array_create(&(XrtArrayInput){XRT_BACKING_ARRAY_I64, input, 2}, 1));
    XrtTaskResult result = {.kind=XRT_TASK_ARRAY_I64};
    CHECK(xrt_managed_slot_take(frame, 0, &result.managed) == XRT_MANAGED_OK);
    XrtTaskHandle promise = 0;
    CHECK(xrt_sched_promise(scheduler, &promise) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(scheduler, promise, result) == XRT_MANAGED_OK);
    xrt_managed_drop(result.managed);
    XrtTaskResult observed = xrt_native_task_await(promise, 1);
    slot_keep(frame, 1, xrt_native_task_copy_managed(observed, XRT_TASK_ARRAY_I64, 1));
    bool ready = false;
    CHECK(xrt_native_task_probe(promise, false, &ready, &observed, 1) == XRT_MANAGED_OK && ready);
    slot_keep(frame, 2, xrt_native_task_copy_managed(observed, XRT_TASK_ARRAY_I64, 1));
    xrt_native_task_release(promise, 1);
    CHECK(xr_signed_rc_read(&observed.managed->references) == -2);
    CHECK(xrt_managed_frame_leave(root, frame) == XRT_MANAGED_OK);
    CHECK(!xrt_sched_live(scheduler));
}
static XrtTaskResult all_publication_value(const int64_t *arguments, uint32_t count) {
    CHECK(count == 1);
    return (XrtTaskResult){.value=arguments[0]};
}
static void all_result_publication(void *context) {
    (void)context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    scheduler->requested_workers = 2;
    CHECK(xrt_sched_init(scheduler) == XRT_MANAGED_OK);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    int64_t input[] = {17,31};
    XrtTaskHandle tasks[] = {xrt_native_task_spawn_scalar_status(all_publication_value,input,1,1,NULL,0),
        xrt_native_task_spawn_scalar_status(all_publication_value,input+1,1,1,NULL,0)};
    slot_keep(frame,0,make_task_array(XRT_VALUE_ARRAY_TASK_I64,tasks,2));
    XrtManagedHeader *inputs = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&inputs) == XRT_MANAGED_OK);
    XrtTaskHandle all = 0;
    CHECK(xrt_native_task_all_i64_checked(inputs,1,&all) == XRT_MANAGED_OK);
    XrtTaskResult result = xrt_native_task_await(all,1);
    CHECK(result.kind == XRT_TASK_ARRAY_I64 && xr_signed_rc_read(&result.managed->references) == -1);
    xrt_native_task_release(all,1);
    for (size_t i = 0; i < 2; ++i) xrt_native_task_release(tasks[i],1);
    /* The last input's runner resolves the group before its own run ends:
     * the records retire once every runner has settled. */
    CHECK(xrt_sched_drain(scheduler) == XRT_MANAGED_OK);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK && !xrt_sched_live(scheduler));
}
static void string_task_array_owners(void *context) {
    (void)context;
    XrtManagedRoot *root = xrt_native_managed_root(1);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,3,&frame) == XRT_MANAGED_OK);
    XrtTaskHandle id = xrt_native_task_spawn_status(complete_string,NULL,0,1,NULL,0);
    XrtTaskHandle ids[] = {id,id};
    slot_keep(frame,0,make_task_array(XRT_VALUE_ARRAY_TASK_STRING,ids,2));
    slot_keep(frame,1,make_task_array(XRT_VALUE_ARRAY_TASK_I64,NULL,0));
    slot_keep(frame,2,make_task_array(XRT_VALUE_ARRAY_TASK_UNIT,NULL,0));
    const XrtValueKind kinds[] = {XRT_VALUE_ARRAY_TASK_STRING, XRT_VALUE_ARRAY_TASK_I64, XRT_VALUE_ARRAY_TASK_UNIT};
    XrtManagedHeader *rows[3] = {0};
    for (size_t i = 0; i < 3; ++i) {
        CHECK(xrt_managed_slot_borrow(frame,i,&rows[i]) == XRT_MANAGED_OK);
        for (size_t j = 0; j < 3; ++j) CHECK(xrt_task_array_matches(rows[i],kinds[j]) == (i == j));
    }
    xrt_native_task_release(id,1);
    XrtTaskHandle first = read_task_array(rows[0],0), second = read_task_array(rows[0],1);
    CHECK(first == second && first == id);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    XrtTaskResult a = xrt_native_task_await(first,1), b = xrt_native_task_await(second,1);
    CHECK(a.kind == XRT_TASK_STRING && b.kind == XRT_TASK_STRING && a.string && a.string == b.string);
    CHECK(xrt_managed_retain(a.string));
    xrt_native_task_release(first,1);
    xrt_native_task_release(second,1);
    /* One owner remains. A result is published, and a published count is
     * negative. */
    CHECK(xrt_sched_live(xrt_execution_tasks()) == 0 && xr_signed_rc_read(&a.string->references) == -1);
    xrt_managed_drop(a.string);
}
typedef struct StringObserver {
    XrtTaskHandle *producer;
    XrtManagedHeader *copy;
} StringObserver;
static void observer_frame_drop(void *borrowed) { (void)borrowed; }
static XrtTaskStep observe_string(void *frame, XrtTaskResult ready) {
    StringObserver *observer = frame;
    CHECK(!observer->copy && ready.kind == XRT_TASK_STRING && xrt_managed_retain(ready.string));
    observer->copy = ready.string;
    return (XrtTaskStep){0};
}
static XrtTaskStep wait_for_string(void *context, uint32_t worker, const int64_t *args, uint32_t count) {
    (void)worker; (void)args; CHECK(!count);
    StringObserver *observer = context;
    return (XrtTaskStep){.wait_for=*observer->producer, .frame=observer,
        .resume=observe_string, .drop_frame=observer_frame_drop};
}
static void string_observations(void *context) {
    (void)context;
    XrtTaskHandle task = 0, a = 0, b = 0;
    StringObserver first_waiter = {.producer=&task}, second_waiter = {.producer=&task};
    XrtScheduler *scheduler = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(scheduler, wait_for_string, &first_waiter, 0, NULL, 0, &a) == XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn(scheduler, wait_for_string, &second_waiter, 0, NULL, 0, &b) == XRT_MANAGED_OK);
    task = xrt_native_task_spawn_status(complete_string, NULL, 0, 1,NULL,0);
    XrtTaskResult first = xrt_native_task_await(task, 1), second = {0};
    CHECK(first.kind == XRT_TASK_STRING && first.string && xrt_managed_retain(first.string));
    bool ready = false;
    CHECK(xrt_native_task_probe(task, false, &ready, &second, 1) == XRT_MANAGED_OK && ready &&
        second.kind == XRT_TASK_STRING);
    CHECK(second.string == first.string);
    CHECK(xrt_native_task_await(a, 1).kind == XRT_TASK_VALUE);
    CHECK(xrt_native_task_await(b, 1).kind == XRT_TASK_VALUE);
    xrt_native_task_release(a, 1);
    xrt_native_task_release(b, 1);
    xrt_native_task_release(task, 1);
    CHECK(first_waiter.copy == first.string && second_waiter.copy == first.string);
    CHECK(atomic_load_explicit(&first.string->references, memory_order_relaxed) == -3);
    xrt_managed_drop(first_waiter.copy);
    xrt_managed_drop(second_waiter.copy);
    CHECK(atomic_load_explicit(&first.string->references, memory_order_relaxed) == -1);
    xrt_managed_drop(first.string);
}


static XrtTaskResult fail_with_message(const int64_t *args, uint32_t count) {
    XrtTaskResult text = complete_string(args, count);
    xrt_fatal_message_take(xrt_exec_current(), &text.string, 445, 1);
}
static void observe_failure(void *context) {
    XrtManagedHeader **saved = context;
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtTaskHandle task = xrt_native_task_spawn_status(saved ? error : fail_with_message, NULL, 0, 1,NULL,0);
    XrtTaskResult outcome = {0};
    bool ready = true;
    CHECK(xrt_sched_poll(scheduler, task, &ready, &outcome) == XRT_MANAGED_OK && !ready);
    CHECK(xrt_sched_await(scheduler, task, &outcome) == XRT_MANAGED_OK && outcome.kind == XRT_TASK_ERROR && saved);
    CHECK(xrt_failure_snapshot(scheduler->values, outcome, &saved[0]) == XRT_MANAGED_OK);
    CHECK(xrt_sched_poll(scheduler, task, &ready, &outcome) == XRT_MANAGED_OK && ready);
    CHECK(xrt_failure_snapshot(scheduler->values, outcome, &saved[1]) == XRT_MANAGED_OK);
    xrt_native_task_release(task, 1);
}
static void inspect_failure_after_shutdown(XrtManagedHeader **saved) {
    const XrtTaskResult *first = xrt_task_failure_snapshot_borrow(saved[0]);
    const XrtTaskResult *second = xrt_task_failure_snapshot_borrow(saved[1]);
    CHECK(first && second && first != second && first->kind == XRT_TASK_ERROR && second->kind == XRT_TASK_ERROR);
    CHECK(first->value == 456 && first->source_id == 1);
    xrt_managed_drop(saved[0]);
    CHECK(second->value == 456 && second->source_id == 1);
    xrt_managed_drop(saved[1]);
}
static void detached_failure(void *context) {
    const char *mode=context;
    if (strcmp(mode,"array")==0) { task_array_unobserved(); return; }
    XrtTaskHandle id=xrt_native_task_spawn_status(strcmp(mode,"warn")==0 ? error : fail,NULL,0,1,NULL,0);
    if (strcmp(mode,"retained")!=0) xrt_native_task_release(id,1);
}

typedef struct OwnedArgument {
    unsigned started, released;
    bool panic;
} OwnedArgument;

static void drop_argument(void *context) {
    OwnedArgument *argument=context;
    CHECK(argument->released++==0);
}
static XrtTaskStep start_argument(void *context) {
    OwnedArgument *argument=context;
    CHECK(!argument->released && argument->started++==0);
    if (argument->panic) xrt_fatal_typed(xrt_exec_current(), 420, 1);
    return (XrtTaskStep){.result={.value=27}};
}
/* Each status entry must return the handle written by its own submission. */
static void spawn_status_handles(void *context) {
    (void)context;
    OwnedArgument worker={0},main_argument={0};
    XrtTaskHandle leaf=xrt_native_task_spawn_status(error,NULL,0,1,NULL,0);
    CHECK(leaf && xrt_exec_current()->status==XRT_STATUS_OK);
    XrtTaskHandle owned=xrt_native_task_spawn_owned_status(start_argument,&worker,drop_argument,1,NULL,0);
    CHECK(owned && owned!=leaf && xrt_exec_current()->status==XRT_STATUS_OK);
    XrtTaskHandle main_task=xrt_native_task_spawn_main_owned_status(start_argument,&main_argument,
        drop_argument,1,NULL,0);
    CHECK(main_task && main_task!=leaf && main_task!=owned && xrt_exec_current()->status==XRT_STATUS_OK);
    CHECK(xrt_native_task_await(leaf,1).kind==XRT_TASK_ERROR);
    CHECK(xrt_native_task_await(owned,1).value==27);
    CHECK(xrt_native_task_await(main_task,1).value==27);
    xrt_native_task_release(leaf,1);
    xrt_native_task_release(owned,1);
    xrt_native_task_release(main_task,1);
    CHECK(worker.started==1 && worker.released==1 && main_argument.started==1 && main_argument.released==1);
    /* A runner lets go of its task a moment after the waiter sees it done. */
    CHECK(sched_settles(xrt_execution_tasks()) && !xrt_sched_live(xrt_execution_tasks()));
}
static void submit_argument(void *context) {
    OwnedArgument *argument=context;
    XrtTaskHandle task=xrt_native_task_spawn_owned_status(start_argument,argument,drop_argument,1,NULL,0);
    CHECK(task && !argument->started && !argument->released);
    XrtTaskResult result={0};
    CHECK(xrt_sched_await(xrt_execution_tasks(),task,&result)==XRT_MANAGED_OK);
    CHECK(result.kind==XRT_TASK_VALUE && result.value==27);
    CHECK(argument->started==1 && argument->released==1);
    xrt_native_task_release(task,1);
}
static void discard_queue(void *context) {
    XrtScheduler queue={.values=xrt_execution_tasks()->values};
    CHECK(xrt_sched_init(&queue)==XRT_MANAGED_OK);
    XrtTaskHandle task=0;
    CHECK(xrt_sched_spawn_owned(&queue,start_argument,context,drop_argument,0,1,NULL,0,NULL,&task)==XRT_MANAGED_OK);
    xrt_sched_dispose(&queue);
}

#include "sched_scalar_worker_cases.h"
#include "sched_blocking_cases.h"
#include "sched_atomic_worker_cases.h"
#include "sched_task_call_cases.h"
#include "sched_task_scope_cases.h"
#include "sched_yield_cases.h"

typedef struct RootDeadlockProbe {
    XrtTaskPark park;
    bool revoked, dropped;
    bool cleanup;
} RootDeadlockProbe;

static bool deadlocked_root_revoke(void *context) {
    RootDeadlockProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(s->root_adopted && !probe->revoked && !probe->dropped);
    probe->revoked = true;
    xrt_sched_unpark(s, probe->park);
    fputs("revoked", stdout);
    CHECK(fflush(stdout) == 0);
    return true;
}

static XrtTaskStep deadlocked_root_resume(void *context, XrtTaskResult dependency) {
    (void)context;
    (void)dependency;
    CHECK(0);
    return (XrtTaskStep){0};
}

static void deadlocked_root_drop(void *context) {
    RootDeadlockProbe *probe = context;
    CHECK(probe->revoked && !probe->dropped && !xrt_execution_tasks()->root_adopted);
    probe->dropped = true;
    xrt_sched_unpark(xrt_execution_tasks(), probe->park);
}

static void deadlocked_root(void *context) {
    RootDeadlockProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    if (probe->cleanup) {
        XrtExec *exec = xrt_exec_current();
        CHECK(xrt_fail_cancel(exec, 1) == XRT_STATUS_CANCEL);
        CHECK(xrt_unwind_begin(exec) && exec->unwinding);
    }
    CHECK(xrt_sched_park(s, deadlocked_root_revoke, probe, &probe->park) == XRT_MANAGED_OK);
    xrt_native_task_root_unpin();
    XrtTaskStep step = {.wait_for=XRT_TASK_PARKED,.resume=deadlocked_root_resume,.frame=probe,
        .drop_frame=deadlocked_root_drop,.wait_source=1};
    (void)xrt_native_task_drive_step(step, 1);
    CHECK(false);
}

static void deny_alloc(void *context) {
    (void)context;
    int64_t arg=0;
    /* The status form leaves a failed spawn's status for its caller. */
    CHECK(!xrt_native_task_spawn_status(scalar,&arg,1,1,NULL,0));
    XrtExec *exec = xrt_exec_current();
    CHECK(exec->status != XRT_STATUS_OK);
}
/* A group (first or all) observes its pending inputs through watch nodes on
 * the inputs themselves; none remain once every group has settled. */
static bool watched(XrtScheduler *s) {
    for (XrtTaskSlab *slab=atomic_load(&s->slabs); slab; slab=slab->next)
        for (uint32_t at=0; at<XRT_TASK_SLAB_RECORDS; ++at) {
            XrtTask *t=xrt_task_slab_record(slab,at);
            if (atomic_load(&t->state)!=TASK_FREE && t->watches) return true;
        }
    return false;
}
#include "sched_task_first_cases.h"
#include "sched_task_all_cases.h"

typedef struct MainTaskProbe {
    uint64_t owner;
    XrtTaskHandle ordinary;
    _Atomic(unsigned) visits;
} MainTaskProbe;

static XrtTaskStep main_probe_background(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainTaskProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main() && xr_thread_current_id() != probe->owner);
    /* This task runs beside the main domain, so it waits for the main task
     * to be the one that suspends. */
    const uint64_t start = xr_time_monotonic_ns();
    while (!xrt_sched_suspensions(xrt_execution_tasks())) {
        CHECK(xr_time_monotonic_ns() - start < blocking_probe_deadline_ns);
        xr_thread_sleep_ms(1);
    }
    CHECK(atomic_load(&probe->visits) == 1);
    atomic_fetch_add(&probe->visits, 1u);
    return (XrtTaskStep){.result.value=41};
}

static void keep_main_probe(void *unused) { (void)unused; }

typedef struct OrdinaryDriveProbe {
    XrtSleepWait sleep;
    uint64_t entry, started, resumed;
    XrtManagedRoot *root;
} OrdinaryDriveProbe;

static XrtTaskStep ordinary_drive_resume(void *context, XrtTaskResult result) {
    OrdinaryDriveProbe *probe = context;
    probe->resumed = xr_thread_current_id();
    /* The timer may fire on the entry thread, which then runs the task it
     * woke while the root waits; the step is still an ordinary one. */
    CHECK(probe->resumed && !xrt_native_task_is_main());
    /* Each ordinary step names its own frame root; the entry keeps its own. */
    CHECK(result.kind == XRT_TASK_VALUE && xrt_native_managed_root(1) != probe->root);
    xrt_native_sleep_finish(&probe->sleep,1);
    CHECK(!atomic_load(&scalar_returned));
    atomic_store(&scalar_continue,true);
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep ordinary_drive_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    OrdinaryDriveProbe *probe = context;
    probe->started = xr_thread_current_id();
    CHECK(!count && probe->started != probe->entry && !xrt_native_task_is_main());
    CHECK(xrt_native_managed_root(1) != probe->root);
    int64_t expected = 17;
    CHECK(scalar_observe_start(&expected,1).value == expected);
    xrt_native_sleep_begin(2,&probe->sleep,1);
    return (XrtTaskStep){.wait_for=probe->sleep.ready,.resume=ordinary_drive_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static void ordinary_worker_resume(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    OrdinaryDriveProbe probe = {.entry=xr_thread_current_id(),.root=xrt_native_managed_root(1)};
    XrtManagedFrame *entry = NULL;
    CHECK(xrt_managed_frame_enter(probe.root,1,&entry) == XRT_MANAGED_OK);
    slot_keep(entry, 0, xrt_native_string_create("entry",5,1));
    XrtManagedHeader *owned = NULL;
    CHECK(xrt_managed_slot_borrow(entry,0,&owned) == XRT_MANAGED_OK && owned);
    atomic_store(&scalar_started,false);
    atomic_store(&scalar_continue,false);
    atomic_store(&scalar_returned,false);
    int64_t expected = 17;
    XrtTaskHandle scalar = xrt_native_task_spawn_scalar_status(scalar_hold,&expected,1,1,NULL,0);
    XrtTaskHandle id = 0;
    CHECK(xrt_sched_spawn(s,ordinary_drive_start,&probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(id,1).value == 42 && xrt_sched_suspensions(s) == 1);
    CHECK(probe.started && probe.resumed && xr_thread_current_id() == probe.entry && xrt_native_task_is_main());
    CHECK(xrt_managed_frame_boundary(probe.root) == entry);
    XrtManagedHeader *kept = NULL;
    CHECK(xrt_managed_slot_borrow(entry,0,&kept) == XRT_MANAGED_OK && kept == owned);
    CHECK(xrt_native_task_await(scalar,1).value == expected && atomic_load(&scalar_returned));
    xrt_native_task_release(scalar,1);
    xrt_native_task_release(id,1);
    /* A worker resolves its waiter before its own run ends. */
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
    CHECK(xrt_managed_frame_leave(probe.root,entry) == XRT_MANAGED_OK);
}

typedef struct IdleMonitorProbe {
    XrtSleepWait sleep;
    XrtNativeWait parked;
    int64_t ms;
    _Atomic(bool) sleeping;
} IdleMonitorProbe;

typedef struct IdleMonitorObserver {
    XrtScheduler *scheduler;
    IdleMonitorProbe *probe;
    XrtTaskHandle task;
    uint64_t window;
} IdleMonitorObserver;

static XrtTaskStep idle_monitor_resume(void *context, XrtTaskResult result) {
    IdleMonitorProbe *probe = context;
    CHECK(result.kind == XRT_TASK_VALUE);
    xrt_native_sleep_finish(&probe->sleep,1);
    return (XrtTaskStep){.result.value=1};
}

static XrtTaskStep idle_monitor_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args; (void)count;
    IdleMonitorProbe *probe = context;
    xrt_native_sleep_begin(probe->ms,&probe->sleep,1);
    atomic_store_explicit(&probe->sleeping, true, memory_order_release);
    return (XrtTaskStep){.wait_for=probe->sleep.ready,.resume=idle_monitor_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

static XrtTaskStep idle_monitor_cancelled(void *context, XrtTaskResult result) {
    (void)context;
    CHECK(result.kind == XRT_TASK_CANCELLED && result.source_id == 1);
    return (XrtTaskStep){.result=result};
}

static void idle_monitor_drop(void *context) {
    IdleMonitorProbe *probe = context;
    CHECK(probe->parked.request && probe->parked.ready == XRT_TASK_PARKED);
    xrt_native_wait_drop(&probe->parked);
}

static XrtTaskStep idle_monitor_park_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    CHECK(!count);
    IdleMonitorProbe *probe = context;
    xrt_time_sleep(&probe->parked, probe->ms, 1);
    CHECK(probe->parked.ready == XRT_TASK_PARKED);
    atomic_store_explicit(&probe->sleeping, true, memory_order_release);
    return (XrtTaskStep){.wait_for=probe->parked.ready,.resume=idle_monitor_cancelled,
        .frame=probe,.drop_frame=idle_monitor_drop};
}

static void *idle_monitor_observe(void *context) {
    IdleMonitorObserver *observer = context;
    uint64_t first, last;
    while (!atomic_load_explicit(&observer->probe->sleeping, memory_order_acquire) ||
            !xrt_sched_monitor_parked_rounds(observer->scheduler, &first)) xr_thread_sleep_ms(1);
    CHECK(first && xrt_sched_timer_pending(observer->scheduler));
    xr_thread_sleep_ms(200);
    CHECK(xrt_sched_monitor_parked_rounds(observer->scheduler, &last));
    observer->window = last - first;
    CHECK(xrt_sched_timer_pending(observer->scheduler));
    CHECK(xrt_sched_cancel(observer->scheduler,observer->task,1) == XRT_MANAGED_OK);
    return NULL;
}

/* With both runners idle and a real timer pending, count rounds only after
 * the monitor reaches its untimed wait. The timer outlasts the test watchdog,
 * so only the observer's cancellation can make the task runnable. */
static void idle_monitor_parks(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    IdleMonitorProbe probe = {.ms=60000};
    atomic_init(&probe.sleeping, false);
    XrtTaskHandle id = 0;
    CHECK(xrt_sched_spawn(s,idle_monitor_park_start,&probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    IdleMonitorObserver observer = {.scheduler=s, .probe=&probe, .task=id};
    xr_thread_t thread;
    CHECK(xr_thread_create(&thread, idle_monitor_observe, &observer));
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,id,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED && result.source_id == 1);
    CHECK(xr_thread_join(thread, NULL) == 0);
    if (observer.window > 2u)
        fprintf(stderr, "monitor took %llu rounds in the quiet window, %llu in all\n",
            (unsigned long long)observer.window, (unsigned long long)xrt_sched_monitor_rounds(s));
    CHECK(observer.window <= 2u);
    xrt_native_task_release(id,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(!probe.sleep.operation && !probe.sleep.ready && !xrt_sched_timer_pending(s));
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}

/* A short step: a few hundred multiply-adds, far below the long-step
 * threshold, that never enters a blocking call. */
static XrtTaskStep short_step(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)context; (void)role;
    CHECK(count == 1);
    uint64_t value = (uint64_t)args[0];
    for (unsigned i = 0; i < 256u; ++i) value = value * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
    return (XrtTaskStep){.result.value=(int64_t)(value >> 1)};
}

#define SHORT_STEPS 4096u

static void short_steps_run(XrtScheduler *s) {
    static XrtTaskHandle tasks[SHORT_STEPS];
    for (unsigned i = 0; i < SHORT_STEPS; ++i) {
        int64_t seed = (int64_t)i + 1;
        tasks[i] = 0;
        CHECK(xrt_sched_spawn(s,short_step,NULL,0,&seed,1,&tasks[i]) == XRT_MANAGED_OK);
    }
    for (unsigned i = 0; i < SHORT_STEPS; ++i) {
        uint64_t value = (uint64_t)i + 1;
        for (unsigned k = 0; k < 256u; ++k) value = value * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        CHECK(xrt_native_task_await(tasks[i],1).value == (int64_t)(value >> 1));
        xrt_native_task_release(tasks[i],1);
    }
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
}

/* One runner: the entry thread runs every task, so the execution starts
 * no thread at all, not even the monitor. */
static void single_runner_threads(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    short_steps_run(s);
    IdleMonitorProbe probe = {.ms=150};
    atomic_init(&probe.sleeping, false);
    XrtTaskHandle id = 0;
    CHECK(xrt_sched_spawn(s,idle_monitor_start,&probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(id,1).value == 1);
    xrt_native_task_release(id,1);
    CHECK(!xrt_sched_threads(s) && !xrt_sched_monitor_rounds(s));
}

/* Four runners and thousands of short steps, none of which blocks: the
 * execution starts no spare. Each processor that circulates gets at most one
 * thread, the entry's included when it lends its processor while it waits,
 * and the monitor is one more. A step that a loaded host preempts for
 * longer than the long-step threshold looks long, so an overflow processor
 * may circulate as well; it brings at most its own thread. */
static void short_steps_no_spares(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 4;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    for (unsigned round = 0; round < 4u; ++round) short_steps_run(s);
    XrtSchedLongStats stats = xrt_sched_long_stats(s);
    CHECK(xrt_sched_threads(s) <= 4u + stats.overflow_peak + 1u);
}

static uint64_t long_now(void);
static _Atomic(unsigned) quota_limit;

static XrOsCpuLimit quota_reader(void) {
    return (XrOsCpuLimit){.available=4u, .limit=atomic_load_explicit(&quota_limit, memory_order_relaxed)};
}

/* Short steps spawned before the limit changes and awaited after. */
static void quota_steps_across(XrtScheduler *s, unsigned limit) {
    static XrtTaskHandle tasks[SHORT_STEPS];
    for (unsigned i = 0; i < SHORT_STEPS; ++i) {
        int64_t seed = (int64_t)i + 1;
        tasks[i] = 0;
        CHECK(xrt_sched_spawn(s,short_step,NULL,0,&seed,1,&tasks[i]) == XRT_MANAGED_OK);
    }
    xrt_sched_follow_cpu_limit(s, (XrOsCpuLimit){.available=4u, .limit=limit});
    for (unsigned i = 0; i < SHORT_STEPS; ++i) {
        uint64_t value = (uint64_t)i + 1;
        for (unsigned k = 0; k < 256u; ++k) value = value * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        CHECK(xrt_native_task_await(tasks[i],1).value == (int64_t)(value >> 1));
        xrt_native_task_release(tasks[i],1);
    }
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
}

/* Runs short steps until the base processors circulating reach the quota
 * and the quota is the one wanted, or two seconds pass. Workers withhold
 * what is owed at their next turn, and the monitor reads the limit only
 * while something runs. */
static XrtSchedProcStats quota_settle(XrtScheduler *s, unsigned quota, uint64_t within_ns) {
    XrtSchedProcStats stats = xrt_sched_proc_stats(s);
    for (uint64_t deadline = long_now() + within_ns;
            (stats.quota != quota || stats.circulating != quota) && long_now() < deadline;
            stats = xrt_sched_proc_stats(s))
        short_steps_run(s);
    return stats;
}

/* A count that follows the CPU limit. The core makes a base processor for
 * each available CPU and circulates as many as the limit allows. A raise
 * returns withheld processors at once; a cut withdraws free ones at once
 * and the rest at their holders' next turn, with their queues shared, so
 * work spawned before a change completes after it. The monitor reads the
 * limit again on its own within a second or so. */
static void cpu_limit_follows(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    atomic_store_explicit(&quota_limit, 2u, memory_order_relaxed);
    s->requested_workers = 2;
    s->worker_capacity = 4;
    s->cpu_limit = quota_reader;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    XrtSchedProcStats stats = xrt_sched_proc_stats(s);
    CHECK(stats.capacity == 4u && stats.quota == 2u && stats.circulating == 2u);
    xrt_sched_follow_cpu_limit(s, (XrOsCpuLimit){.available=4u, .limit=4u});
    stats = xrt_sched_proc_stats(s);
    CHECK(stats.quota == 4u && stats.circulating == 4u);
    short_steps_run(s);
    /* Workers that ran the steps sleep holding their processors. */
    xrt_sched_follow_cpu_limit(s, (XrOsCpuLimit){.available=4u, .limit=2u});
    CHECK(xrt_sched_proc_stats(s).quota == 2u);
    stats = quota_settle(s, 2u, UINT64_C(2000000000));
    CHECK(stats.quota == 2u && stats.circulating == 2u);
    /* A limit above the capacity, or below two, stays within the bounds. */
    xrt_sched_follow_cpu_limit(s, (XrOsCpuLimit){.available=8u, .limit=8u});
    CHECK(xrt_sched_proc_stats(s).quota == 4u);
    xrt_sched_follow_cpu_limit(s, (XrOsCpuLimit){.available=4u, .limit=1u});
    CHECK(xrt_sched_proc_stats(s).quota == 2u);
    for (unsigned round = 0; round < 8u; ++round) quota_steps_across(s, round % 2u ? 2u : 4u);
    stats = quota_settle(s, 2u, UINT64_C(2000000000));
    CHECK(stats.quota == 2u && stats.circulating == 2u);
    /* The monitor follows the reader by itself. */
    atomic_store_explicit(&quota_limit, 3u, memory_order_relaxed);
    stats = quota_settle(s, 3u, UINT64_C(5000000000));
    CHECK(stats.quota == 3u && stats.circulating == 3u);
    atomic_store_explicit(&quota_limit, 2u, memory_order_relaxed);
    stats = quota_settle(s, 2u, UINT64_C(5000000000));
    CHECK(stats.quota == 2u && stats.circulating == 2u);
    XrtSchedLongStats overflow = xrt_sched_long_stats(s);
    CHECK(xrt_sched_threads(s) <= 4u + overflow.overflow_peak + 1u);
}

/* One processor never follows a limit: the core stays single. */
static void cpu_limit_single(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    s->worker_capacity = 4;
    s->cpu_limit = quota_reader;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    xrt_sched_follow_cpu_limit(s, (XrOsCpuLimit){.available=4u, .limit=4u});
    XrtSchedProcStats stats = xrt_sched_proc_stats(s);
    CHECK(stats.capacity == 1u && stats.quota == 1u && stats.circulating == 1u);
    short_steps_run(s);
    CHECK(!xrt_sched_threads(s));
}

typedef struct LongProbe {
    _Atomic(bool) flag;
    _Atomic(uint64_t) set_at;
    _Atomic(unsigned) started;
    /* The computation that starts this many spawns the setter behind it. */
    unsigned setter_after;
    XrtTaskHandle setter;
    uint64_t compute_ns;
    /* Past compute_ns, keep computing until the monitor has counted a long
     * step, for at most LONG_COUNT_NS: a loaded host may keep the monitor
     * from sampling within any fixed span. */
    bool until_counted;
} LongProbe;

#define LONG_COUNT_NS UINT64_C(2000000000)

static uint64_t long_now(void) {
    return xr_time_monotonic_ns();
}

static XrtTaskStep long_set(void *context, uint32_t role, const int64_t *args, uint32_t count);

/* Runs without yielding until the flag is set, or for compute_ns. */
static XrtTaskStep long_compute(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args; (void)count;
    LongProbe *probe = context;
    if (atomic_fetch_add_explicit(&probe->started, 1u, memory_order_acq_rel) + 1u == probe->setter_after)
        CHECK(xrt_sched_spawn(xrt_execution_tasks(),long_set,probe,0,NULL,0,&probe->setter) == XRT_MANAGED_OK);
    uint64_t start = long_now(), polled = 0;
    while (!atomic_load_explicit(&probe->flag, memory_order_acquire)) {
        uint64_t now = long_now();
        if (!probe->compute_ns || now - start < probe->compute_ns) continue;
        if (!probe->until_counted || now - start >= LONG_COUNT_NS) break;
        /* The count takes the scheduler lock, which the monitor needs. */
        if (now - polled < UINT64_C(1000000)) continue;
        polled = now;
        if (xrt_sched_long_stats(xrt_execution_tasks()).steps) break;
    }
    return (XrtTaskStep){.result.value=1};
}

static XrtTaskStep long_set(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args; (void)count;
    LongProbe *probe = context;
    atomic_store_explicit(&probe->set_at, long_now(), memory_order_relaxed);
    atomic_store_explicit(&probe->flag, true, memory_order_release);
    return (XrtTaskStep){.result.value=1};
}

/* Every processor is held by a step that waits for a flag that only a
 * queued task sets: the second computation to start queues the setter
 * behind itself. The monitor puts overflow processors into circulation,
 * the setter starts within the threshold and a monitor period, and the
 * overflow goes back once the steps end. */
static void long_steps_overflow(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    LongProbe probe = {.setter_after=2};
    XrtTaskHandle spin[2] = {0};
    uint64_t start = long_now();
    for (unsigned i = 0; i < 2; ++i) CHECK(xrt_sched_spawn(s,long_compute,&probe,0,NULL,0,&spin[i]) == XRT_MANAGED_OK);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(xrt_native_task_await(spin[i],1).value == 1);
        xrt_native_task_release(spin[i],1);
    }
    CHECK(probe.setter && xrt_native_task_await(probe.setter,1).value == 1);
    xrt_native_task_release(probe.setter,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    uint64_t waited = atomic_load_explicit(&probe.set_at, memory_order_relaxed) - start;
    XrtSchedLongStats stats = xrt_sched_long_stats(s);
    CHECK(stats.steps >= 1 && stats.overflow_peak >= 1 && stats.overflow_peak <= 2);
    CHECK(waited < UINT64_C(500000000));
    /* The overflow goes back at the next turn of a worker holding one. */
    for (uint64_t deadline = long_now() + UINT64_C(2000000000);
            xrt_sched_long_stats(s).overflow_live && long_now() < deadline;) {
        XrtTaskHandle nudge = 0;
        CHECK(xrt_sched_spawn(s,long_set,&probe,0,NULL,0,&nudge) == XRT_MANAGED_OK);
        CHECK(xrt_native_task_await(nudge,1).value == 1);
        xrt_native_task_release(nudge,1);
    }
    CHECK(!xrt_sched_long_stats(s).overflow_live);
}

typedef struct TimerStealProbe {
    XrtSleepWait sleep;
    LongProbe compute;
    XrtTaskHandle computation;
    uint64_t armed, woke;
} TimerStealProbe;

static XrtTaskStep timer_steal_resume(void *context, XrtTaskResult result) {
    TimerStealProbe *probe = context;
    CHECK(result.kind == XRT_TASK_VALUE);
    probe->woke = long_now();
    xrt_native_sleep_finish(&probe->sleep,1);
    return (XrtTaskStep){.result.value=1};
}

/* Queues a long computation behind itself on its runner, then sleeps on
 * that runner's wheel. */
static XrtTaskStep timer_steal_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args; (void)count;
    TimerStealProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_sched_spawn(s,long_compute,&probe->compute,0,NULL,0,&probe->computation) == XRT_MANAGED_OK);
    probe->armed = long_now();
    xrt_native_sleep_begin(10,&probe->sleep,1);
    return (XrtTaskStep){.wait_for=probe->sleep.ready,.resume=timer_steal_resume,
        .frame=probe,.drop_frame=keep_main_probe};
}

/* A 10 ms sleep armed on a runner that then computes for 300 ms wakes on
 * time: while the other runner sleeps, the monitor advances the wheel. */
static void timer_steal(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    TimerStealProbe probe = {.compute={.compute_ns=UINT64_C(300000000)}};
    XrtTaskHandle id = 0;
    CHECK(xrt_sched_spawn(s,timer_steal_start,&probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(id,1).value == 1);
    xrt_native_task_release(id,1);
    CHECK(xrt_native_task_await(probe.computation,1).value == 1);
    xrt_native_task_release(probe.computation,1);
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    uint64_t late = probe.woke - probe.armed;
    CHECK(late >= UINT64_C(10000000) && late < UINT64_C(150000000));
}

/* A step still running SCHED_CANCEL_REPORT_NS after its cancellation is
 * reported once on stderr, by name and with where it started; it still
 * completes with its value, since it never checks. */
static void cancel_report(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    LongProbe probe = {.compute_ns=UINT64_C(400000000)};
    XrtTaskHandle id = 0;
    CHECK(xrt_sched_spawn_at(s,long_compute,&probe,0,NULL,0,1,"spinner",7,NULL,&id) == XRT_MANAGED_OK);
    while (!atomic_load_explicit(&probe.started, memory_order_acquire)) xr_thread_yield();
    FILE *captured = tmpfile();
    CHECK(captured);
    fflush(stderr);
    int saved = test_dup(2);
    CHECK(saved >= 0 && test_dup2(test_fileno(captured), 2) >= 0);
    CHECK(xrt_sched_cancel(s,id,1) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,id,&result) == XRT_MANAGED_OK);
    fflush(stderr);
    CHECK(test_dup2(saved, 2) >= 0);
    CHECK(result.kind == XRT_TASK_VALUE && result.value == 1);
    xrt_native_task_release(id,1);
    char text[512] = {0};
    rewind(captured);
    size_t length = fread(text, 1, sizeof(text) - 1u, captured);
    fclose(captured);
    const char *line = strstr(text, "[Warning] task #");
    CHECK(length && line && strstr(line, " (spinner) still runs 100 ms after its cancellation, started at ") &&
        strstr(line, "; call Task.checkpoint() in its loop\n") && !strstr(line + 1, "[Warning]"));
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
}

/* Independent computations with nothing waiting: the steps are counted,
 * however late a loaded host lets the monitor sample them. The entry waits
 * for both, and when the first ends it wants a processor back while the
 * second still computes; an idle runner hands it one. A loaded host can
 * delay that hand-off, or the entry's own wait before the second
 * computation starts, past the long-step threshold, and each such delay
 * lends one overflow processor. No more than one per base processor ever
 * circulates. */
static void long_steps_alone(void *unused) {
    (void)unused;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    /* Ten long-step thresholds at least, then until the monitor counts one. */
    LongProbe probe = {.compute_ns=UINT64_C(100000000), .until_counted=true};
    XrtTaskHandle work[2] = {0};
    for (unsigned i = 0; i < 2; ++i) CHECK(xrt_sched_spawn(s,long_compute,&probe,0,NULL,0,&work[i]) == XRT_MANAGED_OK);
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(xrt_native_task_await(work[i],1).value == 1);
        xrt_native_task_release(work[i],1);
    }
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    XrtSchedLongStats stats = xrt_sched_long_stats(s);
    CHECK(stats.steps >= 1);
    CHECK(stats.overflow_peak <= 2u);
}

typedef struct FrameRootFailureProbe {
    XrtManagedRoot *entry;
    bool deny, entered;
} FrameRootFailureProbe;

static XrtTaskStep worker_frame_failure(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    FrameRootFailureProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main());
    if (probe->deny) xrt_billing_owner_fail_after(xrt_execution_tasks()->billing,0);
    XrtManagedRoot *root = xrt_native_managed_root(1);
    /* A Root that cannot be prepared fails the step with its failure pending. */
    if (!root) return (XrtTaskStep){.failed=true};
    CHECK(root != probe->entry && !probe->deny);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,1,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("failed task",11,1));
    probe->entered = true;
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
    return (XrtTaskStep){.failed=true};
}

static void ordinary_frame_root_failure(void *context) {
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    FrameRootFailureProbe probe = {.entry=xrt_native_managed_root(1),.deny=context && *(const bool *)context};
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(probe.entry,1,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("entry",5,1));
    XrtManagedHeader *before = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&before) == XRT_MANAGED_OK && before);
    XrtTaskHandle task = 0;
    CHECK(xrt_sched_spawn(s,worker_frame_failure,&probe,0,NULL,0,&task) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,task,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED &&
        result.source_id == 1);
    CHECK(xrt_native_managed_root(1) == probe.entry && xrt_managed_frame_boundary(probe.entry) == frame);
    CHECK(probe.entered && !probe.deny);
    XrtManagedHeader *after = NULL;
    CHECK(xrt_managed_slot_borrow(frame,0,&after) == XRT_MANAGED_OK && before == after);
    xrt_native_task_release(task,1);
    /* A worker resolves its waiter before its own run ends. */
    CHECK(xrt_sched_drain(s) == XRT_MANAGED_OK);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
    CHECK(xrt_managed_frame_leave(probe.entry,frame) == XRT_MANAGED_OK);
}

typedef struct ParallelFrameProbe {
    XrtValueRoot *values;
    xr_mutex_t lock;
    xr_cond_t changed;
    unsigned live;
    bool release;
    XrtManagedRoot *roots[2];
    uint64_t threads[2];
} ParallelFrameProbe;

typedef struct ParallelFrameCall {
    ParallelFrameProbe *probe;
    unsigned lane;
} ParallelFrameCall;

static void *parallel_frame_body(void *context) {
    ParallelFrameCall *call = context;
    ParallelFrameProbe *probe = call->probe;
    XrtManagedRoot *owned = NULL, *root = NULL;
    XrtValueBinding previous = xrt_value_root_bind((XrtValueBinding){.root=probe->values,.sources=1,.frames=&owned});
    CHECK(xrt_native_managed_root_checked(&root) == XRT_MANAGED_OK && root && root == owned);
    XrtManagedFrame *frame = NULL;
    CHECK(xrt_managed_frame_enter(root,2,&frame) == XRT_MANAGED_OK);
    slot_keep(frame, 0, xrt_native_string_create("first",5,1));
    xr_mutex_lock(&probe->lock);
    probe->roots[call->lane] = root;
    probe->threads[call->lane] = xr_thread_current_id();
    ++probe->live;
    xr_cond_broadcast(&probe->changed);
    while (!probe->release) CHECK(xr_cond_wait_for_ns(&probe->changed,&probe->lock,UINT64_C(5000000000)));
    xr_mutex_unlock(&probe->lock);
    slot_keep(frame, 1, xrt_native_string_create("second",6,1));
    CHECK(xrt_native_managed_root(1) == root && xrt_managed_frame_boundary(root) == frame);
    CHECK(xrt_managed_frame_leave(root,frame) == XRT_MANAGED_OK);
    (void)xrt_value_root_bind(previous);
    CHECK(xrt_managed_root_destroy(&owned) == XRT_MANAGED_OK);
    return NULL;
}

static void parallel_frame_roots(void *unused) {
    (void)unused;
    XrtValueRoot *values = xrt_value_root_active();
    XrtManagedRoot *entry = xrt_native_managed_root(1);
    const XrtBackingTypes *backings = NULL;
    CHECK(xrt_native_values_backings(values,&backings) == XRT_MANAGED_OK && backings);
    XrtBillingOwner *billing = NULL;
    CHECK(xrt_native_values_prepare(values,&billing) == XRT_MANAGED_OK && billing);
    XrtBillingStats before = xrt_billing_owner_stats(billing);
    ParallelFrameProbe probe = {.values=values};
    xr_mutex_init(&probe.lock);
    xr_cond_init(&probe.changed);
    ParallelFrameCall calls[] = {{&probe,0},{&probe,1}};
    xr_thread_t threads[2] = {0};
    for (unsigned i=0; i<2; ++i) CHECK(xr_thread_create(&threads[i],parallel_frame_body,&calls[i]));
    xr_mutex_lock(&probe.lock);
    while (probe.live != 2) CHECK(xr_cond_wait_for_ns(&probe.changed,&probe.lock,UINT64_C(5000000000)));
    CHECK(probe.threads[0] != probe.threads[1]);
    CHECK(probe.roots[0] != probe.roots[1] && probe.roots[0] != entry && probe.roots[1] != entry);
    CHECK(xrt_native_managed_root(1) == entry && !xrt_managed_frame_boundary(entry));
    probe.release = true;
    xr_cond_broadcast(&probe.changed);
    xr_mutex_unlock(&probe.lock);
    for (unsigned i=0; i<2; ++i) CHECK(xr_thread_join(threads[i],NULL) == 0);
    xr_cond_destroy(&probe.changed);
    xr_mutex_destroy(&probe.lock);
    XrtBillingStats after = xrt_billing_owner_stats(billing);
    CHECK(after.bytes == before.bytes && after.blocks == before.blocks);
}

typedef struct OrdinaryAllocationProbe {
    bool await;
    atomic_bool ran;
    ParkProbe sleeper;
} OrdinaryAllocationProbe;

static XrtTaskStep ordinary_allocation_task(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    OrdinaryAllocationProbe *probe = context;
    CHECK(!count && !atomic_exchange(&probe->ran, true));
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep blocking_peer_resume(void *context, XrtTaskResult ready) {
    CHECK(ready.kind == XRT_TASK_VALUE);
    return ordinary_allocation_task(context,0,NULL,0);
}

static XrtTaskStep blocking_peer_park(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    ParkProbe *sleeper = &((OrdinaryAllocationProbe *)context)->sleeper;
    CHECK(!count && xrt_sched_park(xrt_execution_tasks(),park_probe_revoke,sleeper,&sleeper->park) == XRT_MANAGED_OK);
    return (XrtTaskStep){.wait_for=XRT_TASK_PARKED,.resume=blocking_peer_resume,
        .frame=context,.drop_frame=park_probe_drop};
}

#include "sched_record_cases.h"

typedef struct BlockingPeerCase {
    XrtBlockingPolicy policy;
    bool slot;
} BlockingPeerCase;

/* Holding the scheduler lock separates an immediate handoff from a sampled
 * one. No returning reader can rescue the writer before it runs. */
static void blocking_peer_handoff(void *context) {
    const BlockingPeerCase *denied = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && s->core);
    OrdinaryAllocationProbe probe = {0};
    XrtTaskHandle peer = 0;
    if (denied && denied->slot) {
        /* Run the ring empty, then wake only the parked peer into the slot. */
        OrdinaryAllocationProbe barrier = {0};
        XrtTaskHandle last = 0;
        CHECK(xrt_sched_spawn(s,blocking_peer_park,&probe,0,NULL,0,&peer) == XRT_MANAGED_OK);
        CHECK(xrt_sched_spawn(s,ordinary_allocation_task,&barrier,0,NULL,0,&last) == XRT_MANAGED_OK);
        CHECK(xrt_native_task_await(last,1).value == 42 && barrier.ran);
        xrt_native_task_release(last,1);
        CHECK(probe.sleeper.park.task == peer && xrt_park_phase(atomic_load(&peer->park)) == XRT_PARK_PARKED);
        xrt_sched_unpark(s,probe.sleeper.park);
        CHECK(atomic_load(&peer->state) == TASK_QUEUED && !s->first);
    } else CHECK(xrt_sched_spawn(s,ordinary_allocation_task,&probe,0,NULL,0,&peer) == XRT_MANAGED_OK);
    XrtBlockingCall call = {.policy=XRT_BLOCKING_PEER,.operation="read",.source_id=1};
    xrt_sched_lock(s);
    CHECK(!xrt_sched_threads(s));
    if (denied) {
        call.policy = denied->policy;
        xrt_billing_owner_fail_after(s->billing, 0);
    }
    xrt_blocking_enter(&call);
    CHECK(call.runner && xrt_sched_threads(s) == (denied ? 1u : 2u) && !xrt_sched_monitor_rounds(s));
    xrt_sched_unlock(s);
    if (denied) {
        /* Wait past the monitor's second sample with the budget still
         * closed. Restoring it generates no scheduler wakeup. */
        uint64_t start = xr_time_monotonic_ns();
        while (xrt_sched_monitor_rounds(s) < 3) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
            xr_thread_sleep_ms(1);
        }
        CHECK(!atomic_load(&probe.ran) && xrt_sched_threads(s) == 1);
        xrt_billing_owner_fail_after(s->billing, SIZE_MAX);
        while (!atomic_load(&probe.ran)) {
            CHECK(xr_time_monotonic_ns() - start < UINT64_C(5000000000));
            xr_thread_sleep_ms(1);
        }
        CHECK(xrt_sched_threads(s) == 2);
    }
    xrt_blocking_leave(&call);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,peer,&result) == XRT_MANAGED_OK && result.value == 42 && probe.ran);
    xrt_native_task_release(peer,1);
}

/* A worker that cannot be created leaves its ready task to the root, which
 * runs it rather than failing the execution. */
static void ordinary_worker_allocation_failure(void *context) {
    OrdinaryAllocationProbe *probe = context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 2;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK && s->core);
    CHECK(!s->billing && xrt_native_values_prepare(s->values,&s->billing) == XRT_MANAGED_OK);
    /* The plans a first spawn shares are built beforehand, so the injected
     * failure reaches the worker rather than them. */
    CHECK(!s->values_shared && xrt_native_values_share(s->values) == XRT_MANAGED_OK);
    s->values_shared = true;
    /* The spawn writes the record; the worker that would follow it is
     * refused. */
    xrt_billing_owner_fail_after(s->billing,1);
    XrtTaskHandle id = 0;
    CHECK(xrt_sched_spawn(s,ordinary_allocation_task,probe,0,NULL,0,&id) == XRT_MANAGED_OK);
    if (!probe->await) {
        xrt_native_task_release(id,1);
        return;
    }
    XrtTaskResult result = {.value=81};
    CHECK(xrt_sched_await(s,id,&result) == XRT_MANAGED_OK && result.value == 42 && probe->ran);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    xrt_native_task_release(id,1);
}


static XrtTaskStep main_probe_resume(void *context, XrtTaskResult dependency) {
    MainTaskProbe *probe = context;
    CHECK(xrt_native_task_is_main() && xr_thread_current_id() == probe->owner &&
        atomic_load(&probe->visits) == 2);
    CHECK(dependency.kind == XRT_TASK_VALUE && dependency.value == 41);
    atomic_fetch_add(&probe->visits, 1u);
    return (XrtTaskStep){.result.value=42};
}

static XrtTaskStep main_probe_start(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)role; (void)args;
    MainTaskProbe *probe = context;
    CHECK(!count && xrt_native_task_is_main() && xr_thread_current_id() == probe->owner &&
        !atomic_load(&probe->visits));
    atomic_fetch_add(&probe->visits, 1u);
    return (XrtTaskStep){.wait_for=probe->ordinary,.resume=main_probe_resume,.frame=probe,.drop_frame=keep_main_probe};
}

static XrtTaskResult main_only_probe(const int64_t *args, uint32_t count) {
    CHECK(count == 1 && xrt_native_task_is_main());
    CHECK(!xrt_sched_threads(xrt_execution_tasks()));
    return (XrtTaskResult){.value=args[0]};
}

static void main_task_routes(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    CHECK(xrt_native_task_is_main() && !s->main_thread && !xrt_sched_threads(s));
    int64_t value = 17;
    XrtTaskHandle lone = xrt_native_task_spawn_main_status(main_only_probe,&value,1,1,NULL,0);
    CHECK(xrt_native_task_await(lone,1).value == value && !xrt_sched_threads(s));
    xrt_native_task_release(lone,1);
    MainTaskProbe probe = {.owner=xr_thread_current_id()};
    XrtTaskHandle main = 0;
    CHECK(xrt_sched_spawn(s,main_probe_background,&probe,0,NULL,0,&probe.ordinary) == XRT_MANAGED_OK);
    CHECK(xrt_sched_spawn_main_at(s,main_probe_start,&probe,0,NULL,0,1,"main",4,NULL,&main) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(main,1).value == 42 && atomic_load(&probe.visits) == 3);
    CHECK(xrt_sched_suspensions(s) == 1 && xrt_native_task_is_main() && sched_settles(s));
    xrt_native_task_release(main,1);
    xrt_native_task_release(probe.ordinary,1);
}

/* Main-domain tasks run on the entry while the only ordinary processor's
 * holder is stuck in a foreign call and no other thread can be made; the
 * task queued behind that call runs once one can. */
typedef struct MainPressureProbe {
    BlockingProbe waiting;
    atomic_uint turns;
    atomic_bool entered;
} MainPressureProbe;

static XrtTaskStep main_pressure_worker(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    MainPressureProbe *probe = context;
    CHECK(!count && !xrt_native_task_is_main());
    if (!role) {
        XrtBlockingCall call = {.operation="probe_wait",.source_id=1};
        uint64_t thread = xr_thread_current_id();
        while (!atomic_load(&probe->turns)) xr_thread_sleep_ms(1);
        xrt_billing_owner_fail_after(probe->waiting.scheduler->billing,0);
        xrt_blocking_enter(&call);
        CHECK(call.core);
        atomic_store(&probe->entered,true);
        blocking_probe_wait(&probe->waiting,BLOCKING_FIRST,thread);
        xrt_blocking_leave(&call);
        CHECK(xr_thread_current_id() == thread);
    }
    CHECK(atomic_load(&probe->turns) == 3);
    return (XrtTaskStep){.result.value=(int64_t)role+1};
}

static XrtTaskStep main_pressure_turn(void *context, uint32_t role, const int64_t *args, uint32_t count) {
    (void)args;
    MainPressureProbe *probe = context;
    CHECK(!count && xrt_native_task_is_main() && role == atomic_fetch_add(&probe->turns,1));
    while (role && !atomic_load(&probe->entered)) xr_thread_sleep_ms(1);
    if (role == 2) {
        xrt_billing_owner_fail_after(probe->waiting.scheduler->billing,SIZE_MAX);
        xr_mutex_lock(&probe->waiting.lock);
        probe->waiting.release[BLOCKING_FIRST] = true;
        xr_cond_broadcast(&probe->waiting.ready);
        xr_mutex_unlock(&probe->waiting.lock);
    }
    return (XrtTaskStep){0};
}

static void main_task_worker_allocation_failure(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    CHECK(xrt_sched_init(s) == XRT_MANAGED_OK);
    s->blocking_limits = (XrtBlockingLimits){.initial=4,.maximum=4};
    MainPressureProbe probe = {.waiting.scheduler=s};
    xr_mutex_init(&probe.waiting.lock);
    xr_cond_init(&probe.waiting.ready);
    XrtTaskHandle workers[2] = {0}, main[3] = {0};
    for (uint32_t i = 0; i < 2; ++i)
        CHECK(xrt_sched_spawn(s,main_pressure_worker,&probe,i,NULL,0,&workers[i]) == XRT_MANAGED_OK);
    for (uint32_t i = 0; i < 3; ++i)
        CHECK(xrt_sched_spawn_main_at(s,main_pressure_turn,&probe,i,NULL,0,1,NULL,0,NULL,&main[i]) == XRT_MANAGED_OK);
    CHECK(xrt_native_task_await(workers[1],1).value == 2 && atomic_load(&probe.turns) == 3);
    CHECK(xrt_native_task_await(workers[0],1).value == 1);
    for (uint32_t i = 0; i < 2; ++i) xrt_native_task_release(workers[i],1);
    for (uint32_t i = 0; i < 3; ++i) xrt_native_task_release(main[i],1);
    xr_cond_destroy(&probe.waiting.ready);
    xr_mutex_destroy(&probe.waiting.lock);
}

#include "sched_main_host_cases.h"
#include "sched_main_callback_cases.h"

typedef struct MaskLanding {
    XrtTask task;
    bool caught;
} MaskLanding;

static void fail_with_task_mask(void *context) {
    MaskLanding *probe = context;
    if (probe->caught) return;
    XrtTaskDispatch *dispatch = xrt_task_dispatch_for(xrt_execution_tasks());
    CHECK(dispatch);
    dispatch->task = &probe->task;
    xrt_native_task_mask_cleanup();
    CHECK(xrt_fail_cancel(xrt_exec_current(), 1) == XRT_STATUS_CANCEL);
}

static bool catch_task_mask(void *context, XrtExecutionFailure *failure) {
    MaskLanding *probe = context;
    CHECK(failure->kind == XRT_FAILURE_VALUE && failure->detail.value.status == XR_XIR_VALUE_CANCELLED &&
        xrt_native_task_cancel_masked());
    xrt_task_dispatch_for(xrt_execution_tasks())->task = NULL;
    probe->caught = true;
    xrt_execution_failure_drop(failure);
    return true;
}

static void root_mask_landing(void *context) {
    (void)context;
    MaskLanding probe = {0};
    XrtExecutionFailure failure = {0};
    CHECK(!xrt_native_task_cancel_masked());
    XrtTaskDispatch dispatch = {.scheduler=xrt_execution_tasks()};
    XrtTaskDispatch *previous = xrt_task_dispatch;
    xrt_task_dispatch = &dispatch;
    xrt_execution_loop(fail_with_task_mask, catch_task_mask, &probe, &failure);
    CHECK(probe.caught && !xrt_native_task_cancel_masked());
    xrt_task_dispatch = previous;
}

static void fail_while_saving_owned_await(void *context) {
    XrtTaskHandle local[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners owners = {0};
    CHECK(xrt_native_task_local_owners_reserve(&owners, local, 1) == XRT_MANAGED_OK);
    xrt_native_task_local_owner_store(owners,0,*(XrtTaskHandle *)context);
    void *storage = NULL;
    XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(Frame), &storage);
    CHECK(status == XRT_MANAGED_OOM && !storage);
    xrt_native_task_local_owners_drop(&owners);
    CHECK(!owners.slots && !owners.count);
}

static void complete_owned_await(void *context) {
    XrtTaskHandle task = *(XrtTaskHandle *)context;
    XrtTaskResult result = {0};
    XrtTaskHandle local[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners owners = {0};
    CHECK(xrt_native_task_local_owners_reserve(&owners, local, 1) == XRT_MANAGED_OK);
    xrt_native_task_local_owner_store(owners,0,task);
    bool ready = false;
    CHECK(xrt_native_task_probe(task,true,&ready,&result,1)==XRT_MANAGED_OK && ready);
    uint8_t status = xrt_native_task_await_complete_owned(xrt_native_task_local_owner_take(&owners,0),result,1);
    CHECK(status == xrt_exec_current()->status && !owners.slots && !owners.count);
}

static XrtTaskResult fail_without_storage(const int64_t *args, uint32_t count) {
    (void)args;
    CHECK(!count);
    xrt_billing_owner_fail_after(xrt_execution_tasks()->billing, 0);
    xrt_fatal_managed(xrt_exec_current(), XRT_MANAGED_OOM, 1);
}

static void failure_without_storage(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    XrtTaskHandle task = xrt_native_task_spawn_status(fail_without_storage,NULL,0,1,NULL,0);
    CHECK(task);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,task,&result) == XRT_MANAGED_OK);
    CHECK(false);
}

static void owned_await_retirement(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    XrtTaskHandle task = NULL;
    CHECK(xrt_sched_promise(s,&task) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,0);
    fail_while_saving_owned_await(&task);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));

    task = NULL;
    CHECK(xrt_sched_promise(s,&task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(s,task,(XrtTaskResult){.kind=XRT_TASK_CANCELLED,.source_id=1}) == XRT_MANAGED_OK);
    XrtTaskResult result = {0};
    CHECK(xrt_sched_await(s,task,&result) == XRT_MANAGED_OK && result.kind == XRT_TASK_CANCELLED);
    complete_owned_await(&task);
    CHECK(xrt_exec_current()->status == XRT_STATUS_CANCEL);
    XrtExecutionFailure failure = {0};
    xrt_exec_take(xrt_exec_current(), &failure);
    CHECK(failure.kind == XRT_FAILURE_VALUE && failure.detail.value.status == XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id == 1);
    xrt_execution_failure_drop(&failure);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));

    task = NULL;
    CHECK(xrt_sched_promise(s,&task) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(s,task,(XrtTaskResult){.value=42}) == XRT_MANAGED_OK);
    complete_owned_await(&task);
    CHECK(xrt_exec_current()->status == XRT_STATUS_OK);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}

static void fail_while_spawning_second_owner(void *context) {
    XrtTaskHandle local[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners owners = {0};
    CHECK(xrt_native_task_local_owners_reserve(&owners, local, 2) == XRT_MANAGED_OK);
    xrt_native_task_local_owner_store(owners,0,*(XrtTaskHandle *)context);
    XrtTaskHandle second = NULL;
    CHECK(xrt_sched_spawn(xrt_execution_tasks(),worker_frame_failure,NULL,0,NULL,0,&second) == XRT_MANAGED_OOM &&
        !second);
    xrt_native_task_local_owners_drop(&owners);
    CHECK(!owners.slots && !owners.count);
}

static void fail_while_saving_local_owners(void *context) {
    const XrtTaskLocalOwners *tasks = context;
    XrtTaskHandle local[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners owners = {0};
    CHECK(xrt_native_task_local_owners_reserve(&owners, local, tasks->count) == XRT_MANAGED_OK);
    for (uint32_t slot = 0; slot < tasks->count; ++slot)
        xrt_native_task_local_owner_store(owners,slot,tasks->slots[slot]);
    xrt_billing_owner_fail_after(xrt_execution_tasks()->billing,0);
    void *storage = NULL;
    XrtManagedStatus status = xrt_native_task_frame_allocate_checked(sizeof(Frame), &storage);
    CHECK(status == XRT_MANAGED_OOM && !storage);
    xrt_native_task_local_owners_drop(&owners);
    CHECK(!owners.slots && !owners.count);
}

static void fail_while_reserving_task_owners(void *context) {
    (void)context;
    XrtTaskHandle local[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners owners = {0};
    XrtManagedStatus status = xrt_native_task_local_owners_reserve(&owners, local, 4);
    CHECK(status == XRT_MANAGED_OOM && !owners.slots && !owners.count);
}

static XrtTaskStep released_ordinary_worker(void *context, uint32_t id, const int64_t *args, uint32_t count) {
    (void)id;
    (void)args;
    bool *ran = context;
    CHECK(!count && !*ran);
    *ran = true;
    return (XrtTaskStep){0};
}

static void overlapping_local_owner_retirement(void *context) {
    (void)context;
    XrtScheduler *s = xrt_execution_tasks();
    s->requested_workers = 1;
    XrtTaskHandle first = NULL;
    CHECK(xrt_sched_promise(s,&first) == XRT_MANAGED_OK);
    xrt_billing_owner_fail_after(s->billing,0);
    fail_while_spawning_second_owner(&first);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(!xrt_sched_live(s));

    xrt_billing_owner_fail_after(s->billing,0);
    fail_while_reserving_task_owners(NULL);
    xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));

    for (uint32_t count = 2; count <= 4; count += 2) {
        XrtTaskHandle tasks[4] = {0};
        for (uint32_t slot = 0; slot < count; ++slot)
            CHECK(xrt_sched_promise(s,&tasks[slot]) == XRT_MANAGED_OK);
        XrtTaskLocalOwners occupied = {tasks,count,false};
        fail_while_saving_local_owners(&occupied);
        xrt_billing_owner_fail_after(s->billing,SIZE_MAX);
        CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
    }

    bool ran = false;
    XrtTaskHandle worker = NULL;
    CHECK(xrt_sched_spawn(s,released_ordinary_worker,&ran,0,NULL,0,&worker) == XRT_MANAGED_OK);
    first = NULL;
    CHECK(xrt_sched_promise(s,&first) == XRT_MANAGED_OK);
    CHECK(xrt_sched_resolve(s,first,(XrtTaskResult){.value=17}) == XRT_MANAGED_OK);
    XrtTaskHandle saved_slots[4] = {0};
    XrtTaskLocalOwners saved = {saved_slots,4,false};
    XrtTaskHandle local[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners owners = {0};
    CHECK(xrt_native_task_local_owners_reserve(&owners, local, saved.count) == XRT_MANAGED_OK);
    xrt_native_task_local_owner_store(owners,0,worker);
    /* A nested activation in the same execution must not alias a live
     * caller's temporary storage, including its heap-backed slots. */
    XrtTaskHandle inner[XRT_TASK_LOCAL_OWNER_INLINE];
    XrtTaskLocalOwners nested = {0};
    CHECK(xrt_native_task_local_owners_reserve(&nested, inner, 1) == XRT_MANAGED_OK);
    xrt_native_task_local_owner_store(nested,0,first);
    CHECK(owners.slots[0] == worker && nested.slots[0] == first && owners.slots != nested.slots);
    xrt_native_task_local_owner_store(owners,3,xrt_native_task_local_owner_take(&nested,0));
    CHECK(!nested.slots && !nested.count);
    xrt_native_task_local_owners_move(&owners, saved);
    CHECK(!owners.slots && !owners.count);
    XrtTaskResult result = {0};
    bool ready = false;
    CHECK(xrt_native_task_probe(saved.slots[3],true,&ready,&result,1)==XRT_MANAGED_OK && ready && result.value == 17);
    CHECK(xrt_native_task_await_complete_owned(xrt_native_task_local_owner_take(&saved,3),result,1) == XRT_STATUS_OK);
    CHECK(saved.slots[0] == worker && !saved.slots[3] && xrt_sched_live(s) == 1);
    xrt_native_task_local_owners_drop(&saved);
    CHECK(!saved.slots[0] && !saved.slots[3] && xrt_sched_live(s) == 1);
    CHECK(xrt_sched_settle(s) == XRT_MANAGED_OK && ran);
    CHECK(!xrt_sched_live(s) && !xrt_sched_frames_held(s));
}

/* Without a configured count the processors follow the CPUs the process may
 * use: at least two unless one CPU is all there is, capped at the limit. */
static void default_workers(void) {
    CHECK(xrt_sched_default_workers(1u, 1u) == 1u);
    CHECK(xrt_sched_default_workers(8u, 1u) == 2u);
    CHECK(xrt_sched_default_workers(8u, 3u) == 3u);
    CHECK(xrt_sched_default_workers(8u, 8u) == 8u);
    CHECK(xrt_sched_default_workers(256u, 200u) == XR_MAX_WORKERS);
}

void test_sched_resolver(const XrtSourceLocation *);

static void scheduler_deaths(const XrtLocationOwner *locations) {
    task_array_deaths(locations);
    scope_deaths(locations);
    main_callback_deaths(locations);
    main_host_deaths(locations);
    XrtExecutionFailure failure = {0};
    XrtValueRoot limited = {.byte_limit=1};
    OwnedArgument panic = {.panic=true}, denied = {0};
    bool fail_atomic = true;
    VM_FATAL(xrt_run_embedded(locations,&failure,failure_without_storage,NULL), VM_VALUE_FAILURE(3,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,ordinary_frame_root_failure,&fail_atomic), VM_VALUE_FAILURE(3,"task.xr:4:2"));
    RootDeadlockProbe deadlock = {0};
    XrtValueRoot root = {0};
    const char *report = "[Fatal] E0701: deadlock: every task is waiting and nothing can wake any of them\n"
        "  top-level code: waits at task.xr:4:2\n";
    if (vm_death_enter_report(__func__,__LINE__,1,"-",report,strlen(report),1,"revoked")) {
        (void)xrt_run_embedded_owned(locations,&failure,deadlocked_root,&deadlock,&root);
        CHECK(false);
    }
    deadlock.cleanup = true;
    const char *nested = "xray: double fault in cleanup\nOriginal failure:\n"
        "[Uncaught Cancellation] at task.xr:4:2\nCleanup failure:\n"
        "[Fatal] E0701: deadlock: every task is waiting and nothing can wake any of them\n"
        "  top-level code: waits at task.xr:4:2\n";
    if (vm_death_enter_report(__func__,__LINE__,1,"-",nested,strlen(nested),70,"revoked")) {
        (void)xrt_run_embedded_owned(locations,&failure,deadlocked_root,&deadlock,&root);
        CHECK(false);
    }
    VM_FATAL(xrt_run_embedded(locations,&failure,ordinary_atomic_roundtrip,&fail_atomic), VM_VALUE_FAILURE(3,"task.xr:4:2"));
    fatal_lane_code = 420;
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_batch,NULL), VM_DIV_ZERO);
    fatal_lane_code = 421;
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_map,NULL), VM_REM_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_map_string,NULL), VM_REM_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_map_into,NULL), VM_REM_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_reduce,NULL), VM_REM_ZERO);
    fatal_lane_code = 422;
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_reduce,NULL), VM_OUT_OF_RANGE);
    fatal_lane_code = 0;
    VM_FATAL(xrt_run_embedded(locations,&failure,parallel_reduce_overflow,NULL), VM_VALUE_FAILURE(9,"task.xr:4:2"));
    static const char output_error[] = "xray: output write failed at task.xr:4:2 [errno=5]\n";
    if (vm_death_enter_report(__func__, __LINE__, 1, "-", output_error, sizeof(output_error)-1, 74, "")) {
        (void)xrt_run_embedded(locations,&failure,parallel_map_output,NULL);
        exit(2);
    }
    unsigned overflow = 0, refuse = 1, panic_start = 2;
    VM_FATAL(xrt_run_embedded(locations,&failure,direct_calls,&failure), VM_DIV_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,exhaust_spill,NULL), VM_VALUE_FAILURE(9,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,exhaust_spill,&failure), VM_VALUE_FAILURE(9,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,reserve_before_first_call,&overflow), VM_VALUE_FAILURE(9,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,reserve_before_first_call,&refuse), VM_VALUE_FAILURE(3,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,reserve_before_first_call,&panic_start), VM_REM_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,rollback_unpublished_call,&overflow), VM_OUT_OF_RANGE);
    VM_FATAL(xrt_run_embedded(locations,&failure,rollback_unpublished_call,&refuse), VM_VALUE_FAILURE(3,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,unobserved_task,NULL), VM_DIV_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,detached_during_wait,NULL), VM_DIV_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,panic_task,NULL), VM_DIV_ZERO);
    VM_FATAL(xrt_run_embedded(locations,&failure,join_thread_that_cannot_start,NULL), VM_VALUE_FAILURE(8,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,observe_failure,NULL),
        "[Uncaught Panic] E0445: done\n    at task.xr:4:2\n");
    VM_FATAL(xrt_run_embedded_owned(locations,&failure,deny_alloc,NULL,&limited),
        VM_VALUE_FAILURE(8,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,submit_argument,&panic), VM_DIV_ZERO);
    VM_FATAL(xrt_run_embedded_owned(locations,&failure,submit_argument,&denied,&limited),
        VM_VALUE_FAILURE(8,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,first_copy_failure,NULL), VM_VALUE_FAILURE(5,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,first_copy_failure,&failure), VM_VALUE_FAILURE(5,"task.xr:4:2"));
    VM_FATAL(xrt_run_embedded(locations,&failure,task_all_allocation_failure,&failure), VM_VALUE_FAILURE(3,"task.xr:4:2"));
}

int main(int argc,char **argv) {
    bool child = vm_death_child(argc, argv);
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    if (argc == 2 && rejection_probe(argv[1])) {
        XrtScheduler queue = {0};
        XrtTaskHandle task = 0;
        OwnedArgument argument = {0};
        REJECT_PROVEN("a copied task start supplies its worker, destructor and source",
            xrt_sched_spawn_owned_copy(&queue, start_argument, &argument, sizeof(argument), 0,
                NULL, 1, NULL, 0, NULL, false, &task));
        REJECT_PROVEN("a copied task context fits in the start record",
            xrt_sched_spawn_owned_copy(&queue, start_argument, &argument, sizeof(argument), sizeof(argument),
                drop_argument, 1, NULL, 0, NULL, false, &task));
        unsigned char oversized[XRT_TASK_START_BYTES + 1] = {0};
        REJECT_PROVEN("a copied task context fits in the start record",
            xrt_sched_spawn_owned_copy(&queue, start_argument, oversized, sizeof(oversized), 0,
                drop_argument, 1, NULL, 0, NULL, false, &task));
        return 1;
    }
#endif
    CHECK(!xrt_native_task_is_main());
    default_workers();
    XrtLocationOwner *locations=NULL;
    XrtSourceLocation loc={.path="task.xr",.path_length=7,.line=4,.column=2};
    if (argc==2) {
        if (!strcmp(argv[1],"--resolver")) {
            test_sched_resolver(&loc);
            return 0;
        }
        XrtSourceMap map={.locations=&loc,.count=1};
        if (!strcmp(argv[1],"--main-callback-wrong-thread")) {
            xrt_run_standalone(&map,main_callback_cross_thread,NULL,0, xrt_task_runtime());
            return 2;
        }
        if (!strcmp(argv[1],"--parallel-reduce")) {
            xrt_run_standalone(&map,parallel_reduce,NULL,0, xrt_task_runtime());
            return 0;
        }
        if (!strcmp(argv[1],"--parallel-map-string")) {
            xrt_run_standalone(&map,parallel_map_string,NULL,0, xrt_task_runtime());
            return 0;
        }
        if (!strcmp(argv[1],"--parallel-map-into")) {
            xrt_run_standalone(&map,parallel_map_into,NULL,0, xrt_task_runtime());
            return 0;
        }
        if (!strcmp(argv[1],"--blocking-scaled-growth")) {
            xrt_run_standalone(&map,scaled_blocking_growth,NULL,0, xrt_task_runtime());
            printf("scaled blocking growth: %u blocked calls, %u concurrent executor threads\n",
                (unsigned)BLOCKING_SCALED_WAITERS,(unsigned)BLOCKING_SCALED_EXECUTORS);
            return 0;
        }
        if (!strcmp(argv[1],"--blocking-exhaustion")) {
            BlockingProbeMode exhausted_limit = BLOCKING_EXHAUSTION;
            xrt_run_standalone(&map,nested_blocking_handoff,&exhausted_limit,0, xrt_task_runtime());
            fprintf(stderr,"blocking exhaustion unexpectedly returned\n");
            return 1;
        }
        xrt_run_standalone(&map,detached_failure,argv[1],0, xrt_task_runtime());
        return 0;
    }
    CHECK(xrt_locations_create(&loc,1,&locations)==XRT_LOCATION_OK);
    scheduler_deaths(locations);
    if (child) return 2;
    XrtExecutionFailure failure={0};
    CHECK(xrt_run_embedded(locations,&failure,basic,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,parallel_batch,NULL)==XRT_EXECUTION_COMPLETED);
    XrtValueRoot map_owner = {0};
    CHECK(xrt_run_embedded_owned(locations,&failure,parallel_map,NULL,&map_owner)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&map_owner));
    CHECK(xrt_run_embedded(locations,&failure,root_mask_landing,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,owned_await_retirement,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,overlapping_local_owner_retirement,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_resume,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,idle_monitor_parks,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,single_runner_threads,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,short_steps_no_spares,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,long_steps_overflow,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,long_steps_alone,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,cpu_limit_follows,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,cpu_limit_single,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,timer_steal,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,cancel_report,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_frame_root_failure,NULL)==XRT_EXECUTION_COMPLETED);
    XrtValueRoot parallel_values = {0};
    CHECK(xrt_run_embedded_owned(locations,&failure,parallel_frame_roots,NULL,&parallel_values)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&parallel_values));
    CHECK(xrt_run_embedded(locations,&failure,ordinary_atomic_roundtrip,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,ordinary_atomic_cancelled_unclaimed,NULL)==XRT_EXECUTION_COMPLETED);
    OrdinaryAllocationProbe await_ordinary = {.await=true};
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_allocation_failure,&await_ordinary)==
        XRT_EXECUTION_COMPLETED && await_ordinary.ran);
    OrdinaryAllocationProbe drain_ordinary = {0};
    CHECK(xrt_run_embedded(locations,&failure,ordinary_worker_allocation_failure,&drain_ordinary)==
        XRT_EXECUTION_COMPLETED && drain_ordinary.ran);
    CHECK(xrt_run_embedded(locations,&failure,main_task_routes,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_task_worker_allocation_failure,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_wakes,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, main_host_foreign_task_release, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_install_from_root_step,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_uninstall_waits,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_timer,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_host_keeps_cleanup,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_callback_reentrant,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_callback_hosted_guest,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,main_callback_hosted,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(runs==3);
    CHECK(xrt_run_embedded(locations, &failure, late_wakeup_of_reused_record, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, pinned_result_beside_main, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_peer_handoff, NULL) == XRT_EXECUTION_COMPLETED);
    BlockingPeerCase denied_handoffs[] = {
        {XRT_BLOCKING_PEER, false}, {XRT_BLOCKING_EAGER, false},
        {XRT_BLOCKING_PEER, true}, {XRT_BLOCKING_EAGER, true}
    };
    for (size_t i = 0; i < sizeof(denied_handoffs) / sizeof(denied_handoffs[0]); ++i)
        CHECK(xrt_run_embedded(locations, &failure, blocking_peer_handoff, &denied_handoffs[i]) ==
            XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, long_call_compensation, NULL) == XRT_EXECUTION_COMPLETED);
    BlockingProbeMode cancelled_blocker = BLOCKING_CANCELLED;
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, &cancelled_blocker) == XRT_EXECUTION_COMPLETED);
    BlockingProbeMode growing_limit = BLOCKING_GROWTH;
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, &growing_limit) == XRT_EXECUTION_COMPLETED);
    BlockingProbeMode hard_limit = BLOCKING_BACKPRESSURE;
    CHECK(xrt_run_embedded(locations, &failure, nested_blocking_handoff, &hard_limit) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_without_work, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, blocking_compensates_scalar, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scalar_handoff,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, scalar_scope_handoff, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scalar_cancel_inflight,NULL)==XRT_EXECUTION_COMPLETED && atomic_load(&scalar_returned));
    CHECK(xrt_run_embedded(locations,&failure,scalar_cancel_inflight,&failure)==XRT_EXECUTION_COMPLETED && atomic_load(&scalar_returned));
    CHECK(xrt_run_embedded(locations,&failure,scalar_cancel_published,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scalar_owned_rollback,NULL)==XRT_EXECUTION_COMPLETED);
    unsigned lane_counts[]={3,5,8};
    for (unsigned i=0;i<3;++i)
        CHECK(xrt_run_embedded(locations,&failure,scalar_handoff_group,&lane_counts[i])==XRT_EXECUTION_COMPLETED);
    XrtManagedHeader *array=NULL;
    CHECK(xrt_run_embedded(locations, &failure, array_result_promise, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, array_result_promise, &failure) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, all_result_publication, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,string_task_array_owners,NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,first_cancel_waiter,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,first_cancel_waiter,&failure)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_all_ready_failures,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_all_allocation_failure,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_array_first,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,task_array_owners,&array)==XRT_EXECUTION_COMPLETED && array);
    CHECK(xrt_run_embedded(locations,&failure,task_array_other_execution,array)==XRT_EXECUTION_COMPLETED);
    TaskArrayPublication publication = {.locations=locations};
    CHECK(xrt_run_embedded(locations, &failure, task_array_publication, &publication) == XRT_EXECUTION_COMPLETED);
    CHECK(publication.array &&
        xrt_run_embedded(locations, &failure, task_array_other_execution, publication.array) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, task_array_published_release, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations, &failure, task_array_published_release, &publication) == XRT_EXECUTION_COMPLETED);
    task_array_retired_lease_releases(locations);
    task_array_lease_release_during_retirement(locations);
    CHECK(xrt_run_embedded(locations, &failure, task_array_release_local_result, NULL) == XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,string_observations,NULL)==XRT_EXECUTION_COMPLETED);
    XrtManagedHeader *observations[2] = {0};
    CHECK(xrt_run_embedded(locations,&failure,observe_failure,observations)==XRT_EXECUTION_COMPLETED);
    inspect_failure_after_shutdown(observations);
    CHECK(xrt_run_embedded(locations,&failure,scope_kernel,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scope_exits,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scope_unwinding_task,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,scope_unwinding_task,&failure)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,direct_calls,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,reserve_before_first_call,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,rollback_unpublished_call,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,yield_idle_root,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,yield_queued_root,NULL)==XRT_EXECUTION_COMPLETED);
    XrtValueRoot yielding_root = {0};
    CHECK(xrt_run_embedded_owned(locations,&failure,yield_queued_root,&failure,&yielding_root)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_value_root_empty(&yielding_root));
    CHECK(xrt_run_embedded(locations,&failure,yield_queued_worker,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,yield_queued_worker,&failure)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,park_cancel_after_completion,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,dependency_cancel_races,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,fanout,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,promise_fanout,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,cancel_task,NULL)==XRT_EXECUTION_FAILURE);
    CHECK(failure.kind==XRT_FAILURE_VALUE && failure.detail.value.status==XR_XIR_VALUE_CANCELLED &&
        failure.detail.value.source_id==1);
    xrt_execution_failure_drop(&failure);
    OwnedArgument success={0}, queued={0};
    CHECK(xrt_run_embedded(locations,&failure,spawn_status_handles,NULL)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,submit_argument,&success)==XRT_EXECUTION_COMPLETED);
    CHECK(xrt_run_embedded(locations,&failure,discard_queue,&queued)==XRT_EXECUTION_COMPLETED);
    CHECK(!queued.started && queued.released==1);
    xrt_locations_release(locations);
    return 0;
}
