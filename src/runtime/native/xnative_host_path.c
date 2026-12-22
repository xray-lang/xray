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
#include "xnative_class_array.h"
#include "xnative_backing_types.h"
#include "xnative_string_backing.h"
#include "base/xchecks.h"
#include "base/xmax_align.h"
#include "os/os_file_links.h"
#include "os/os_file_mutation.h"
#include "os/os_fs.h"
#include "os/xcwd_owned.h"
#include "os/xfullpath_owned.h"
#include "shared/xnative_host_leaf.h"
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

/* False with the failure recorded in exec when the host refuses the request. */
static bool host_path_bool(XrtExec *exec, uint32_t callable, const XrtStringBacking *text,
    const XrtStringBacking *destination, uint32_t source_id) {
    XrtValueRoot *root = xrt_value_root_current(source_id);
    bool owned_handle = callable == XR_NATIVE_CALLABLE_IO_REMOVE || callable == XR_NATIVE_CALLABLE_IO_UTIME_NOW;
    bool controlled = owned_handle || callable == XR_NATIVE_CALLABLE_IO_RMDIR ||
        callable == XR_NATIVE_CALLABLE_IO_SYMLINK || callable == XR_NATIVE_CALLABLE_IO_MKDIR ||
        callable == XR_NATIVE_CALLABLE_IO_RENAME;
    XRT_PROVEN(text && xr_native_blocking_path_count(callable) == (destination ? 2u : 1u) &&
        (!controlled || xrt_backing_string_matches((const XrtManagedHeader *)text)),
        "the compiler pairs a path query with its callable and String operands");
    if (!xrt_host_io_begin(text->bytes, text->length) ||
        (destination && !xrt_host_io_begin(destination->bytes, destination->length))) return false;
    XrtBillingOwner *billing = NULL;
    XrOsFileMetadataOwner *owner = NULL;
    XrtManagedStatus prepared = xrt_native_values_prepare(root, &billing);
#if defined(XR_OS_WINDOWS)
    if (prepared == XRT_MANAGED_OK && owned_handle)
        prepared = xrt_native_values_metadata_reserve(root, billing, &owner);
#else
    XrOsFileMetadataOwner local = {0};
    if (owned_handle) owner = &local;
#endif
    if (prepared != XRT_MANAGED_OK) {
        xrt_fatal_managed(exec, prepared, source_id);
    }
    HostPathRequest request = {xrt_host_io_policy(billing), xrt_execution_host_control()};
    XrOsIoPolicy policy = controlled ?
        (XrOsIoPolicy){&request, host_path_request_allocate, host_path_request_free} : request.billed;
    bool (*current)(void *) = controlled ? host_path_request_current : NULL;
    XrOsPathSpan path = {text->bytes, text->length};
    XrOsIoStatus status;
    bool result = false;
    switch (callable) {
#define XR_NATIVE_HOST_BYTES(id)
#define XR_NATIVE_OWNED_STRING_QUERY(id)
#define XR_NATIVE_BLOCKING_PATH_BOOL(id, implementation) \
    case id: status = implementation(&policy, path, current, &result); break;
#define XR_NATIVE_BLOCKING_OWNED_PATH_BOOL(id, implementation) \
    case id: status = implementation(&policy, path, current, owner, &result); break;
#define XR_NATIVE_BLOCKING_PATH_PAIR_BOOL(id, implementation) \
    case id: { \
        XrOsPathSpan target = {destination->bytes, destination->length}; \
        status = implementation(&policy, path, target, current, &result); break; \
    }
#define XR_NATIVE_BLOCKING_FILE_OPEN_READ(id)
#define XR_NATIVE_BLOCKING_FILE_STAT(id)
#define XR_NATIVE_BLOCKING_FILE_OPEN_WRITE(id)
#define XR_NATIVE_BLOCKING_FILE_CLOSE(id)
#define XR_NATIVE_BLOCKING_FILE_FLUSH(id)
#define XR_NATIVE_FILE_STANDARD(id)
#define XR_NATIVE_BLOCKING_FILE_READ(id)
#define XR_NATIVE_BLOCKING_FILE_WRITE(id, kind)
#define XR_NATIVE_BLOCKING_TEXT_RESULT(id)
#define XR_NATIVE_BLOCKING_DIRECTORY(id)
#include "shared/xnative_host_leaves.inc.h"
#undef XR_NATIVE_BLOCKING_DIRECTORY
#undef XR_NATIVE_FILE_STAT_FIELDS
#undef XR_NATIVE_BLOCKING_TEXT_RESULT
#undef XR_NATIVE_BLOCKING_FILE_WRITE
#undef XR_NATIVE_BLOCKING_FILE_READ
#undef XR_NATIVE_BLOCKING_FILE_CLOSE
#undef XR_NATIVE_BLOCKING_FILE_FLUSH
#undef XR_NATIVE_FILE_STANDARD
#undef XR_NATIVE_BLOCKING_FILE_OPEN_WRITE
#undef XR_NATIVE_BLOCKING_FILE_OPEN_READ
#undef XR_NATIVE_BLOCKING_FILE_STAT
#undef XR_NATIVE_BLOCKING_PATH_PAIR_BOOL
#undef XR_NATIVE_BLOCKING_OWNED_PATH_BOOL
#undef XR_NATIVE_BLOCKING_PATH_BOOL
#undef XR_NATIVE_HOST_BYTES
#undef XR_NATIVE_OWNED_STRING_QUERY
    default: status = XR_OS_IO_BAD_ARGUMENT; break;
    }
    XR_CHECK(status != XR_OS_IO_OK || !owner || !owner->handle,
        "host path mutation must close before reporting success");
#if defined(XR_OS_WINDOWS)
    if (owner) xrt_native_values_metadata_finish(root, owner);
#else
    XR_CHECK(!local.handle, "POSIX path mutation owns no metadata handle");
#endif
    if (xrt_host_io_withdrawn(status)) return false;
    if (status != XR_OS_IO_OK) xrt_fatal_status(exec, xrt_host_io_failure(status), source_id);
    return result;
}

XRAY_API bool xrt_native_host_path_bool(uint32_t callable, const XrtStringBacking *text, uint32_t source_id) {
    return host_path_bool(xrt_exec_current(), callable, text, NULL, source_id);
}

XRAY_API bool xrt_native_host_path_pair_bool(uint32_t callable, const XrtStringBacking *text,
    const XrtStringBacking *destination, uint32_t source_id) {
    if (!xrt_backing_string_matches((const XrtManagedHeader *)text) ||
        !xrt_backing_string_matches((const XrtManagedHeader *)destination)) {
        xrt_fatal_status(xrt_exec_current(), XR_XIR_VALUE_BAD_ARGUMENT, source_id);
    }
    return host_path_bool(xrt_exec_current(), callable, text, destination, source_id);
}

static XrOsIoStatus host_mutation_path(const XrtStringBacking *text, HostPathRequest *request,
    const int64_t *mode, bool *changed) {
    if (!xrt_host_io_begin(text->bytes, text->length)) return XR_OS_IO_OK;
    if (!host_path_request_current(request)) return XR_OS_IO_CANCELLED;

    const XrOsIoPolicy policy = {request, host_path_request_allocate, host_path_request_free};
    void *scratch = NULL;
    XrOsIoStatus status = policy.alloc(policy.context, text->length + 1, &scratch);
    if (status != XR_OS_IO_OK) return status;
    memcpy(scratch, text->bytes, text->length + 1);
    status = mode ? xr_os_io_chmod(&policy, scratch, *mode, host_path_request_current, changed) :
        xr_os_io_chdir(&policy, scratch, host_path_request_current, changed);
    policy.free(policy.context, scratch);
    return status;
}

static bool host_mutation_bound(const XrtManagedHeader *path, const XrtValuePlan *type,
    const int64_t *mode, uint32_t source) {
    const XrtClassFieldAccess raw = {(XrtManagedHeader *)path, type, 0};
    XrtManagedHeader *text = NULL;
    XrtManagedStatus managed = xrt_class_string_field_copy(&raw, NULL, &text);
    if (managed != XRT_MANAGED_OK) {
        xrt_fatal_managed(xrt_exec_current(), managed, source);
    }
    XR_CHECK(xrt_backing_string_matches(text),
        "the verified Path projection has an owned String while crossing the host boundary");
    XrtBillingOwner *billing = NULL;
    managed = xrt_native_values_prepare(xrt_value_root_current(source), &billing);
    if (managed != XRT_MANAGED_OK) {
        xrt_managed_drop(text);
        xrt_fatal_managed(xrt_exec_current(), managed, source);
    }

    HostPathRequest request = {xrt_host_io_policy(billing), xrt_execution_host_control()};
    bool changed = false;
    const XrOsIoStatus status = host_mutation_path((const XrtStringBacking *)text, &request, mode, &changed);
    xrt_managed_drop(text);
    if (xrt_host_io_withdrawn(status)) return false;
    if (status != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(status), source);
    return changed;
}

XR_FUNC bool xrt_host_chdir_bound(const XrtManagedHeader *path, const XrtValuePlan *type, uint32_t source) {
    return host_mutation_bound(path, type, NULL, source);
}

XR_FUNC bool xrt_host_chmod_bound(const XrtManagedHeader *path, const XrtValuePlan *type, int64_t mode, uint32_t source) {
    return host_mutation_bound(path, type, &mode, source);
}
