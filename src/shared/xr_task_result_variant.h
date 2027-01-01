/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_task_result_variant.h - Canonical arm ordinals for TaskResult outcomes
 */
#ifndef XR_TASK_RESULT_VARIANT_H
#define XR_TASK_RESULT_VARIANT_H

typedef enum XrXirTaskResultVariant {
    XR_XIR_TASK_RESULT_SUCCESS,
    XR_XIR_TASK_RESULT_ERROR,
    XR_XIR_TASK_RESULT_CANCELLED,
    XR_XIR_TASK_RESULT_COUNT
} XrXirTaskResultVariant;

#endif // XR_TASK_RESULT_VARIANT_H
