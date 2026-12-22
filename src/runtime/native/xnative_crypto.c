/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_crypto.c - Random bytes and constant-time comparison
 */
#include "xray_native_entries.h"
#include "xnative_array_backing.h"
#include "xnative_status.h"
#include "xnative_host_io.h"
#include "os/os_random.h"
#include "shared/xr_byte_compare_core.h"
#include "xray_native_runtime.h"
#include "xray_native_values.h"

XRAY_API XrtManagedHeader *xrt_crypto_random_bytes(int64_t count, uint32_t source) {
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_array_backing_with_capacity_create(xrt_host_values(source).types,
        XRT_BACKING_ARRAY_U8, count, &made);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    XrtArrayBacking *bytes = (XrtArrayBacking *)made;
    if (count) xr_random_bytes(bytes->elements, (size_t)count);
    bytes->length = (size_t)count;
    return made;
}

XRAY_API bool xrt_crypto_timing_equal(const XrtManagedHeader *left, const XrtManagedHeader *right, uint32_t source) {
    const XrtArrayBacking *a = (const XrtArrayBacking *)left, *b = (const XrtArrayBacking *)right;
    XRT_PROVEN(xrt_backing_array_matches(left, XRT_BACKING_ARRAY_U8) &&
        xrt_backing_array_matches(right, XRT_BACKING_ARRAY_U8), "a comparison takes two byte Arrays");
    (void)source;
    return xr_crypto_core_timing_safe_equal(a->elements, a->length, 1u, b->elements, b->length, 1u);
}
