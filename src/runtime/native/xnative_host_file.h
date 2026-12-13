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
#include "shared/xnative_host_leaf.h"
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
typedef struct XrtHostFileWriteInput {
    const XrtManagedHeader *file, *data;
    int64_t offset;
} XrtHostFileWriteInput;

XR_FUNC XrtManagedStatus xrt_host_file_bind(XrtBillingOwner *, XrtManagedLease identity, XrtManagedOps **);
/* The wrapper owns no process stream and never registers a finalizer. */
XR_FUNC XrtManagedStatus xrt_host_file_standard(XrtBoundClass, int64_t stream, XrtManagedHeader **empty);
XR_FUNC XrOsIoStatus xrt_host_file_flush(XrtBoundClass, const XrtManagedHeader *, bool *, uint32_t source_id);
/* An open stores the new File in *empty only when the host opened it; a
 * refusal leaves *empty NULL with both statuses OK. */
XR_FUNC XrtHostFileOpen xrt_host_file_open_read(XrtBoundClass, const XrOsIoPolicy *,
    const XrtStringBacking *, uint32_t source_id, XrtManagedHeader **empty);
XR_FUNC XrtHostFileOpen xrt_host_file_open_write(XrtBoundClass, const XrOsIoPolicy *,
    const XrtStringBacking *, bool append, uint32_t source_id, XrtManagedHeader **empty);
/* The same open under the current execution's billing and I/O policy. */
XR_FUNC XrtHostFileOpen xrt_host_file_open_current(XrtBoundClass, const XrtStringBacking *,
    bool write, bool append, uint32_t source_id, XrtManagedHeader **empty);
/* Stores an exact byte Array in *empty only after one successful read. EOF
 * and valid zero-length requests yield an empty Array. Ordinary refusals
 * leave *empty NULL with both statuses OK. */
XR_FUNC XrtHostFileRead xrt_host_file_read(XrtBoundClass, const XrtManagedHeader *file,
    const XrtBackingTypes *, int64_t max_bytes, uint32_t source_id, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_host_file_close(XrtBoundClass, const XrtManagedHeader *, bool *closed);
XR_FUNC XrOsIoStatus xrt_host_file_write(XrtBoundClass, XrNativeHostShape, XrtHostFileWriteInput,
    int64_t *result, uint32_t source_id);
#endif // XNATIVE_HOST_FILE_H
