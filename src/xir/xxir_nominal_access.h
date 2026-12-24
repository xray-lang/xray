/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_nominal_access.h - Which function may name, construct or change a nominal type
 *
 * KEY CONCEPT:
 *   The type pool holds declarations; access depends on the module that asks.
 */
#ifndef XXIR_NOMINAL_ACCESS_H
#define XXIR_NOMINAL_ACCESS_H
#include "xxir.h"
#include "../types/xty_nominal.h"
#include "../types/xty_scratch_internal.h"

typedef enum XrXirNominalAccess {
    XR_XIR_NOMINAL_CONSTRUCT, XR_XIR_NOMINAL_READ, XR_XIR_NOMINAL_WRITE, XR_XIR_NOMINAL_TYPE
} XrXirNominalAccess;
/* Requires a verified module and its actual canonical nominal instance. A
 * declaration ordinal cannot identify ordered generic arguments or a pool. */
XR_FUNC XrXirStatus xr_xir_compile_nominal_access(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function, XrXirType type, uint32_t field, XrXirNominalAccess access);
XR_FUNC XrXirStatus xr_xir_compile_type_access(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function, XrXirType type);
/* The same with working memory that the caller keeps across calls. */
XR_FUNC XrXirStatus xr_xir_compile_type_access_scratch(const XrXirCompileContext *context,
    const XrXirModule *module, uint32_t function, XrXirType type, XirTypeScratch *scratch);
#endif // XXIR_NOMINAL_ACCESS_H
