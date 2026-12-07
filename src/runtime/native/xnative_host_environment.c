/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_environment.c - Publish owned environment and account text
 */
#include "xnative_host_environment.h"
#include "xnative_array_backing.h"
#include "xnative_array_ops.h"
#include "xnative_blocking.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_string_backing.h"
#include "xnative_task_record.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "os/os_proc.h"
#include "shared/xnative_host_leaf.h"
#include <string.h>

static XrOsIoStatus host_string_lookup(const XrOsIoPolicy *policy, uint32_t callable,
    const XrtStringBacking *name, uint32_t source, char **scratch) {
    if (callable == XR_NATIVE_CALLABLE_OS_GETENV) {
        /* getenv observes the terminated prefix of its String key. */
        const char *key = name->bytes;
        return !*key || strchr(key, '=') ? XR_OS_IO_NOT_FOUND :
            xr_os_io_environment_get(policy, key, scratch);
    }
    const bool username = callable == XR_NATIVE_CALLABLE_OS_SYSTEM_USERNAME;
    XrtBlockingCall call = {.operation=username ? "os.username" : "os.homedir", .source_id=source};
    xrt_blocking_enter(&call);
    XrOsIoStatus result = username ? xr_os_io_system_username(policy, scratch) :
        xr_os_io_system_homedir(policy, scratch);
    xrt_blocking_leave(&call);
    return result;
}

static bool host_optional_string_admits(uint32_t callable, const XrtManagedHeader *name) {
    return xr_native_host_shape(callable) == XR_NATIVE_HOST_OPTIONAL_STRING_QUERY &&
        (callable == XR_NATIVE_CALLABLE_OS_GETENV ? xrt_backing_string_matches(name) : name == NULL);
}

XR_FUNC XrtHostStringLookup xrt_host_optional_string_read(XrtManagedFrame *frame, size_t slot,
    XrtBillingOwner *billing, const XrtBackingTypes *types, uint32_t callable,
    const XrtManagedHeader *name, uint32_t source) {
    if (!billing || !types || !types->string || !host_optional_string_admits(callable, name))
        return (XrtHostStringLookup){.managed=XRT_MANAGED_ARGUMENT};
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    char *scratch = NULL;
    XrtHostStringLookup result = {.host=host_string_lookup(&policy, callable,
        (const XrtStringBacking *)name, source, &scratch)};
    if (result.host != XR_OS_IO_OK) {
        if (result.host == XR_OS_IO_NOT_FOUND) result.host = XR_OS_IO_OK;
        return result;
    }
    XR_CHECK(scratch, "a successful host lookup owns its terminated UTF-8 result");
    result.managed = xrt_string_backing_create(frame, slot, types, scratch, strlen(scratch), 0);
    policy.free(policy.context, scratch);
    result.present = result.managed == XRT_MANAGED_OK;
    return result;
}

XR_FUNC XrtHostStringLookup xrt_host_optional_string_publish(const XrtHostNullableSlots *output,
    uint32_t callable, const XrtManagedHeader *name, uint32_t source_id) {
    if (!host_optional_string_admits(callable, name))
        return (XrtHostStringLookup){.managed=XRT_MANAGED_ARGUMENT};
    XrtHostNullablePlaces places;
    XrtManagedStatus status = xrt_host_nullable_prepare(output, xrt_native_managed_root(source_id), &places);
    if (status != XRT_MANAGED_OK) return (XrtHostStringLookup){.managed=status};
    if (places.current && !xrt_backing_string_matches(places.current))
        return (XrtHostStringLookup){.managed=XRT_MANAGED_ARGUMENT};

    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_prepare(execution, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(execution, &types);
    if (status != XRT_MANAGED_OK) return (XrtHostStringLookup){.managed=status};

    const XrtHostExecutionControl *control = callable == XR_NATIVE_CALLABLE_OS_GETENV ?
        NULL : xrt_execution_host_control();
    if (control && !control->current(control->context))
        return (XrtHostStringLookup){.host=XR_OS_IO_CANCELLED};
    XrtHostStringLookup result = xrt_host_optional_string_read(places.temporary.frame, places.temporary.slot,
        billing, types, callable, name, source_id);
    if (result.managed != XRT_MANAGED_OK || result.host != XR_OS_IO_OK) return result;
    if (control && !control->current(control->context)) {
        if (result.present)
            XR_CHECK(xrt_managed_slot_drop(places.temporary.frame, places.temporary.slot) == XRT_MANAGED_OK,
                "a cancelled lookup drops its unpublished String");
        return (XrtHostStringLookup){.host=XR_OS_IO_CANCELLED};
    }
    XR_CHECK(xrt_host_nullable_publish(&places, result.present) == XRT_MANAGED_OK,
        "host lookup keeps its preflighted nullable home");
    return result;
}

/* The provider borrows this query during the synchronous edit only. Its policy
 * context belongs to the billing owner; cancellation belongs to the active call. */
static bool host_environment_current(void *billing) {
    (void)billing;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    return !control || control->current(control->context);
}

XRAY_API bool xrt_native_host_environment_edit(uint32_t callable, const XrtManagedHeader *name,
    const XrtManagedHeader *value, uint32_t source) {
    const uint32_t arity = xr_native_host_environment_edit_arity(callable);
    if (!arity || !xrt_backing_string_matches(name) ||
        (arity == 2 ? !xrt_backing_string_matches(value) : value != NULL))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);

    XrtValueRoot *execution = xrt_value_root_current(source);
    const XrtStringBacking *key = (const XrtStringBacking *)name;
    const XrtStringBacking *text = (const XrtStringBacking *)value;
    if (!key->length || memchr(key->bytes, '=', key->length) || memchr(key->bytes, 0, key->length) ||
        (text && memchr(text->bytes, 0, text->length))) return false;

    XrtBillingOwner *billing = NULL;
    XrtManagedStatus managed = xrt_native_values_prepare(execution, &billing);
    if (managed != XRT_MANAGED_OK) xrt_native_managed_failure(managed, source);

    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    bool applied = false;
    const XrOsIoStatus host = xr_os_io_environment_set(&policy, key->bytes, text ? text->bytes : NULL,
        host_environment_current, &applied);
    if (host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(host), source);
    return applied;
}

enum { ENVIRONMENT_ARRAY, ENVIRONMENT_ENTRY, ENVIRONMENT_REPLACEMENT, ENVIRONMENT_SLOTS };

typedef struct XrtHostEnvironmentBuild {
    const XrtHostExecutionControl *control;
    XrOsIoPolicy memory;
    XrtManagedFrame *frame;
    const XrtBackingTypes *types;
    XrtManagedStatus managed;
} XrtHostEnvironmentBuild;

static bool environment_snapshot_current(void *context, size_t work) {
    const XrtHostEnvironmentBuild *build = context;
    (void)work;
    return !build->control || build->control->current(build->control->context);
}

static XrOsIoStatus environment_snapshot_allocate(void *context, size_t size, void **output) {
    const XrtHostEnvironmentBuild *build = context;
    return build->memory.alloc(build->memory.context, size, output);
}

static void environment_snapshot_free(void *context, void *memory) {
    const XrtHostEnvironmentBuild *build = context;
    build->memory.free(build->memory.context, memory);
}

static XrOsIoStatus environment_snapshot_entry(void *context, const char *text, size_t length) {
    XrtHostEnvironmentBuild *build = context;
    build->managed = xrt_string_backing_create(build->frame, ENVIRONMENT_ENTRY, build->types, text, length, 0);
    if (build->managed != XRT_MANAGED_OK) return XR_OS_IO_BAD_ARGUMENT;

    XrtManagedHeader *entry = NULL;
    XR_CHECK(xrt_managed_slot_borrow(build->frame, ENVIRONMENT_ENTRY, &entry) == XRT_MANAGED_OK && entry,
        "each successful environment conversion owns a complete String");
    const XrtPlace array = {.frame=build->frame, .slot=ENVIRONMENT_ARRAY, .nulls=XRT_PLACE_NONNULL};
    const XrtArrayUpdate push = {.operation=XRT_ARRAY_UPDATE_PUSH,
        .item={.kind=XRT_BACKING_ARRAY_STRING, .value.string=(XrtStringBacking *)entry}};
    build->managed = xrt_array_update_place(array, XRT_BACKING_ARRAY_STRING, build->frame,
        ENVIRONMENT_REPLACEMENT, build->types, &push);
    XR_CHECK(xrt_managed_slot_drop(build->frame, ENVIRONMENT_ENTRY) == XRT_MANAGED_OK,
        "each converted String releases its temporary owner after the append");
    return build->managed == XRT_MANAGED_OK ? XR_OS_IO_OK : XR_OS_IO_BAD_ARGUMENT;
}

XR_FUNC XrOsIoStatus xrt_host_environment_snapshot_close(XrtHostEnvironmentRetry *owner,
    XrtEnvironmentSnapshotCloser close) {
    void *block = owner->snapshot.block;
    if (!block) return XR_OS_IO_OK;
    XrOsIoStatus status = close(&owner->snapshot);
    XR_CHECK(owner->snapshot.block == (status == XR_OS_IO_OK ? NULL : block),
        "environment close consumes only after success");
    return status;
}

XR_FUNC XrtHostEnvironmentResult xrt_host_environment_snapshot_read(XrtValueRoot *call, XrtValueRoot *owner,
    XrtManagedFrame *destination, size_t slot, const XrtHostExecutionControl *control,
    XrtEnvironmentSnapshotCloser close_snapshot) {
    XrtManagedRoot *frame_root = xrt_native_values_existing_root(call);
    XrtManagedHeader *existing = NULL;
    if (!close_snapshot || !frame_root || xrt_managed_frame_root(destination) != frame_root ||
        xrt_managed_slot_borrow(destination, slot, &existing) != XRT_MANAGED_OK || existing)
        return (XrtHostEnvironmentResult){.managed=XRT_MANAGED_ARGUMENT};

    XrtHostEnvironmentResult result = {0};
    XrtHostEnvironmentBuild build = {.control=control};
    XrtBillingOwner *billing = NULL;
    result.managed = xrt_native_values_prepare(call, &billing);
    if (result.managed == XRT_MANAGED_OK) result.managed = xrt_native_values_backings(call, &build.types);
    if (result.managed != XRT_MANAGED_OK) return result;
    build.memory = xrt_host_io_policy(billing);

    XrtHostEnvironmentRetry *pending = NULL;
    result.managed = xrt_native_environment_snapshot_prepare(owner, billing, &pending);
    if (result.managed != XRT_MANAGED_OK) return result;
    result.managed = xrt_managed_frame_enter(frame_root, ENVIRONMENT_SLOTS, &build.frame);
    if (result.managed == XRT_MANAGED_OK)
        result.managed = xrt_array_backing_string_create(build.frame, ENVIRONMENT_ARRAY, build.types, NULL, 0, 0);
    if (result.managed == XRT_MANAGED_OK) {
        result.host = xr_os_io_environment_snapshot_open(&build.memory, &pending->snapshot,
            &build, environment_snapshot_current);
        if (result.host == XR_OS_IO_OK) {
            XR_CHECK(pending->snapshot.block, "successful acquisition owns a process snapshot");
            pending->registered = true;
            xrt_billing_finalizer_register(billing);
            const XrOsIoPolicy visit = {&build, environment_snapshot_allocate, environment_snapshot_free};
            result.host = xr_os_io_environment_snapshot_each(&visit, &pending->snapshot,
                environment_snapshot_current, environment_snapshot_entry);
            result.managed = build.managed;
        }
    }
    result.close = xrt_host_environment_snapshot_close(pending, close_snapshot);
    if (result.close == XR_OS_IO_OK) xrt_native_environment_snapshot_release(owner, pending);
    if (result.managed == XRT_MANAGED_OK && result.host == XR_OS_IO_OK && result.close == XR_OS_IO_OK) {
        if (!environment_snapshot_current(&build, 1)) result.host = XR_OS_IO_CANCELLED;
        else {
            XrtManagedHeader *array = NULL;
            XR_CHECK(xrt_managed_slot_take(build.frame, ENVIRONMENT_ARRAY, &array) == XRT_MANAGED_OK,
                "the complete environment Array leaves its local staging frame");
            result.managed = xrt_managed_slot_adopt(destination, slot, &array);
            xrt_managed_drop(array);
        }
    }
    if (build.frame)
        XR_CHECK(xrt_managed_frame_leave(frame_root, build.frame) == XRT_MANAGED_OK,
            "every snapshot attempt retires its unpublished value staging");
    return result;
}

typedef struct EnvironmentSnapshotCancellation {
    const XrtHostExecutionControl *host;
    XrtTaskResult task;
    uint32_t source;
} EnvironmentSnapshotCancellation;

static bool environment_snapshot_execution_current(void *context) {
    EnvironmentSnapshotCancellation *cancellation = context;
    if (xrt_sched_cancel_due(xrt_execution_tasks()) &&
        xrt_native_task_take_cancel(cancellation->source, &cancellation->task)) return false;
    return !cancellation->host || cancellation->host->current(cancellation->host->context);
}

XRAY_API void xrt_native_host_environment_snapshot(XrtManagedFrame *frame, size_t slot, uint32_t source) {
    XrtValueRoot *call = xrt_value_root_current(source);
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtValueRoot *owner = scheduler ? scheduler->values : call;
    EnvironmentSnapshotCancellation cancellation = {.host=xrt_execution_host_control(), .source=source};
    const XrtHostExecutionControl control = {environment_snapshot_execution_current, &cancellation};
    const XrtHostEnvironmentResult result = xrt_host_environment_snapshot_read(call, owner, frame, slot,
        &control, xr_os_io_environment_snapshot_close);
    if (cancellation.task.kind == XRT_TASK_CANCELLED) xrt_native_task_check_result(cancellation.task, source);
    if (result.managed != XRT_MANAGED_OK) xrt_native_managed_failure(result.managed, source);
    if (result.host != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(result.host), source);
    if (result.close != XR_OS_IO_OK) xrt_value_failure(xrt_host_io_failure(result.close), source);
}
