/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_path.c - Shared synchronous host path calls
 */
#include "xnative_values.h"
#include "xnative_execution.h"
#include "xnative_status.h"
#include "xnative_host_io.h"
#include "xnative_blocking.h"
#include "xnative_backing_types.h"
#include "xnative_string_backing.h"
#include "base/xchecks.h"
#include "base/xmax_align.h"
#include "os/os_directory_owned.h"
#include "os/os_file_links.h"
#include "os/os_file_mutation.h"
#include "os/os_fs.h"
#include "os/xcwd_owned.h"
#include "os/xfullpath_owned.h"
#include "xray_native_values.h"
#include <limits.h>

/* The policy releases scratch by address. Keep the exact reservation in the
 * allocation while preserving the allocator's alignment for OS conversion. */
typedef union HostPathAllocation {
    XrMaxAlignment alignment;
    size_t size;
} HostPathAllocation;

static XrOsIoStatus host_path_allocate(void *context, size_t size, void **output) {
    if (size > SIZE_MAX - sizeof(HostPathAllocation)) return XR_OS_IO_OVERFLOW;
    size_t total = sizeof(HostPathAllocation) + size;
    void *memory = NULL;
    switch (xrt_managed_metadata_allocate(context, total, &memory)) {
    case XRT_MANAGED_OK: {
        HostPathAllocation *block = memory;
        block->size = total;
        *output = block + 1;
        return XR_OS_IO_OK;
    }
    case XRT_MANAGED_LIMIT: return XR_OS_IO_MEMORY_LIMIT;
    case XRT_MANAGED_OOM: return XR_OS_IO_OUT_OF_MEMORY;
    default: return XR_OS_IO_BAD_ARGUMENT;
    }
}

static void host_path_free(void *context, void *memory) {
    HostPathAllocation *block = (HostPathAllocation *)memory - 1;
    xrt_managed_metadata_free(context, block, block->size);
}

XR_FUNC XrOsIoPolicy xrt_host_io_policy(XrtBillingOwner *billing) {
    return (XrOsIoPolicy){billing, host_path_allocate, host_path_free};
}

XR_FUNC XrtHostValues xrt_host_values(uint32_t source_id) {
    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtBillingOwner *billing = NULL;
    XrtHostValues values = {0};
    XrtManagedStatus status = xrt_native_values_prepare(execution, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(execution, &values.types);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source_id);
    values.policy = xrt_host_io_policy(billing);
    return values;
}

XR_FUNC XrtManagedHeader *xrt_host_text(const XrtHostValues *values, XrOsIoStatus host, char *text,
    uint32_t source_id) {
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source_id);
    XR_CHECK(text, "a successful host query owns its terminated text");
    XrtManagedHeader *made = NULL;
    XrtManagedStatus status = xrt_string_backing_create(values->types, text, strlen(text), 0, &made);
    values->policy.free(values->policy.context, text);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source_id);
    return made;
}

XRAY_API XrtManagedHeader *xrt_path_working_directory(uint32_t source_id) {
    const XrtHostValues values = xrt_host_values(source_id);
    char *text = NULL;
    const XrOsIoStatus host = xr_os_io_getcwd_owned(&values.policy, &text);
    return xrt_host_text(&values, host, text, source_id);
}

XRAY_API XrtManagedHeader *xrt_path_from_drive(const XrtStringBacking *raw, uint32_t source_id) {
    XRT_PROVEN(raw && xrt_backing_string_matches(&raw->managed), "a locator is a String");
    const XrtHostValues values = xrt_host_values(source_id);
    char *text = NULL;
    const XrOsIoStatus host = memchr(raw->bytes, 0, raw->length) ? XR_OS_IO_BAD_ARGUMENT :
        xr_os_io_fullpath_owned(&values.policy, raw->bytes, NULL, &text);
    return xrt_host_text(&values, host, text, source_id);
}

XR_FUNC bool xrt_host_io_begin(const char *path, size_t length) {
    xr_io_refuse(XR_IO_DONE);
    if (length > INT_MAX) xr_io_refuse(XR_IO_NAME_TOO_LONG);
    else if (memchr(path, 0, length)) xr_io_refuse(XR_IO_NUL_IN_PATH);
    return xr_io_refusal() == XR_IO_DONE;
}

XR_FUNC bool xrt_host_io_withdrawn(XrOsIoStatus status) {
    if (status != XR_OS_IO_CANCELLED) return false;
    xr_io_refuse(XR_IO_WITHDRAWN);
    return true;
}

XRAY_API int64_t xrt_io_refusal(uint32_t source_id) {
    (void)xrt_value_root_current(source_id);
    return xr_io_refusal();
}

XR_FUNC XrXirValueStatus xrt_host_io_failure(XrOsIoStatus status) {
    switch (status) {
    case XR_OS_IO_BAD_ARGUMENT: return XR_XIR_VALUE_BAD_ARGUMENT;
    case XR_OS_IO_OVERFLOW: return XR_XIR_VALUE_OVERFLOW;
    case XR_OS_IO_OUT_OF_MEMORY: return XR_XIR_VALUE_OOM;
    case XR_OS_IO_MEMORY_LIMIT: return XR_XIR_VALUE_MEMORY_LIMIT;
    default: return XR_XIR_VALUE_IO;
    }
}

typedef struct HostPathRequest {
    XrOsIoPolicy billed;
    const XrtHostExecutionControl *control;
} HostPathRequest;

static XrOsIoStatus host_path_request_allocate(void *context, size_t size, void **output) {
    const HostPathRequest *request = context;
    return request->billed.alloc(request->billed.context, size, output);
}

static void host_path_request_free(void *context, void *memory) {
    const HostPathRequest *request = context;
    request->billed.free(request->billed.context, memory);
}

static bool host_path_request_current(void *context) {
    const HostPathRequest *request = context;
    return !request->control || request->control->current(request->control->context);
}

/* One request against the paths of a file system. The policy context is the
 * request itself: an operation allocates and asks the host through it. */
typedef struct HostPathCall {
    XrtValueRoot *root;
    XrtBillingOwner *billing;
    HostPathRequest request;
    XrOsIoPolicy policy;
} HostPathCall;

static XrOsPathSpan host_path_span(const XrtStringBacking *path) {
    return (XrOsPathSpan){path->bytes, path->length};
}

/* False when no file system can name a path; the reason is recorded. */
static bool host_path_begin(HostPathCall *call, const XrtStringBacking *path, const XrtStringBacking *second,
    uint32_t source_id) {
    XRT_PROVEN(path && xrt_backing_string_matches(&path->managed) &&
        (!second || xrt_backing_string_matches(&second->managed)), "a path operation takes Strings");
    if (!xrt_host_io_begin(path->bytes, path->length) ||
        (second && !xrt_host_io_begin(second->bytes, second->length))) return false;
    call->root = xrt_value_root_current(source_id);
    const XrtManagedStatus status = xrt_native_values_prepare(call->root, &call->billing);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source_id);
    call->request = (HostPathRequest){xrt_host_io_policy(call->billing), xrt_execution_host_control()};
    call->policy = (XrOsIoPolicy){&call->request, host_path_request_allocate, host_path_request_free};
    return true;
}

static bool host_path_end(XrOsIoStatus status, bool changed, uint32_t source_id) {
    if (xrt_host_io_withdrawn(status)) return false;
    if (status != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(status), source_id);
    return changed;
}

XRAY_API bool xrt_io_mkdir(const XrtStringBacking *path, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, path, NULL, source_id)) return false;
    bool changed = false;
    const XrOsIoStatus status = xr_os_io_path_mkdir(&call.policy, host_path_span(path),
        host_path_request_current, &changed);
    return host_path_end(status, changed, source_id);
}

XRAY_API bool xrt_io_chdir(const XrtStringBacking *path, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, path, NULL, source_id)) return false;
    bool changed = false;
    const XrOsIoStatus status = xr_os_io_chdir(&call.policy, path->bytes, host_path_request_current, &changed);
    return host_path_end(status, changed, source_id);
}

XRAY_API bool xrt_io_chmod(const XrtStringBacking *path, int64_t mode, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, path, NULL, source_id)) return false;
    bool changed = false;
    const XrOsIoStatus status = xr_os_io_chmod(&call.policy, path->bytes, mode, host_path_request_current, &changed);
    return host_path_end(status, changed, source_id);
}

XRAY_API bool xrt_io_rename(const XrtStringBacking *source, const XrtStringBacking *target, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, source, target, source_id)) return false;
    bool changed = false;
    const XrOsIoStatus status = xr_os_io_path_rename(&call.policy, host_path_span(source), host_path_span(target),
        host_path_request_current, &changed);
    return host_path_end(status, changed, source_id);
}

XRAY_API bool xrt_io_symlink(const XrtStringBacking *source, const XrtStringBacking *link, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, source, link, source_id)) return false;
    bool changed = false;
    const XrOsIoStatus status = xr_os_io_path_symlink(&call.policy, host_path_span(source), host_path_span(link),
        host_path_request_current, &changed);
    return host_path_end(status, changed, source_id);
}

typedef XrOsIoStatus (*HostPathMutation)(const XrOsIoPolicy *, XrOsPathSpan, bool (*)(void *),
    XrOsFileMetadataOwner *, bool *);

/* A mutation that opens a handle on Windows. The execution keeps a handle
 * that did not close, and closes it when it drains. */
static bool host_path_mutate(HostPathMutation mutate, const XrtStringBacking *path, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, path, NULL, source_id)) return false;
#if defined(XR_OS_WINDOWS)
    XrOsFileMetadataOwner *owner = NULL;
    const XrtManagedStatus reserved = xrt_native_values_metadata_reserve(call.root, call.billing, &owner);
    if (reserved != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), reserved, source_id);
#else
    XrOsFileMetadataOwner local = {0}, *owner = &local;
#endif
    bool changed = false;
    const XrOsIoStatus status = mutate(&call.policy, host_path_span(path), host_path_request_current, owner, &changed);
    XR_CHECK(status != XR_OS_IO_OK || !owner->handle, "a path mutation closes its handle before it reports success");
#if defined(XR_OS_WINDOWS)
    xrt_native_values_metadata_finish(call.root, owner);
#else
    XR_CHECK(!owner->handle, "a POSIX path mutation owns no handle");
#endif
    return host_path_end(status, changed, source_id);
}

XRAY_API bool xrt_io_remove(const XrtStringBacking *path, uint32_t source_id) {
    return host_path_mutate(xr_os_io_path_remove, path, source_id);
}

/* The entry that stayed, relative to the path, or NULL: then the refusal is
 * about the directory itself, and there is none when nothing stayed. */
XRAY_API XrtManagedHeader *xrt_io_clear(const XrtStringBacking *path, uint32_t source_id) {
    HostPathCall call = {0};
    if (!host_path_begin(&call, path, NULL, source_id)) return NULL;
    const XrtHostValues values = xrt_host_values(source_id);
    XrOsDirectoryText left = {0};
    XrtBlockingCall blocking = {.operation="io.removeAll", .source_id=source_id};
    xrt_blocking_enter(&blocking);
    const XrOsIoStatus status = xr_os_io_directory_clear(&call.policy, host_path_span(path),
        host_path_request_current, &left);
    xrt_blocking_leave(&blocking);
    (void)host_path_end(status, false, source_id);
    return left.bytes ? xrt_host_text(&values, status, left.bytes, source_id) : NULL;
}

XRAY_API bool xrt_io_utime_now(const XrtStringBacking *path, uint32_t source_id) {
    return host_path_mutate(xr_os_io_path_utime_now, path, source_id);
}
