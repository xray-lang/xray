/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_result_access_internal.h - Synchronous imported-result lookup work
 */
#ifndef XXIR_RESULT_ACCESS_INTERNAL_H
#define XXIR_RESULT_ACCESS_INTERNAL_H
#include "xxir_nominal_access.h"
#include "../types/xty_scratch_internal.h"
#include "../base/xcompile_request.h"

/* Hints hold row numbers only. Every hit rechecks the current signature,
 * visibility and imports. The caller shares the scan allowance across uses.
 * A full module supplies function_count readable body and identity rows.
 * Packet and source owners construct both spans from the same count. */
typedef struct XirResultAccess {
    XrCompileRequestControl *control;
    uint32_t remaining, rows, hints[16];
} XirResultAccess;

XR_FUNC XrXirStatus xr_xir_compile_type_access_scratch(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t function, XrXirType type, XirTypeScratch *scratch);
XR_FUNC XrXirStatus xir_nominal_result_access(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t function, XrXirType type, uint32_t field,
    XrXirNominalAccess access, XirResultAccess *search);
XR_FUNC XrXirStatus xir_type_result_access(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t function, XrXirType type,
    XirTypeScratch *scratch, XirResultAccess *search);
#endif
