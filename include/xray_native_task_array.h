/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_TASK_ARRAY_H
#define XRAY_NATIVE_TASK_ARRAY_H
#include "xray_native_place.h"
#include "xray_native_value_image.h"
#include "xray_native_task.h"

#ifdef __cplusplus
extern "C" {
#endif
/* Array<Task<T,Never>> for i64, Unit and String owns one execution-local task reference for every
 * initialized row. Inputs are borrowed for the operation. Reads return an
 * independent owner, even when several rows refer to the same task. */
XRAY_API bool xrt_task_array_matches(const XrtManagedHeader *, XrtValueKind);
XRAY_API XrtManagedStatus xrt_native_task_array_create_checked(
    XrtValueKind kind, const XrtTaskHandle *items, size_t count, XrtManagedHeader **empty);
XRAY_API XrtManagedHeader *xrt_native_task_array_create(
    XrtValueKind kind, const XrtTaskHandle *items, size_t count, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_task_array_push_checked(XrtPlace binding, XrtTaskHandle item);
XRAY_API void xrt_native_task_array_push(XrtPlace binding, XrtTaskHandle item, uint32_t source);
XRAY_API XrtManagedStatus xrt_native_task_array_get_checked(const XrtManagedHeader *, int64_t index,
    XrtTaskHandle *empty);
XRAY_API XrtTaskHandle xrt_native_task_array_get(const XrtManagedHeader *, int64_t index, uint32_t source);
XRAY_API int64_t xrt_native_task_array_length(const XrtManagedHeader *, uint32_t source);
/* Begin observation of a nonempty homogeneous set. The returned handle owns
 * the winning outcome. Pending inputs retain their original executor and scope. */
XRAY_API XrtManagedStatus xrt_native_task_first_checked(XrtManagedHeader *array,
    uint32_t source, XrtTaskHandle *empty);
/* Collect the i64 values in input order, preserving duplicate rows. */
XRAY_API XrtManagedStatus xrt_native_task_all_i64_checked(XrtManagedHeader *array,
    uint32_t source, XrtTaskHandle *empty);
/* Form a temporary task array and begin its observation. The observer owns
 * the array only as long as it needs to inspect pending inputs. */
XRAY_API XrtManagedStatus xrt_native_task_array_aggregate_checked(XrtValueKind kind, bool first,
    const XrtTaskHandle *items, size_t count, uint32_t source, XrtTaskHandle *empty);
#ifdef __cplusplus
}
#endif
#endif
