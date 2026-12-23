/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_temp.c - Prepare a managed result before exclusive creation
 */
#include "xray_native_entries.h"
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
    bool (*current)(void *);
    void *context;
    XrtManagedStatus status;
} TempPreparation;

static bool temp_current(void *context) {
    const TempPreparation *preparation = context;
    return !preparation->current || preparation->current(preparation->context);
}

static XrOsIoStatus temp_prepare(void *context, const char *text, size_t length) {
    TempPreparation *p = context;
    /* Each candidate name replaces the result prepared for the previous one. */
    xrt_managed_drop(p->made);
    p->made = NULL;
    p->status = xrt_string_backing_create(p->types, text, length, 0, &p->made);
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
    bool (*current)(void *), void *context, uint32_t source_id, XrtHostTempRetry **retained,
    XrtManagedHeader **empty) {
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
    TempPreparation preparation = {.current=current,.context=context};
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
            XRT_PROVEN(preparation.made, "a committed path has its prepared result");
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
        if (result.host == XR_OS_IO_OK) {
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
    const XrtManagedHeader *root, bool directory, bool (*current)(void *), void *context,
    uint32_t source_id, XrtManagedHeader **empty) {
    XrtHostTempRetry *retry = NULL;
    XrtHostTempResult result = xrt_host_temp_publish(root, directory, current, context, source_id, &retry, empty);
    /* On an unresolved rollback the process still owns the directory handle.
     * A host must never receive it as a recoverable guest outcome. */
    if (retry) xrt_fatal_temp(exec, source_id);
    return result;
}

static XrtManagedHeader *host_temp_path(const XrtStringBacking *root, bool directory, uint32_t source_id) {
    XrtExec *exec = xrt_exec_current();
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    XrtManagedHeader *made = NULL;
    const XrtHostTempResult result = xrt_execution_temp_result(exec, &root->managed, directory,
        control ? control->current : NULL, control ? control->context : NULL, source_id, &made);
    if (result.managed != XRT_MANAGED_OK) xrt_fatal_managed(exec, result.managed, source_id);
    if (result.host == XR_OS_IO_UNSUPPORTED) xrt_fatal_status(exec, XR_XIR_VALUE_UNSUPPORTED, source_id);
    if (result.host != XR_OS_IO_OK && !xrt_host_io_withdrawn(result.host))
        xrt_fatal_status(exec, xrt_host_io_failure(result.host), source_id);
    return made;
}

XRAY_API XrtManagedHeader *xrt_io_temp_directory(const XrtStringBacking *root, uint32_t source_id) {
    return host_temp_path(root, true, source_id);
}

XRAY_API XrtManagedHeader *xrt_io_temp_file(const XrtStringBacking *root, uint32_t source_id) {
    return host_temp_path(root, false, source_id);
}
