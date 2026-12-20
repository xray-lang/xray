/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_temp.c - Prepare a managed result before exclusive creation
 */
#include "xnative_host_temp.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "base/xchecks.h"

struct XrtHostTempRetry {
    XrtBillingOwner *billing;
    XrOsFileTempOwner owner;
};
typedef struct TempPreparation {
    XrtManagedHeader *made;
    const XrtBackingTypes *types;
    const XrtBoundClass *path;
    bool (*current)(void *);
    void *context;
    XrtManagedStatus status;
} TempPreparation;

static bool temp_owner_matches(const XrtManagedHeader *owner, const XrtBoundClass *path) {
    return path ? xrt_class_backing_matches(owner, path->plan) : xrt_backing_string_matches(owner);
}

static bool temp_current(void *context) {
    const TempPreparation *preparation = context;
    return !preparation->current || preparation->current(preparation->context);
}

/* A path class wraps the created name in its single String field. */
static XrtManagedStatus temp_candidate(TempPreparation *p, const char *text, size_t length) {
    XrtManagedHeader *name = NULL;
    XrtManagedStatus status = xrt_string_backing_create(p->types, text, length, 0, &name);
    if (status != XRT_MANAGED_OK || !p->path) {
        p->made = name;
        return status;
    }
    status = xrt_class_create(p->path->ops, &name, &p->made);
    xrt_managed_drop(name);
    return status;
}

static XrOsIoStatus temp_prepare(void *context, const char *text, size_t length) {
    TempPreparation *p = context;
    /* Each candidate name replaces the result prepared for the previous one. */
    xrt_managed_drop(p->made);
    p->made = NULL;
    p->status = temp_candidate(p, text, length);
    switch (p->status) {
    case XRT_MANAGED_OK: return XR_OS_IO_OK;
    case XRT_MANAGED_LIMIT: return XR_OS_IO_MEMORY_LIMIT;
    case XRT_MANAGED_OOM: return XR_OS_IO_OUT_OF_MEMORY;
    case XRT_MANAGED_OVERFLOW: return XR_OS_IO_OVERFLOW;
    default: return XR_OS_IO_BAD_ARGUMENT;
    }
}

static void temp_retry_free(XrtHostTempRetry *retry) {
    XrtBillingOwner *billing = retry->billing;
    xrt_managed_metadata_free(billing, retry, sizeof(*retry));
    xrt_billing_owner_drop(billing);
}

XR_FUNC XrOsIoStatus xrt_host_temp_retry(XrtHostTempRetry **retained) {
    if (!retained) return XR_OS_IO_BAD_ARGUMENT;
    XrtHostTempRetry *retry = *retained;
    if (!retry) return XR_OS_IO_OK;
    const XrOsIoPolicy policy = xrt_host_io_policy(retry->billing);
    XrOsIoStatus status = xr_os_io_temp_finish(&policy, &retry->owner, false);
    if (status == XR_OS_IO_OK) {
        *retained = NULL;
        temp_retry_free(retry);
    }
    return status;
}

static XrtManagedStatus temp_retry_prepare(XrtBillingOwner *billing, XrtHostTempRetry **output) {
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    void *memory = NULL;
    XrtManagedStatus status = xrt_managed_metadata_allocate(billing, sizeof(XrtHostTempRetry), &memory);
    if (status != XRT_MANAGED_OK) xrt_billing_owner_drop(billing);
    else {
        XrtHostTempRetry *retry = memory;
        *retry = (XrtHostTempRetry){.billing=billing};
        *output = retry;
    }
    return status;
}

XR_FUNC XrtHostTempResult xrt_host_temp_publish(const XrtManagedHeader *root, bool directory,
    const XrtBoundClass *path, bool (*current)(void *), void *context, uint32_t source_id,
    XrtHostTempRetry **retained, XrtManagedHeader **empty) {
    /* Refuse an occupied destination before creating a file or assuming
     * any rollback obligation. Neither caller-owned output may be lost. */
    XRT_PROVEN(retained && empty, "a temporary creation has both output addresses");
    if (*retained || *empty) return (XrtHostTempResult){.managed=XRT_MANAGED_ARGUMENT};
    XRT_PROVEN(xrt_backing_string_matches(root), "a temporary path is made under a String root");
    XrOsFileTempMode mode = xr_os_io_temp_mode(directory);
    const XrtStringBacking *root_text = (const XrtStringBacking *)root;
    if (!xrt_host_io_begin(root_text->bytes, root_text->length)) return (XrtHostTempResult){0};
    if (mode == XR_OS_TEMP_UNAVAILABLE) {
        xr_io_refuse(XR_IO_NOT_SUPPORTED);
        return (XrtHostTempResult){0};
    }
    if (current && !current(context)) return (XrtHostTempResult){.host=XR_OS_IO_CANCELLED};

    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtHostTempResult result = {0};
    XrtBillingOwner *billing = NULL;
    TempPreparation preparation = {.path=path,.current=current,.context=context};
    result.managed = xrt_native_values_prepare(execution, &billing);
    if (result.managed == XRT_MANAGED_OK)
        result.managed = xrt_native_values_backings(execution, &preparation.types);
    if (result.managed != XRT_MANAGED_OK) return result;
    XrtHostTempRetry *retry = NULL;
    XrOsFileTempOwner inline_owner = {0};
    if (mode == XR_OS_TEMP_OWNED) {
        result.managed = temp_retry_prepare(billing, &retry);
        if (result.managed != XRT_MANAGED_OK) return result;
    }
    XrOsFileTempOwner *owner = retry ? &retry->owner : &inline_owner;
    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const XrOsFileTempRequest request = {&policy,{root_text->bytes,root_text->length},&preparation,temp_current,temp_prepare};
    bool created = false;
    result.host = directory ? xr_os_io_temp_directory(&request, owner, &created) :
        xr_os_io_temp_file(&request, owner, &created);
    result.managed = preparation.status;
    if (mode == XR_OS_TEMP_COMMIT_ON_CREATE) {
        if (created) {
            /* The result was made before exclusive creation and handing it
             * over cannot fail. No cancellation or other check can revoke the
             * committed path. */
            XRT_PROVEN(temp_owner_matches(preparation.made, path), "a committed path has its prepared result");
            *empty = preparation.made;
            result.present = true;
            return result;
        }
    } else if (result.host == XR_OS_IO_OK && !temp_current(&preparation)) result.host = XR_OS_IO_CANCELLED;
    if (result.host == XR_OS_IO_OK && result.managed == XRT_MANAGED_OK && created) {
        /* The execution constructs the default billing allocator. Kernel keep
         * only closes its own handles and frees raw billed metadata. Neither
         * operation calls back into a managed value. */
        result.host = xr_os_io_temp_finish(&policy, owner, true);
        if (result.host == XR_OS_IO_OK && temp_owner_matches(preparation.made, path)) {
            *empty = preparation.made;
            preparation.made = NULL;
            result.present = true;
        }
    }
    xrt_managed_drop(preparation.made);
    if (retry) {
        if (retry->owner.state) {
            result.rollback = xrt_host_temp_retry(&retry);
            *retained = retry;
        } else temp_retry_free(retry);
    }
    return result;
}

XR_FUNC XrtHostTempResult xrt_execution_temp_result(XrtExec *exec,
    const XrtManagedHeader *root, bool directory, const XrtBoundClass *path, bool (*current)(void *), void *context,
    uint32_t source_id, XrtManagedHeader **empty) {
    if (!xrt_execution_has_host_text(source_id)) return (XrtHostTempResult){.host=XR_OS_IO_UNSUPPORTED};
    XrtHostTempRetry *retry = NULL;
    XrtHostTempResult result = xrt_host_temp_publish(root, directory, path, current, context, source_id,
        &retry, empty);
    /* On an unresolved rollback the process still owns the directory handle.
     * A host must never receive it as a recoverable guest outcome. */
    if (retry) xrt_fatal_temp(exec, source_id);
    if (result.host == XR_OS_IO_CANCELLED) (void)xrt_fail_cancel(exec, source_id);
    return result;
}

XR_FUNC XrtStatus xrt_execution_temp_path(XrtExec *exec, const XrtManagedHeader *root, bool directory,
    const XrtBoundClass *path, uint32_t source, XrtManagedHeader **empty) {
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    XrtHostTempResult result = xrt_execution_temp_result(exec, root, directory, path,
        control ? control->current : NULL, control ? control->context : NULL, source, empty);
    /* A cancelled publication already installed its cancellation record. */
    if (exec->status != XRT_STATUS_OK) return exec->status;
    if (result.managed != XRT_MANAGED_OK) xrt_fatal_managed(exec, result.managed, source);
    /* A missing receiver and a transport allocation failure cannot promise
     * an empty optional. Only an ordinary host refusal yields None. */
    if (result.host == XR_OS_IO_UNSUPPORTED) xrt_fatal_status(exec, XR_XIR_VALUE_UNSUPPORTED, source);
    if (result.host != XR_OS_IO_OK)
        xrt_fatal_status(exec, xrt_host_io_failure(result.host), source);
    return XRT_STATUS_OK;
}
