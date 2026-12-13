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
#include "xnative_status.h"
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

XR_UNUSED static bool host_optional_string_admits(uint32_t callable, const XrtManagedHeader *name) {
    return xr_native_host_shape(callable) == XR_NATIVE_HOST_OPTIONAL_STRING_QUERY &&
        (callable == XR_NATIVE_CALLABLE_OS_GETENV ? xrt_backing_string_matches(name) : name == NULL);
}

XR_FUNC XrtHostStringLookup xrt_host_optional_string_read(XrtBillingOwner *billing, const XrtBackingTypes *types,
    uint32_t callable, const XrtManagedHeader *name, uint32_t source, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && billing && types && types->string && host_optional_string_admits(callable, name),
        "a host String query reads its admitted operand into an empty output");
    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    char *scratch = NULL;
    XrtHostStringLookup result = {.host=host_string_lookup(&policy, callable,
        (const XrtStringBacking *)name, source, &scratch)};
    if (result.host != XR_OS_IO_OK) {
        if (result.host == XR_OS_IO_NOT_FOUND) result.host = XR_OS_IO_OK;
        return result;
    }
    XR_CHECK(scratch, "a successful host lookup owns its terminated UTF-8 result");
    result.managed = xrt_string_backing_create(types, scratch, strlen(scratch), 0, empty);
    policy.free(policy.context, scratch);
    result.present = result.managed == XRT_MANAGED_OK;
    return result;
}

XR_FUNC XrtHostStringLookup xrt_host_optional_string_lookup(uint32_t callable, const XrtManagedHeader *name,
    uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(host_optional_string_admits(callable, name) && empty && !*empty,
        "the compiler pairs a host String query with its operand and an empty output");
    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(execution, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(execution, &types);
    if (status != XRT_MANAGED_OK) return (XrtHostStringLookup){.managed=status};

    const XrtHostExecutionControl *control = callable == XR_NATIVE_CALLABLE_OS_GETENV ?
        NULL : xrt_execution_host_control();
    if (control && !control->current(control->context))
        return (XrtHostStringLookup){.host=XR_OS_IO_CANCELLED};
    XrtHostStringLookup result = xrt_host_optional_string_read(billing, types, callable, name, source_id, empty);
    if (result.managed != XRT_MANAGED_OK || result.host != XR_OS_IO_OK) return result;
    if (control && !control->current(control->context)) {
        xrt_managed_drop(*empty);
        *empty = NULL;
        return (XrtHostStringLookup){.host=XR_OS_IO_CANCELLED};
    }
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
    XRT_PROVEN(arity && xrt_backing_string_matches(name) &&
        (arity == 2 ? xrt_backing_string_matches(value) : value == NULL),
        "an environment edit names its callable and passes Strings for its arity");

    XrtValueRoot *execution = xrt_value_root_current(source);
    const XrtStringBacking *key = (const XrtStringBacking *)name;
    const XrtStringBacking *text = (const XrtStringBacking *)value;
    if (!key->length || memchr(key->bytes, '=', key->length) || memchr(key->bytes, 0, key->length) ||
        (text && memchr(text->bytes, 0, text->length))) return false;

    XrtBillingOwner *billing = NULL;
    XrtManagedStatus managed = xrt_native_values_prepare(execution, &billing);
    if (managed != XRT_MANAGED_OK) {
        xrt_fatal_managed(xrt_exec_current(), managed, source);
    }

    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    bool applied = false;
    const XrOsIoStatus host = xr_os_io_environment_set(&policy, key->bytes, text ? text->bytes : NULL,
        host_environment_current, &applied);
    if (host == XR_OS_IO_CANCELLED) {
        (void)xrt_fail_cancel(xrt_exec_current(), source);
        return false;
    }
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    return applied;
}

enum { ENVIRONMENT_ARRAY, ENVIRONMENT_SLOTS };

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
    XrtManagedHeader *entry = NULL;
    build->managed = xrt_string_backing_create(build->types, text, length, 0, &entry);
    if (build->managed != XRT_MANAGED_OK) return XR_OS_IO_BAD_ARGUMENT;

    const XrtPlace array = {.frame=build->frame, .slot=ENVIRONMENT_ARRAY, .nulls=XRT_PLACE_NONNULL};
    const XrtArrayUpdate push = {.operation=XRT_ARRAY_UPDATE_PUSH,
        .item={.kind=XRT_BACKING_ARRAY_STRING, .value.string=(XrtStringBacking *)entry}};
    build->managed = xrt_array_update_place(array, XRT_BACKING_ARRAY_STRING, build->types, &push);
    /* The append retains the String it stores. */
    xrt_managed_drop(entry);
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
    const XrtHostExecutionControl *control, XrtEnvironmentSnapshotCloser close_snapshot, XrtManagedHeader **empty) {
    XrtManagedRoot *frame_root = xrt_native_values_existing_root(call);
    XRT_PROVEN(close_snapshot && empty && !*empty, "a snapshot has a closer and an empty output");
    XRT_PROVEN(frame_root, "an environment snapshot runs inside its activation");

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
    if (result.managed == XRT_MANAGED_OK) {
        XrtManagedHeader *array = NULL;
        result.managed = xrt_array_backing_string_create(build.types, NULL, 0, 0, &array);
        if (result.managed == XRT_MANAGED_OK) result.managed = xrt_managed_slot_adopt(build.frame, ENVIRONMENT_ARRAY, &array);
        xrt_managed_drop(array);
    }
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
            XR_CHECK(xrt_managed_slot_take(build.frame, ENVIRONMENT_ARRAY, empty) == XRT_MANAGED_OK,
                "the complete environment Array leaves its local staging frame");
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

XRAY_API XrtManagedHeader *xrt_native_host_environment_snapshot(uint32_t source) {
    XrtValueRoot *call = xrt_value_root_current(source);
    XrtScheduler *scheduler = xrt_execution_tasks();
    XrtValueRoot *owner = scheduler ? scheduler->values : call;
    EnvironmentSnapshotCancellation cancellation = {.host=xrt_execution_host_control(), .source=source};
    const XrtHostExecutionControl control = {environment_snapshot_execution_current, &cancellation};
    XrtManagedHeader *made = NULL;
    const XrtHostEnvironmentResult result = xrt_host_environment_snapshot_read(call, owner,
        &control, xr_os_io_environment_snapshot_close, &made);
    if (made && (cancellation.task.kind == XRT_TASK_CANCELLED || result.managed != XRT_MANAGED_OK ||
            result.host != XR_OS_IO_OK || result.close != XR_OS_IO_OK)) {
        xrt_managed_drop(made);
        made = NULL;
    }
    if (cancellation.task.kind == XRT_TASK_CANCELLED)
        (void)xrt_native_task_result_status(cancellation.task, source);
    else if (result.managed != XRT_MANAGED_OK)
        xrt_fatal_managed(xrt_exec_current(), result.managed, source);
    else if (result.host != XR_OS_IO_OK || result.close != XR_OS_IO_OK) {
        XrOsIoStatus status = result.host != XR_OS_IO_OK ? result.host : result.close;
        if (status == XR_OS_IO_CANCELLED) (void)xrt_fail_cancel(xrt_exec_current(), source);
        else xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(status), source);
    }
    return made;
}
