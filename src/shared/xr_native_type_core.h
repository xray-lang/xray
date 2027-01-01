/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xr_native_type_core.h - Representations of the exact scalar types
 */

#ifndef XR_NATIVE_TYPE_CORE_H
#define XR_NATIVE_TYPE_CORE_H

#include <stdint.h>

/* Sentinel for syntax and semantic structures that do not carry a scalar
 * representation. It is representation metadata, not a source spelling. */
#define XR_SCALAR_REP_NONE UINT8_MAX

// The exact scalar types that source text can name.
typedef enum {
    XR_NATIVE_I64,
    XR_NATIVE_F64,
    XR_NATIVE_I8,
    XR_NATIVE_I16,
    XR_NATIVE_I32,
    XR_NATIVE_U8,
    XR_NATIVE_U16,
    XR_NATIVE_U32,
    XR_NATIVE_U64,
    XR_NATIVE_F32,
    XR_NATIVE_ISIZE,  // the target's pointer width
    XR_NATIVE_USIZE,
} XrNativeType;

#endif /* XR_NATIVE_TYPE_CORE_H */
