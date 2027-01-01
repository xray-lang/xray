/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * runtime_entries.h - Short forms of the runtime's entries for its C tests
 */
#ifndef XRAY_TEST_RUNTIME_ENTRIES_H
#define XRAY_TEST_RUNTIME_ENTRIES_H
#include "runtime/native/xnative_array_ops.h"
#include "runtime/native/xnative_execution.h"
#include "runtime/native/xnative_managed_root.h"
#include "runtime/native/xnative_task.h"
#include "xray_native_entries.h"
#include "xray_native_state.h"
#include "xray_native_values.h"
#include <stdlib.h>

/* A whole execution without a host that watches it. */
static inline XrtExecutionStatus run_embedded_with(const XrtLocationOwner *locations, XrtExecutionFailure *failure,
    XrtSynchronousRoot root, void *context, XrtValueRoot *values) {
    return xrt_run_embedded_owned_controlled(locations, failure, root, context, values, NULL);
}
/* The same with values that end with the execution. */
static inline XrtExecutionStatus run_embedded(const XrtLocationOwner *locations, XrtExecutionFailure *failure,
    XrtSynchronousRoot root, void *context) {
    XrtValueRoot values = {.implicit=true};
    XrtExecutionStatus status = run_embedded_with(locations, failure, root, context, &values);
    if (!xrt_value_root_empty(&values)) abort();
    return status;
}
/* A task without a source location, a name or a scope. */
static inline XrtManagedStatus sched_spawn(XrtScheduler *s, XrtTaskEntry worker, void *context, uint32_t id,
    const int64_t *arguments, uint32_t count, XrtTaskHandle *empty) {
    return xrt_sched_spawn_at(s, worker, context, id, arguments, count, 0, NULL, 0, NULL, empty);
}
/* The root waits for a task and takes its result; a failure is recorded on
 * the execution and returns an empty result. */
static inline XrtTaskResult task_await(XrtTaskHandle task, uint32_t source) {
    XrtTaskResult result = {0};
    XrtManagedStatus status = xrt_sched_await(xrt_execution_tasks(), task, &result);
    XrtExec *exec = xrt_exec_current();
    if (exec->status != XRT_STATUS_OK) return (XrtTaskResult){0};
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(exec, status, source);
    return xrt_task_result_fail(exec, result, source) == XRT_STATUS_OK ? result : (XrtTaskResult){0};
}
/* A sleep of the running task or of the root begins, and ends after the wake
 * that its registration received. */
static inline void sleep_begin_wait(XrtNativeWait *empty, int64_t milliseconds) {
    xrt_time_sleep(empty, milliseconds, 1);
}
static inline void sleep_end_wait(XrtNativeWait *wait, XrtTaskResult wake) {
    xrt_native_wait_resume(wait, wake);
    xrt_time_sleep(wait, 0, 1);
}
/* The binding of a State's member, whether or not it is ready. */
static inline XrtModuleRef *member_of(const XrtModuleState *state, uint32_t slot) {
    XrtModuleAccess access = {0};
    if (xrt_module_access(state, slot, &access) != XRT_MANAGED_OK) abort();
    return access.reference;
}
/* A frame of COUNT slots and no payload. */
static inline XrtManagedStatus frame_enter(XrtManagedRoot *root, size_t count, XrtManagedFrame **empty) {
    return xrt_managed_frame_enter_layout(root, &(XrtManagedFrameSpec){.slot_count=count, .payload_alignment=1}, empty);
}
/* The bits of one scalar element that lies in the Array. */
static inline uint64_t array_bits(const XrtManagedHeader *array, XrtBackingArrayKind kind, int64_t index) {
    XrtArrayItem item = {0};
    if (xrt_array_backing_get((const XrtArrayBacking *)array, kind, index, &item) != XRT_MANAGED_OK) abort();
    return xrt_array_item_lane(&item);
}
#endif
