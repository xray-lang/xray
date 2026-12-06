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
#include "base/xchecks.h"

/* Retries form a chain when tasks of one execution fail their rollbacks at
 * once: the execution's receiver takes the first, the others follow it. */
struct XrtHostTempRetry {
    XrtBillingOwner *billing;
    XrOsFileTempOwner owner;
    XrtHostTempRetry *next;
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
    /* Each candidate name replaces the String prepared for the previous one. */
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
    XrOsIoStatus first = XR_OS_IO_OK;
    XrtHostTempRetry **link = retained;
    while (*link) {
        XrtHostTempRetry *retry = *link;
        const XrOsIoPolicy policy = xrt_host_io_policy(retry->billing);
        XrOsIoStatus status = xr_os_io_temp_finish(&policy, &retry->owner, false);
        if (status == XR_OS_IO_OK) {
            *link = retry->next;
            temp_retry_free(retry);
        } else {
            if (first == XR_OS_IO_OK) first = status;
            link = &retry->next;
        }
    }
    return first;
}
XR_FUNC void xrt_host_temp_chain(XrtHostTempRetry **head, XrtHostTempRetry *more) {
    XR_CHECK(head, "a retry chain has a head slot");
    while (*head) head = &(*head)->next;
    *head = more;
}

XR_FUNC XrtHostTempResult xrt_host_temp_publish(const XrtManagedHeader *root, bool directory,
    bool (*current)(void *), void *context, uint32_t source_id, XrtHostTempRetry **retained,
    XrtManagedHeader **empty) {
    XRT_PROVEN(retained && !*retained && empty && !*empty && xrt_backing_string_matches(root),
        "a temporary path is made under a String root into empty outputs");
    if (!xr_os_io_temp_available()) return (XrtHostTempResult){.host=XR_OS_IO_UNSUPPORTED};
    if (current && !current(context)) return (XrtHostTempResult){.host=XR_OS_IO_CANCELLED};

    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtHostTempResult result = {0};
    XrtBillingOwner *billing = NULL;
    TempPreparation preparation = {.current=current,.context=context};
    result.managed = xrt_native_values_prepare(execution, &billing);
    if (result.managed == XRT_MANAGED_OK)
        result.managed = xrt_native_values_backings(execution, &preparation.types);
    if (result.managed != XRT_MANAGED_OK) return result;
    if (!xrt_billing_owner_retain(billing)) return (XrtHostTempResult){.managed=XRT_MANAGED_REFCOUNT};
    void *memory = NULL;
    result.managed = xrt_managed_metadata_allocate(billing, sizeof(XrtHostTempRetry), &memory);
    if (result.managed != XRT_MANAGED_OK) {
        xrt_billing_owner_drop(billing);
        return result;
    }
    XrtHostTempRetry *retry = memory;
    *retry = (XrtHostTempRetry){.billing=billing};
    const XrtStringBacking *path = (const XrtStringBacking *)root;
    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const XrOsFileTempRequest request = {&policy,{path->bytes,path->length},&preparation,temp_current,temp_prepare};
    bool created = false;
    result.host = directory ? xr_os_io_temp_directory(&request, &retry->owner, &created) :
        xr_os_io_temp_file(&request, &retry->owner, &created);
    result.managed = preparation.status;
    if (result.host == XR_OS_IO_OK && !temp_current(&preparation)) result.host = XR_OS_IO_CANCELLED;
    if (result.host == XR_OS_IO_OK && result.managed == XRT_MANAGED_OK && created) {
        /* The execution constructs the default billing allocator. Kernel keep
         * only closes its own handles and frees raw billed metadata. Neither
         * operation calls back into a managed value. */
        result.host = xr_os_io_temp_finish(&policy, &retry->owner, true);
        if (result.host == XR_OS_IO_OK && xrt_backing_string_matches(preparation.made)) {
            *empty = preparation.made;
            preparation.made = NULL;
            result.present = true;
        }
    }
    xrt_managed_drop(preparation.made);
    if (retry->owner.state) {
        result.rollback = xrt_host_temp_retry(&retry);
        *retained = retry;
    } else temp_retry_free(retry);
    return result;
}

XR_FUNC XrtHostTempResult xrt_execution_temp_result(XrtExec *exec,
    const XrtManagedHeader *root, bool directory, bool (*current)(void *), void *context,
    uint32_t source_id, XrtManagedHeader **empty) {
    XrtHostTempResult result = xrt_execution_receiving_admission(source_id);
    if (result.host != XR_OS_IO_OK || result.managed != XRT_MANAGED_OK) return result;
    XrtTempFailure failure = {.source_id=source_id};
    failure.result = xrt_host_temp_publish(root, directory, current, context, source_id,
        &failure.owner, empty);
    if (failure.owner) (void)xrt_fail_temp_take(exec, &failure);
    return failure.result;
}
