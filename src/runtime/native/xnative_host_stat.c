/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_stat.c - Query a filesystem snapshot before publishing it
 */
#include "xray_native_entries.h"
#include "xnative_host_stat.h"
#include "xnative_array_backing.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_string_backing.h"
#include "xnative_status.h"
#include "xnative_values.h"
#include "base/xchecks.h"
#include "xray_native_values.h"

typedef struct HostStatPolicy {
    XrOsIoPolicy billed;
    const XrtHostStatQuery *query;
} HostStatPolicy;

static XrOsIoStatus host_stat_allocate(void *context, size_t size, void **output) {
    const HostStatPolicy *policy = context;
    return policy->billed.alloc(policy->billed.context, size, output);
}

static void host_stat_free(void *context, void *memory) {
    const HostStatPolicy *policy = context;
    policy->billed.free(policy->billed.context, memory);
}

static bool host_stat_current(void *context) {
    const XrtHostStatQuery *query = ((const HostStatPolicy *)context)->query;
    return query->current(query->context);
}

XR_FUNC XrOsIoStatus xrt_host_stat_query(const XrtHostStatQuery *query, const XrtManagedHeader *path,
    XrOsFileMetadata *output) {
    if (!query || !query->billing || !query->owner || query->owner->handle || !output ||
        !xrt_backing_string_matches(path)) return XR_OS_IO_BAD_ARGUMENT;
    const XrtStringBacking *text = (const XrtStringBacking *)path;
    HostStatPolicy context = {xrt_host_io_policy(query->billing), query};
    const XrOsIoPolicy policy = {&context, host_stat_allocate, host_stat_free};
    return xr_os_io_file_metadata(&policy, text->bytes, text->length,
        query->current ? host_stat_current : NULL, query->owner, output);
}

/* The numbers of one existing path, in the order the io library reads them.
 * An account the platform does not report is -1. */
XRAY_API XrtManagedHeader *xrt_io_stat(const XrtStringBacking *path, uint32_t source_id) {
    XRT_PROVEN(path && xrt_backing_string_matches(&path->managed), "a metadata query reads a String path");
    if (!xrt_host_io_begin(path->bytes, path->length)) return NULL;
    XrtValueRoot *root = xrt_value_root_current(source_id);
    XrtHostStatQuery query = {0};
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus managed = xrt_native_values_stat_prepare(root, &query.billing, &query.owner);
    if (managed == XRT_MANAGED_OK) managed = xrt_native_values_backings(root, &types);
    if (managed != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), managed, source_id);
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control) {
        query.current = control->current;
        query.context = control->context;
    }
    XrOsFileMetadata found;
    XrOsIoStatus host = xrt_host_stat_query(&query, &path->managed, &found);
    if (host == XR_OS_IO_OK && control && !control->current(control->context)) host = XR_OS_IO_CANCELLED;
    if (xrt_host_io_withdrawn(host)) return NULL;
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source_id);
    XR_CHECK(!query.owner->handle, "a metadata query closes its handle before it answers");
    if (!found.present) return NULL;
    const int64_t numbers[] = {found.size, found.mode, found.mtime, found.atime, found.ctime,
        found.uid.present ? found.uid.value : -1, found.gid.present ? found.gid.value : -1,
        found.is_file, found.is_dir, found.is_symlink, found.device, found.inode};
    const size_t count = sizeof(numbers) / sizeof(numbers[0]);
    XrtManagedHeader *made = NULL;
    managed = xrt_array_backing_i64_create(types, numbers, count, count, &made);
    if (managed != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), managed, source_id);
    return made;
}
