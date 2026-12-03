/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_CHANNEL_H
#define XRAY_NATIVE_CHANNEL_H
#include "xray_native_managed_root.h"
#include "xray_native_task.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The two destinations are managed owners in the current activation. An
 * allocation failure preserves both prior values. */
XRAY_API void xrt_native_channel_i64_new(XrtManagedFrame *, size_t first_owner,
    int64_t capacity, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_send(XrtManagedHeader *, int64_t value, uint32_t source_id);
XRAY_API uint32_t xrt_native_channel_i64_try_recv(XrtManagedHeader *, int64_t *value, uint32_t source_id);
typedef struct XrtChannelI64Wait {
    struct XrtChannelWait *operation;
    XrtTaskId ready;
} XrtChannelI64Wait;
typedef struct XrtChannelI64Result {
    uint32_t tag;
    int64_t value;
} XrtChannelI64Result;

/* A zero-initialized token stays empty when the operation completes inline.
 * Otherwise it owns one registration. Move the token to the task frame and
 * await its borrowed ready ID before taking the result. Drop it on unwind.
 * The result has tag 0 (Sent/Value) or 3 (Recv.Closed). */
XRAY_API XrtChannelI64Result xrt_native_channel_i64_send_begin(XrtManagedHeader *, int64_t value,
    XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_recv_begin(XrtManagedHeader *,
    XrtChannelI64Wait *empty, uint32_t source_id);
XRAY_API XrtChannelI64Result xrt_native_channel_i64_finish(XrtChannelI64Wait *, uint32_t source_id);
XRAY_API void xrt_native_channel_i64_wait_drop(XrtChannelI64Wait *);
/* Allocate a zeroed suspension frame. On success immediately move the token
 * into it. On failure the registration is revoked before unwinding. */
XRAY_API void *xrt_native_channel_i64_spill(size_t size, XrtChannelI64Wait *, uint32_t source_id);

XRAY_API int64_t xrt_native_channel_capacity(XrtManagedHeader *, uint32_t source_id);
XRAY_API bool xrt_native_channel_is_closed(XrtManagedHeader *, uint32_t source_id);
XRAY_API void xrt_native_channel_close(XrtManagedHeader *, uint32_t source_id);

#ifdef __cplusplus
}
#endif
#endif
