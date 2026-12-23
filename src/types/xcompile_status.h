/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xcompile_status.h - Result of a compiler operation
 *
 * KEY CONCEPT:
 *   The first failure is kept and passed on unchanged.
 */
#ifndef XCOMPILE_STATUS_H
#define XCOMPILE_STATUS_H

typedef enum XrXirStatus {
    XR_XIR_OK,
    XR_XIR_BAD_STRUCTURE,
    XR_XIR_BAD_STAGE,
    XR_XIR_BAD_TYPE,
    XR_XIR_BAD_VALUE,
    XR_XIR_BAD_DOMINANCE,
    XR_XIR_BUDGET,
    XR_XIR_OUT_OF_MEMORY,
    XR_XIR_BAD_LAYOUT,
    XR_XIR_IO,
    XR_XIR_UNRESOLVED,
    XR_XIR_UNSUPPORTED,
    XR_XIR_MEMORY_LIMIT,
    XR_XIR_OVERFLOW,
    XR_XIR_CANCELLED,
    XR_XIR_DEADLINE,
    XR_XIR_CLOCK_FAILURE
} XrXirStatus;
#endif // XCOMPILE_STATUS_H
