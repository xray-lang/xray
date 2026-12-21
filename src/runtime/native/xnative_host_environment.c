/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_environment.c - Host bytes a program may read, and environment edits
 */
#include "xnative_array_backing.h"
#include "xnative_blocking.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_values.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "os/os_proc.h"
#include "os/xcwd_owned.h"
#include "shared/xnative_host_leaf.h"
#include <string.h>

/* A host stores names up to their first NUL and splits entries at '=', so a
 * name holding either can never exist. Reads and edits agree on that. */
static bool environment_name_valid(const XrtStringBacking *name) {
    return name->length && !memchr(name->bytes, '=', name->length) && !memchr(name->bytes, 0, name->length);
}

static XrOsIoStatus host_bytes_read(const XrOsIoPolicy *policy, uint32_t callable,
    const XrtStringBacking *name, uint32_t source, char **output, size_t *length) {
    switch (callable) {
    case XR_NATIVE_CALLABLE_OS_ENV_VALUE:
        return environment_name_valid(name) ? xr_os_io_environment_bytes(policy, name->bytes, output) :
            XR_OS_IO_NOT_FOUND;
    case XR_NATIVE_CALLABLE_OS_WORKING_DIRECTORY: return xr_os_io_getcwd_bytes(policy, output);
    case XR_NATIVE_CALLABLE_OS_ENVIRONMENT_BLOCK: return xr_os_io_environment_block(policy, output, length);
    case XR_NATIVE_CALLABLE_OS_ARGUMENT_BLOCK: return xr_os_io_program_arguments(policy, output, length);
    default: break;
    }
    /* An account record may come from a directory service. */
    const bool home = callable == XR_NATIVE_CALLABLE_OS_ACCOUNT_HOME;
    XrtBlockingCall call = {.operation=home ? "os.homeDir" : "os.username", .source_id=source};
    xrt_blocking_enter(&call);
    const XrOsIoStatus status = home ? xr_os_io_system_homedir(policy, output) :
        xr_os_io_system_username(policy, output);
    xrt_blocking_leave(&call);
    return status;
}

/* The host may be unable to name its directory or account. That is an answer
 * for the caller to act on, while running out of memory never is. */
static bool host_bytes_absent(uint32_t callable, XrOsIoStatus status) {
    const bool may_refuse = callable == XR_NATIVE_CALLABLE_OS_WORKING_DIRECTORY ||
        callable == XR_NATIVE_CALLABLE_OS_ACCOUNT_NAME || callable == XR_NATIVE_CALLABLE_OS_ACCOUNT_HOME;
    return status == XR_OS_IO_NOT_FOUND || (may_refuse && status != XR_OS_IO_OUT_OF_MEMORY);
}

XRAY_API XrtManagedHeader *xrt_native_host_bytes_query(uint32_t callable, const XrtManagedHeader *name,
    uint32_t source) {
    XRT_PROVEN(xr_native_host_shape(callable) == XR_NATIVE_HOST_BYTES_QUERY &&
        (callable == XR_NATIVE_CALLABLE_OS_ENV_VALUE ? xrt_backing_string_matches(name) : name == NULL),
        "the compiler pairs a host byte query with its operand");
    XrtValueRoot *execution = xrt_value_root_current(source);
    XrtBillingOwner *billing = NULL;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(execution, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_native_values_backings(execution, &types);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);

    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    char *bytes = NULL;
    size_t length = SIZE_MAX;
    const XrOsIoStatus host = host_bytes_read(&policy, callable, (const XrtStringBacking *)name, source,
        &bytes, &length);
    if (host != XR_OS_IO_OK) {
        if (!host_bytes_absent(callable, host))
            xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
        return NULL;
    }
    XR_CHECK(bytes, "a successful host read owns its terminated bytes");
    if (length == SIZE_MAX) length = strlen(bytes);
    XrtManagedHeader *made = NULL;
    status = xrt_array_backing_u8_create(types, (const uint8_t *)bytes, length, length, &made);
    policy.free(policy.context, bytes);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return made;
}

XRAY_API void xrt_native_program_arguments(int count, char **values) {
#if defined(XR_OS_WINDOWS)
    /* Narrow arguments went through a code page; the provider reads the
     * original command line instead. */
    (void)count;
    (void)values;
#else
    xr_os_program_arguments_set(count - 1, values + 1);
#endif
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
    if (!environment_name_valid(key) || (text && memchr(text->bytes, 0, text->length))) return false;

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
