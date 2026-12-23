/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_directory.c - Directory tokens owned by one execution root
 */
#include "xray_native_entries.h"
#include "xnative_host_directory.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_managed.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_values.h"
#include "base/xchecks.h"
#include "base/xplatform.h"
#include "xray_native_values.h"

struct XrtHostDirectory {
    XrtHostDirectory *next;
    XrOsDirectoryOwner owner;
    int64_t token;
    bool busy;
};

static void directories_lock(XrtHostDirectories *list) {
    xr_lock_acquire(&list->lock);
}
static void directories_unlock(XrtHostDirectories *list) {
    xr_lock_release(&list->lock);
}

/* Marks the idle cursor named by token busy for its caller, who then owns
 * it until it clears the mark. */
static XrtHostDirectory *directory_claim(XrtHostDirectories *list, int64_t token) {
    directories_lock(list);
    XrtHostDirectory *entry = list->first;
    while (entry && entry->token != token) entry = entry->next;
    if (entry && entry->busy) entry = NULL;
    if (entry) entry->busy = true;
    directories_unlock(list);
    return entry;
}
static void directory_release(XrtHostDirectories *list, XrtHostDirectory *entry) {
    directories_lock(list);
    entry->busy = false;
    directories_unlock(list);
}

static void directory_dispose(XrtHostDirectories *list, XrtHostDirectory *entry,
    const XrOsIoPolicy *policy) {
    XR_CHECK(entry->busy && !entry->owner.state, "only a consumed directory can leave its root");
    directories_lock(list);
    XrtHostDirectory **link = &list->first;
    while (*link != entry) {
        XR_CHECK(*link, "a busy directory remains registered in its root");
        link = &(*link)->next;
    }
    *link = entry->next;
    directories_unlock(list);
    policy->free(policy->context, entry);
}

typedef struct DirectoryClose {
    XrOsIoStatus status;
    bool consumed;
} DirectoryClose;

static DirectoryClose directory_close_owned(XrtHostDirectories *list, XrtHostDirectory *entry,
    XrtBillingOwner *billing, const XrOsIoPolicy *policy) {
    XR_CHECK(entry->busy, "a directory close owns the cursor until the provider returns");
    void *state = entry->owner.state;
    bool registered = state != NULL;
    XrOsIoStatus status = xr_os_io_directory_close(&entry->owner);
    bool consumed = entry->owner.state == NULL;
    XR_CHECK(consumed || (status != XR_OS_IO_OK && entry->owner.state == state),
        "a retained cursor requires a close error and its original owner");
    if (consumed) {
        if (registered) xrt_billing_finalizer_unregister(billing);
        directory_dispose(list, entry, policy);
    } else directory_release(list, entry);
    return (DirectoryClose){status, consumed};
}

#if defined(XR_OS_WINDOWS) || defined(XR_OS_LINUX) || defined(XR_OS_MACOS)
static XrOsIoStatus directory_billing_status(XrtManagedStatus status) {
    switch (status) {
    case XRT_MANAGED_LIMIT: return XR_OS_IO_MEMORY_LIMIT;
    case XRT_MANAGED_OOM: return XR_OS_IO_OUT_OF_MEMORY;
    case XRT_MANAGED_OVERFLOW: return XR_OS_IO_OVERFLOW;
    default: return XR_OS_IO_BAD_ARGUMENT;
    }
}
#endif

XR_FUNC XrOsIoStatus xrt_host_directory_open(XrOsPathSpan path, int64_t *token) {
    XrtValueRoot *root = xrt_value_root_active();
    if (!root || root->implicit || !path.text || !token) return XR_OS_IO_BAD_ARGUMENT;
    if (!xrt_host_io_begin(path.text, path.length)) {
        *token = 0;
        return XR_OS_IO_OK;
    }
#if defined(XR_OS_WINDOWS) || defined(XR_OS_LINUX) || defined(XR_OS_MACOS)
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    if (control && !control->current(control->context)) return XR_OS_IO_CANCELLED;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus prepared = xrt_native_values_prepare(root, &billing);
    if (prepared != XRT_MANAGED_OK) return directory_billing_status(prepared);
    XrtHostDirectories *list = xrt_native_values_directories(root, NULL);
    XR_CHECK(list, "a prepared explicit root supplies its own cursor list");
    int64_t reserved = xrt_host_token_reserve(1);
    if (!reserved) return XR_OS_IO_OVERFLOW;

    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    void *memory = NULL;
    XrOsIoStatus status = policy.alloc(policy.context, sizeof(XrtHostDirectory), &memory);
    if (status != XR_OS_IO_OK) return status;
    /* Registered busy before the host opens it, so that a drain never
     * misses the handle; no lookup finds it until it has its token. */
    XrtHostDirectory *entry = memory;
    *entry = (XrtHostDirectory){.busy=true};
    directories_lock(list);
    entry->next = list->first;
    list->first = entry;
    directories_unlock(list);

    /* A failed open may transfer a real, unpublished owner to retirement. */
    XrOsDirectoryRequest request = {.policy=&policy, .path=path,
        .context=control ? control->context : NULL, .current=control ? control->current : NULL};
    bool opened = false;
    status = xr_os_io_directory_open(&request, &entry->owner, &opened);
    if (entry->owner.state) xrt_billing_finalizer_register(billing);
    XR_CHECK(status != XR_OS_IO_OK || opened == (entry->owner.state != NULL),
        "an ordinary open result agrees with its owned cursor");
    if (status == XR_OS_IO_OK && control && !control->current(control->context)) status = XR_OS_IO_CANCELLED;
    if (status == XR_OS_IO_OK && opened) {
        directories_lock(list);
        entry->token = reserved;
        entry->busy = false;
        directories_unlock(list);
        *token = reserved;
        return XR_OS_IO_OK;
    }
    if (!entry->owner.state) directory_dispose(list, entry, &policy);
    else directory_release(list, entry);
    if (status == XR_OS_IO_OK) *token = 0;
    return status;
#else
    return XR_OS_IO_UNSUPPORTED;
#endif
}

XR_FUNC XrOsIoStatus xrt_host_directory_close(int64_t token, bool *closed) {
    if (!closed || token <= 0) return XR_OS_IO_BAD_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    XrtHostDirectories *list = xrt_native_values_directories(xrt_value_root_active(), &billing);
    if (!list) return XR_OS_IO_BAD_ARGUMENT;
    /* Host callbacks may change other entries. Only the busy owner and the
     * root's list stay live across those calls. */
    XrtHostDirectory *entry = directory_claim(list, token);
    if (!entry) return XR_OS_IO_BAD_ARGUMENT;
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    DirectoryClose result = directory_close_owned(list, entry, billing, &policy);
    *closed = result.status == XR_OS_IO_OK;
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xrt_host_directory_next(int64_t token, XrtHostDirectoryName *output) {
    XrtValueRoot *root = xrt_value_root_active();
    if (!root || root->implicit || token <= 0 || !output || output->text.bytes ||
        output->text.length || output->billing) return XR_OS_IO_BAD_ARGUMENT;
    xr_io_refuse(XR_IO_DONE);
#if defined(XR_OS_WINDOWS) || defined(XR_OS_LINUX) || defined(XR_OS_MACOS)
    XrtBillingOwner *billing = NULL;
    XrtHostDirectories *list = xrt_native_values_directories(root, &billing);
    if (!list) return XR_OS_IO_BAD_ARGUMENT;
    XrtHostDirectory *entry = directory_claim(list, token);
    if (!entry) return XR_OS_IO_BAD_ARGUMENT;

    /* Establish the new name's allocator lifetime before consuming an entry.
     * The provider commits the cursor only after producing an owned name. */
    if (!xrt_billing_owner_retain(billing)) {
        directory_release(list, entry);
        return XR_OS_IO_OVERFLOW;
    }
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    XrOsDirectoryText text = {0};
    XrOsIoStatus status = xr_os_io_directory_next(&entry->owner,
        control ? control->context : NULL, control ? control->current : NULL, &text);
    /* The provider checks names before publishing and caches actual EOF.
     * Observe request cancellation after the last system query as well. */
    if (status == XR_OS_IO_END && control && !control->current(control->context))
        status = XR_OS_IO_CANCELLED;
    directory_release(list, entry);
    if (status == XR_OS_IO_OK) *output = (XrtHostDirectoryName){.text=text, .billing=billing};
    else xrt_billing_owner_drop(billing);
    return status;
#else
    return XR_OS_IO_UNSUPPORTED;
#endif
}

XR_FUNC void xrt_host_directory_name_drop(XrtHostDirectoryName *name) {
    if (!name || !name->billing) return;
    XrtHostDirectoryName owned = *name;
    *name = (XrtHostDirectoryName){0};
    XrOsIoPolicy policy = xrt_host_io_policy(owned.billing);
    policy.free(policy.context, owned.text.bytes);
    xrt_billing_owner_drop(owned.billing);
}

XR_FUNC XrOsIoStatus xrt_host_directory_drain(XrtHostDirectories *list, XrtBillingOwner *billing) {
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    XrOsIoStatus status = XR_OS_IO_OK;
    while (list->first) {
        XrtHostDirectory *entry = list->first;
        if (entry->busy) return status == XR_OS_IO_OK ? XR_OS_IO_BAD_ARGUMENT : status;
        entry->busy = true;
        DirectoryClose result = directory_close_owned(list, entry, billing, &policy);
        if (status == XR_OS_IO_OK) status = result.status;
        if (!result.consumed) break;
    }
    return status;
}

XRAY_API int64_t xrt_io_directory_open(const XrtStringBacking *path, uint32_t source_id) {
    XRT_PROVEN(path && xrt_backing_string_matches(&path->managed), "a directory opens at a String path");
    int64_t token = 0;
    const XrOsIoStatus status = xrt_host_directory_open((XrOsPathSpan){path->bytes, path->length}, &token);
    if (status != XR_OS_IO_OK && !xrt_host_io_withdrawn(status))
        xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(status), source_id);
    return token;
}

/* A refused read answers no name and records its reason; the end of the
 * directory records none. */
XRAY_API XrtManagedHeader *xrt_io_directory_next(int64_t cursor, uint32_t source_id) {
    const XrtHostValues values = xrt_host_values(source_id);
    XrtHostDirectoryName name = {0};
    const XrOsIoStatus host = xrt_host_directory_next(cursor, &name);
    if (host == XR_OS_IO_END || host == XR_OS_IO_IO || xrt_host_io_withdrawn(host)) return NULL;
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source_id);
    XrtManagedHeader *made = NULL;
    const XrtManagedStatus status = xrt_string_backing_create(values.types, name.text.bytes, name.text.length, 0, &made);
    xrt_host_directory_name_drop(&name);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source_id);
    return made;
}

XRAY_API bool xrt_io_directory_close(int64_t cursor, uint32_t source_id) {
    bool closed = false;
    const XrOsIoStatus status = xrt_host_directory_close(cursor, &closed);
    if (status != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(status), source_id);
    return closed;
}
