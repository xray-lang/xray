/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_io.h - Billed allocation and typed failure for host calls
 */
#ifndef XNATIVE_HOST_IO_H
#define XNATIVE_HOST_IO_H
#include "base/xio_policy.h"
#include "base/xio_refusal.h"
#include "shared/xr_value_status.h"
#include "xray_native_string_value.h"
#include "xray_native_managed.h"

XR_FUNC XrOsIoPolicy xrt_host_io_policy(XrtBillingOwner *);
XR_FUNC XrXirValueStatus xrt_host_io_failure(XrOsIoStatus);
/* What an operation uses to make a managed value from host bytes. */
struct XrtBackingTypes;
typedef struct XrtHostValues {
    const struct XrtBackingTypes *types;
    XrOsIoPolicy policy;
} XrtHostValues;
XR_FUNC XrtHostValues xrt_host_values(uint32_t source_id);
/* Takes the text that a host query answered and returns it as a String. A
 * query that failed ends the program. */
XR_FUNC XrtManagedHeader *xrt_host_text(const XrtHostValues *, XrOsIoStatus, char *text, uint32_t source_id);
/* True when the host withdrew the request. The caller returns its ordinary
 * refusal, with the reason recorded: a synchronous request never cancels its
 * caller. A wrapper that may suspend delivers the cancellation instead. */
XR_FUNC bool xrt_host_io_withdrawn(XrOsIoStatus);
/* Starts one file request on this thread: forgets the last refusal, and
 * refuses a path no file system can name. The request records its own refusal
 * with xr_io_refuse, where xrt_io_refusal reads it. */
XR_FUNC bool xrt_host_io_begin(const char *path, size_t length);
/* Runtime resource tokens never recycle or alias another resource family. */
XR_FUNC int64_t xrt_host_token_reserve(unsigned consecutive);
/* Private entry shared by the register VM and matching generated C. */
XRAY_API bool xrt_native_host_path_pair_bool(uint32_t callable, const XrtStringBacking *,
    const XrtStringBacking *, uint32_t source_id);
/* The caller resolved the canonical Path in the owning backend's class arena. */
struct XrtValuePlan;
XR_FUNC bool xrt_host_chdir_bound(const XrtManagedHeader *, const struct XrtValuePlan *, uint32_t source_id);
XR_FUNC bool xrt_host_chmod_bound(const XrtManagedHeader *, const struct XrtValuePlan *, int64_t mode, uint32_t source_id);
#endif // XNATIVE_HOST_IO_H
