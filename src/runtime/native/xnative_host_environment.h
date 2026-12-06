/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_environment.h - Owned single-name environment lookup
 */
#ifndef XNATIVE_HOST_ENVIRONMENT_H
#define XNATIVE_HOST_ENVIRONMENT_H
#include "base/xio_policy.h"
#include "xnative_backing_types.h"
#include "xnative_host_nullable.h"

typedef struct XrtHostEnvironmentGet {
    XrtManagedStatus managed;
    XrOsIoStatus host;
    bool present;
} XrtHostEnvironmentGet;

/* A found value puts an owned String, including an empty one, in the
 * true-empty output. Absence and failures leave the output empty. */
XR_FUNC XrtHostEnvironmentGet xrt_host_environment_get(XrtBillingOwner *, const XrtBackingTypes *,
    const XrtManagedHeader *name, XrtManagedHeader **empty);
/* The same lookup billed to the active execution. */
XR_FUNC XrtHostEnvironmentGet xrt_host_environment_lookup(const XrtManagedHeader *name, uint32_t source_id,
    XrtManagedHeader **empty);
#endif // XNATIVE_HOST_ENVIRONMENT_H
