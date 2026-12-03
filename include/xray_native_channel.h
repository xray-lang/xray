/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CHANNEL_H
#define XRAY_NATIVE_CHANNEL_H
#include "xray_native_managed_root.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The two destinations are managed owners in the current activation. An
 * allocation failure preserves both prior values. */
XRAY_API void xrt_native_channel_i64_new(XrtManagedFrame *, size_t first_owner,
    int64_t capacity, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *, int64_t value, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *, int64_t *value, uint32_t source_id);
XRAY_API int64_t xrt_native_channel_capacity(XrtManagedHeader *, uint32_t source_id);
XRAY_API bool xrt_native_channel_is_closed(XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_channel_close(XrtManagedHeader *, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif
