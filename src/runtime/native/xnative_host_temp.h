/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_temp.h - Managed publication of an exclusive temporary path
 */
#ifndef XNATIVE_HOST_TEMP_H
#define XNATIVE_HOST_TEMP_H
#include "xnative_value_image.h"
#include "os/os_file_temp.h"
#include "xray_native_managed.h"

typedef struct XrtHostTempRetry XrtHostTempRetry;
typedef struct XrtHostTempResult {
    XrtManagedStatus managed;
    XrOsIoStatus host, rollback;
    bool present;
} XrtHostTempResult;

/* The current callback returns normally and cannot reenter guest code. A kept
 * path puts its result in the true-empty output: a String, or an instance of
 * path when one is given for a directory. Every other outcome leaves the
 * output empty and releases the prepared result before return. The caller
 * supplies an empty retry owner and assumes any remaining rollback obligation
 * even if the call fails. Occupied outputs are rejected before any host
 * operation and retain their original owners. */
XR_FUNC XrtHostTempResult xrt_host_temp_publish(const XrtManagedHeader *root, bool directory,
    const XrtBoundClass *path, bool (*current)(void *), void *context, uint32_t source_id,
    XrtHostTempRetry **retained, XrtManagedHeader **empty);

/* The sole caller owning this handle attempts rollback once, without an
 * active execution, for it and every retry chained behind it. Failure
 * preserves the actual handles and allocation leases of those that failed,
 * and reports the first failure. */
XR_FUNC XrOsIoStatus xrt_host_temp_retry(XrtHostTempRetry **);
/* Appends more, a retry or chain, behind the chain at head. */
XR_FUNC void xrt_host_temp_chain(XrtHostTempRetry **head, XrtHostTempRetry *more);
#endif // XNATIVE_HOST_TEMP_H
