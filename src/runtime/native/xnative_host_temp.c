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
#include "xnative_place.h"
#include "xnative_string_backing.h"
#include "xnative_task_record.h"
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
    XrtPlace scratch;
    const XrtBackingTypes *types;
    const XrtBoundClass *path;
    bool (*current)(void *);
    void *context;
    XrtManagedStatus status;
    const XrtHostNullablePlaces *places;
    XrtPlaceStagedMove staged;
} TempPreparation;

static bool temp_owner_matches(const XrtManagedHeader *owner, const XrtBoundClass *path) {
    return path ? xrt_class_backing_matches(owner, path->plan) : xrt_backing_string_matches(owner);
}

static XrtManagedStatus temp_stage(const XrtHostNullablePlaces *places, const XrtBoundClass *path,
    bool present, XrtPlaceStagedMove *move) {
    XrtManagedStatus status = xrt_place_staged_move_begin(places->destination.frame,
        places->destination.slot, places->temporary.slot, move);
    if (status != XRT_MANAGED_OK) return status;
    const XrtManagedHeader *previous = *move->destination.owner, *candidate = *move->source.owner;
    if (previous == places->current && *places->tag == (previous != NULL) &&
        (present ? temp_owner_matches(candidate, path) : candidate == NULL)) return XRT_MANAGED_OK;
    (void)xrt_place_staged_move_end(move, NULL, false);
    return XRT_MANAGED_ARGUMENT;
}

static bool temp_current(void *context) {
    const TempPreparation *preparation = context;
    return !preparation->current || preparation->current(preparation->context);
}

static XrtManagedStatus temp_candidate(TempPreparation *p, const char *text, size_t length) {
    if (!p->path)
        return xrt_string_backing_create(p->scratch.frame, p->scratch.slot, p->types, text, length, 0);
    XrtManagedRoot *root = xrt_managed_frame_root(p->scratch.frame);
    XrtManagedFrame *factory = NULL;
    XrtManagedHeader *name = NULL;
    XrtManagedStatus status = xrt_managed_frame_enter(root, 1, &factory);
    if (status == XRT_MANAGED_OK) status = xrt_string_backing_create(factory, 0, p->types, text, length, 0);
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_take(factory, 0, &name);
    if (factory) {
        XrtManagedStatus left = xrt_managed_frame_leave(root, factory);
        if (status == XRT_MANAGED_OK) status = left;
    }
    if (status == XRT_MANAGED_OK)
        status = xrt_class_create(p->scratch.frame, p->scratch.slot, p->path->ops, &name);
    xrt_managed_drop(name);
    return status;
}

static XrOsIoStatus temp_prepare(void *context, const char *text, size_t length) {
    TempPreparation *p = context;
    if (p->staged.destination.owner) (void)xrt_place_staged_move_end(&p->staged, NULL, false);
    p->status = xrt_managed_slot_drop(p->scratch.frame, p->scratch.slot);
    if (p->status == XRT_MANAGED_OK)
        p->status = temp_candidate(p, text, length);
    if (p->status == XRT_MANAGED_OK && p->places)
        p->status = temp_stage(p->places, p->path, true, &p->staged);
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

static void temp_publish(const XrtHostNullablePlaces *places, const XrtBoundClass *path, XrOsFileTempOwner *owner,
    const XrOsIoPolicy *policy, bool created, XrtHostTempResult *result) {
    XrtPlaceStagedMove move = {0};
    result->managed = temp_stage(places, path, created, &move);
    if (result->managed != XRT_MANAGED_OK) return;
    if (created) {
        /* Kernel keep only closes its own handles and frees billed metadata.
         * Neither operation calls back into a Frame or managed value. */
        result->host = xr_os_io_temp_finish(policy, owner, true);
    }
    bool publish = result->host == XR_OS_IO_OK;
    XrtManagedHeader *retired = xrt_place_staged_move_end(&move, publish ? places->tag : NULL, created);
    result->present = publish && created;
    xrt_managed_drop(retired);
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

XR_FUNC XrtHostTempResult xrt_host_temp_publish(const XrtHostNullableSlots *output,
    const XrtManagedHeader *root, bool directory, const XrtBoundClass *path, bool (*current)(void *), void *context,
    uint32_t source_id, XrtHostTempRetry **retained) {
    if (!retained || *retained || !output || !xrt_backing_string_matches(root) || (path && !directory))
        return (XrtHostTempResult){.managed=XRT_MANAGED_ARGUMENT};
    XrOsFileTempMode mode = xr_os_io_temp_mode(directory);
    if (mode == XR_OS_TEMP_UNAVAILABLE) return (XrtHostTempResult){.host=XR_OS_IO_UNSUPPORTED};
    if (current && !current(context)) return (XrtHostTempResult){.host=XR_OS_IO_CANCELLED};

    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtManagedRoot *frame_root = xrt_native_values_existing_root(execution);
    if (!frame_root) return (XrtHostTempResult){.managed=XRT_MANAGED_ARGUMENT};
    XrtHostNullablePlaces places;
    XrtHostTempResult result = {.managed=xrt_host_nullable_prepare(output, frame_root, &places)};
    if (result.managed != XRT_MANAGED_OK) return result;
    if (places.current && !temp_owner_matches(places.current, path))
        return (XrtHostTempResult){.managed=XRT_MANAGED_ARGUMENT};

    XrtBillingOwner *billing = NULL;
    TempPreparation preparation = {.scratch=places.temporary,.path=path,.current=current,.context=context,
        .places=mode == XR_OS_TEMP_COMMIT_ON_CREATE ? &places : NULL};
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
    const XrtStringBacking *root_text = (const XrtStringBacking *)root;
    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const XrOsFileTempRequest request = {&policy,{root_text->bytes,root_text->length},&preparation,temp_current,temp_prepare};
    bool created = false;
    result.host = directory ? xr_os_io_temp_directory(&request, owner, &created) :
        xr_os_io_temp_file(&request, owner, &created);
    result.managed = preparation.status;
    if (mode == XR_OS_TEMP_COMMIT_ON_CREATE) {
        if (created) {
            /* The exact destination and result were admitted before mkdirat.
             * No cancellation or other check can revoke the committed path. */
            XrtManagedHeader *retired = xrt_place_staged_move_end(&preparation.staged, places.tag, true);
            xrt_managed_drop(retired);
            result.present = true;
            return result;
        }
        if (preparation.staged.destination.owner)
            (void)xrt_place_staged_move_end(&preparation.staged, NULL, false);
    } else if (result.host == XR_OS_IO_OK && !temp_current(&preparation)) result.host = XR_OS_IO_CANCELLED;
    if (result.host == XR_OS_IO_OK && !created)
        result.managed = xrt_managed_slot_drop(output->frame, output->temporary);
    if (result.host == XR_OS_IO_OK && result.managed == XRT_MANAGED_OK)
        temp_publish(&places, path, owner, &policy, created, &result);
    if (result.host != XR_OS_IO_OK || result.managed != XRT_MANAGED_OK) {
        XrtManagedStatus cleared = xrt_managed_slot_drop(output->frame, output->temporary);
        if (result.managed == XRT_MANAGED_OK) result.managed = cleared;
    }
    if (retry) {
        if (retry->owner.state) {
            result.rollback = xrt_host_temp_retry(&retry);
            *retained = retry;
        } else temp_retry_free(retry);
    }
    return result;
}

typedef struct TempCancellation {
    const XrtHostExecutionControl *host;
    bool (*current)(void *);
    void *context;
    uint32_t source;
    bool task_masked;
    XrtTaskResult task;
} TempCancellation;

static bool temp_execution_current(void *context) {
    TempCancellation *cancellation = context;
    if (!cancellation->task_masked && xrt_sched_cancel_due(xrt_execution_tasks()) &&
        xrt_native_task_take_cancel(cancellation->source, &cancellation->task)) return false;
    return (!cancellation->host || cancellation->host->current(cancellation->host->context)) &&
        (!cancellation->current || cancellation->current(cancellation->context));
}

XR_FUNC XrtHostTempResult xrt_execution_temp_result(const XrtHostNullableSlots *output,
    const XrtManagedHeader *root, bool directory, const XrtBoundClass *path, bool (*current)(void *), void *context,
    bool task_masked, uint32_t source_id) {
    XrtHostTempResult result = xrt_execution_receiving_admission(source_id);
    if (result.host != XR_OS_IO_OK || result.managed != XRT_MANAGED_OK) return result;
    XrtTempFailure failure = {.source_id=source_id};
    if (xr_os_io_temp_mode(directory) == XR_OS_TEMP_COMMIT_ON_CREATE) {
        TempCancellation cancellation = {.host=xrt_execution_host_control(), .current=current,
            .context=context, .source=source_id, .task_masked=task_masked};
        failure.result = xrt_host_temp_publish(output, root, directory, path, temp_execution_current,
            &cancellation, source_id, &failure.owner);
        if (failure.result.present) return failure.result;
        if (cancellation.task.kind == XRT_TASK_CANCELLED)
            xrt_native_task_check_result(cancellation.task, source_id);
        if (failure.result.host == XR_OS_IO_CANCELLED)
            xrt_value_failure(XR_XIR_VALUE_CANCELLED, source_id);
    } else {
        failure.result = xrt_host_temp_publish(output, root, directory, path, current, context, source_id,
            &failure.owner);
    }
    if (failure.owner) xrt_execution_temp_failure_take(&failure);
    return failure.result;
}
