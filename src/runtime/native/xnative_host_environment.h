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
#endif // XNATIVE_HOST_ENVIRONMENT_H
