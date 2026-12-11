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
#include "xnative_value.h"
#include "os/os_proc.h"

typedef struct XrtHostStringLookup {
    XrtManagedStatus managed;
    XrOsIoStatus host;
    bool present;
} XrtHostStringLookup;

/* A present value puts an owned String, including an empty one, in the
 * true-empty output. Absence and failures leave the output empty. */
XR_FUNC XrtHostStringLookup xrt_host_optional_string_read(XrtBillingOwner *, const XrtBackingTypes *,
    uint32_t callable, const XrtManagedHeader *name, uint32_t source_id, XrtManagedHeader **empty);
/* The same lookup billed to the active execution. A lookup cancelled after
 * it read its value drops that String and leaves the output empty. */
XR_FUNC XrtHostStringLookup xrt_host_optional_string_lookup(uint32_t callable, const XrtManagedHeader *name,
    uint32_t source_id, XrtManagedHeader **empty);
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
/* A complete snapshot moves its String Array to *empty; any failure leaves it NULL. */
XR_FUNC XrtHostEnvironmentResult xrt_host_environment_snapshot_read(XrtValueRoot *call, XrtValueRoot *owner,
    const struct XrtHostExecutionControl *, XrtEnvironmentSnapshotCloser, XrtManagedHeader **empty);
XR_FUNC XrOsIoStatus xrt_host_environment_snapshot_close(XrtHostEnvironmentRetry *, XrtEnvironmentSnapshotCloser);
#endif // XNATIVE_HOST_ENVIRONMENT_H
