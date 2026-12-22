/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XRAY_NATIVE_RESOLVE_H
#define XRAY_NATIVE_RESOLVE_H

#include "xray_native_managed_root.h"
#include "xray_native_task.h"
#ifdef __cplusplus
extern "C" {
#endif

struct XrtResolveRequest;
struct XrtStringBacking;
typedef struct XrtResolveWait {
    struct XrtResolveRequest *request;
    XrtTaskHandle ready;
} XrtResolveWait;

/* Shared generated-C and register entry points for private net.__resolveAll.
 * A nonzero ready owns one wait. Otherwise the operation is complete and the
 * empty output receives its fresh Array<String>. The caller retires a pending
 * wait on any abrupt exit. The hostname is borrowed solely during begin. */
XRAY_API XrtManagedStatus xrt_native_resolve_begin(const struct XrtStringBacking *,
    XrtResolveWait *, XrtManagedHeader **empty);
XRAY_API XrtManagedStatus xrt_native_resolve_finish(XrtResolveWait *, XrtManagedHeader **empty);
XRAY_API void xrt_native_resolve_drop(XrtResolveWait *);

#ifdef __cplusplus
}
#endif
#endif
