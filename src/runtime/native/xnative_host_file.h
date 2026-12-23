/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_file.h - Runtime-owned synchronous file storage
 */
#ifndef XNATIVE_HOST_FILE_H
#define XNATIVE_HOST_FILE_H
#include "os/os_file_owned.h"
#include "base/xio_policy.h"
#include "xnative_backing_types.h"
#include "xnative_value_image.h"
#include "xray_native_values.h"

typedef struct XrtHostFileOpen {
    XrtManagedStatus managed;
    XrOsIoStatus host;
    bool opened;
} XrtHostFileOpen;
typedef struct XrtHostFileRead {
    XrtManagedStatus managed;
    XrOsIoStatus host;
    bool present;
} XrtHostFileRead;
XR_FUNC XrtManagedStatus xrt_host_file_bind(XrtBillingOwner *, XrtManagedLease identity, XrtManagedOps **);
/* The wrapper owns no process stream and never registers a finalizer. */
XR_FUNC XrtManagedStatus xrt_host_file_standard(XrtBoundClass, int64_t stream, XrtManagedHeader **empty);
/* An open stores the new File in *empty only when the host opened it; a
 * refusal leaves *empty NULL with both statuses OK. Only a write appends. */
XR_FUNC XrtHostFileOpen xrt_host_file_open(XrtBoundClass, const XrOsIoPolicy *, const XrtStringBacking *,
    XrOsFileAction, bool append, uint32_t source_id, XrtManagedHeader **empty);
/* Stores an exact byte Array in *empty only after one successful read. EOF
 * and valid zero-length requests yield an empty Array. Ordinary refusals
 * leave *empty NULL with both statuses OK. */
XR_FUNC XrtHostFileRead xrt_host_file_read(const XrtManagedHeader *file, const XrtBackingTypes *,
    int64_t max_bytes, uint32_t source_id, XrtManagedHeader **empty);
#endif // XNATIVE_HOST_FILE_H
