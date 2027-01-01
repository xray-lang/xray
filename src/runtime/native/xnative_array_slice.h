/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_slice.h - Typed materialization from protected Array windows
 */
#ifndef XNATIVE_ARRAY_SLICE_H
#define XNATIVE_ARRAY_SLICE_H
#include "xray_native_window.h"
#include "xnative_array_backing.h"
XR_FUNC XrtManagedStatus xrt_window_copy_create(
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtReadonlyWindow *, XrtManagedHeader **empty);
#endif // XNATIVE_ARRAY_SLICE_H
