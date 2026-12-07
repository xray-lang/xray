/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_environment.h - Owned optional text for host lookups
 */
#ifndef XNATIVE_HOST_ENVIRONMENT_H
#define XNATIVE_HOST_ENVIRONMENT_H
#include "base/xio_policy.h"
#include "xnative_backing_types.h"
#include "xnative_host_nullable.h"
#include "xnative_value.h"
#include "os/os_proc.h"

typedef struct XrtHostStringLookup {
    XrtManagedStatus managed;
    XrOsIoStatus host;
    bool present;
} XrtHostStringLookup;

XR_FUNC XrtHostStringLookup xrt_host_optional_string_read(XrtManagedFrame *, size_t slot,
    XrtBillingOwner *, const XrtBackingTypes *, uint32_t callable, const XrtManagedHeader *name,
    uint32_t source_id);
XR_FUNC XrtHostStringLookup xrt_host_optional_string_publish(const XrtHostNullableSlots *,
    uint32_t callable, const XrtManagedHeader *name, uint32_t source_id);
/* The runtime owns this record even when the borrowing call ends. */
typedef struct XrtHostEnvironmentRetry {
    struct XrtHostEnvironmentRetry *next;
    XrtBillingOwner *billing;
    XrOsEnvironmentSnapshot snapshot;
    bool registered;
} XrtHostEnvironmentRetry;

typedef struct XrtHostEnvironmentResult {
    XrtManagedStatus managed;
    XrOsIoStatus host, close;
} XrtHostEnvironmentResult;

struct XrtHostExecutionControl;
XR_FUNC XrtHostEnvironmentResult xrt_host_environment_snapshot_read(XrtValueRoot *call, XrtValueRoot *owner,
    XrtManagedFrame *destination, size_t slot, const struct XrtHostExecutionControl *,
    XrtEnvironmentSnapshotCloser);
XR_FUNC XrOsIoStatus xrt_host_environment_snapshot_close(XrtHostEnvironmentRetry *, XrtEnvironmentSnapshotCloser);
#endif // XNATIVE_HOST_ENVIRONMENT_H
