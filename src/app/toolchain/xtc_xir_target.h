/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xtc_xir_target.h - Result status shared by the owners of native build inputs
 */
#ifndef XTC_XIR_TARGET_H
#define XTC_XIR_TARGET_H

typedef enum XrXirTargetStatus {
    XR_XIR_TARGET_OK, XR_XIR_TARGET_INVALID, XR_XIR_TARGET_UNRESOLVED,
    XR_XIR_TARGET_BUDGET, XR_XIR_TARGET_OUT_OF_MEMORY, XR_XIR_TARGET_IO,
    XR_XIR_TARGET_UNSUPPORTED, XR_XIR_TARGET_MEMORY_LIMIT, XR_XIR_TARGET_OVERFLOW
} XrXirTargetStatus;
#endif // XTC_XIR_TARGET_H
