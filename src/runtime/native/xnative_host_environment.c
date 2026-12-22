/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_environment.c - Facts about the host and this process, and environment edits
 */
#include "xray_native_entries.h"
#include "xnative_array_backing.h"
#include "xnative_blocking.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xray_native_values.h"
#include "base/xchecks.h"
#include "os/os_proc.h"
#include "os/xcwd_owned.h"
#include <string.h>

/* The account an operating system reports as a number, or -1 where it has none. */
static int64_t host_identity(XrOsIoStatus status, XrOsOptionalI64 identity, uint32_t source) {
    if (status != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(status), source);
    return identity.present ? identity.value : -1;
}
XRAY_API int64_t xrt_os_uid(uint32_t source) {
    XrOsOptionalI64 identity = {0};
    const XrOsIoStatus status = xr_os_io_uid(&identity);
    return host_identity(status, identity, source);
}
XRAY_API int64_t xrt_os_gid(uint32_t source) {
    XrOsOptionalI64 identity = {0};
    const XrOsIoStatus status = xr_os_io_gid(&identity);
    return host_identity(status, identity, source);
}

XRAY_API XrtManagedHeader *xrt_os_hostname(uint32_t source) {
    const XrtHostValues values = xrt_host_values(source);
    char *text = NULL;
    const XrOsIoStatus host = xr_os_io_hostname(&values.policy, &text);
    return xrt_host_text(&values, host, text, source);
}

XRAY_API XrtManagedHeader *xrt_os_load_average(uint32_t source) {
    XrOsLoadAverages reading;
    const XrOsIoStatus host = xr_os_io_loadavg(&reading);
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    if (!reading.available) return NULL;
    const size_t count = sizeof(reading.values) / sizeof(reading.values[0]);
    XrtManagedHeader *made = NULL;
    const XrtManagedStatus status = xrt_array_backing_f64_create(xrt_host_values(source).types, reading.values,
        count, count, &made);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return made;
}

/* Takes the bytes that a host query answered and returns them as an Array.
 * They need not be UTF-8. */
static XrtManagedHeader *host_bytes(const XrtHostValues *values, char *bytes, size_t length, uint32_t source) {
    XR_CHECK(bytes, "a successful host read owns its bytes");
    XrtManagedHeader *made = NULL;
    const XrtManagedStatus status = xrt_array_backing_u8_create(values->types, (const uint8_t *)bytes, length,
        length, &made);
    values->policy.free(values->policy.context, bytes);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    return made;
}
/* The host may be unable to name its directory or account. That is an answer
 * for the caller to act on, while running out of memory never is. */
static XrtManagedHeader *host_bytes_or_refusal(const XrtHostValues *values, XrOsIoStatus host, char *bytes,
    uint32_t source) {
    if (host == XR_OS_IO_OUT_OF_MEMORY) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    return host == XR_OS_IO_OK ? host_bytes(values, bytes, strlen(bytes), source) : NULL;
}

XRAY_API XrtManagedHeader *xrt_os_argument_block(uint32_t source) {
    const XrtHostValues values = xrt_host_values(source);
    char *bytes = NULL;
    size_t length = 0;
    const XrOsIoStatus host = xr_os_io_program_arguments(&values.policy, &bytes, &length);
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    return host_bytes(&values, bytes, length, source);
}
XRAY_API XrtManagedHeader *xrt_os_environment_block(uint32_t source) {
    const XrtHostValues values = xrt_host_values(source);
    char *bytes = NULL;
    size_t length = 0;
    const XrOsIoStatus host = xr_os_io_environment_block(&values.policy, &bytes, &length);
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    return host_bytes(&values, bytes, length, source);
}
XRAY_API XrtManagedHeader *xrt_os_working_directory(uint32_t source) {
    const XrtHostValues values = xrt_host_values(source);
    char *bytes = NULL;
    const XrOsIoStatus host = xr_os_io_getcwd_bytes(&values.policy, &bytes);
    return host_bytes_or_refusal(&values, host, bytes, source);
}
/* An account record may come from a directory service. */
XRAY_API XrtManagedHeader *xrt_os_account_name(uint32_t source) {
    const XrtHostValues values = xrt_host_values(source);
    char *bytes = NULL;
    XrtBlockingCall call = {.operation="os.username", .source_id=source};
    xrt_blocking_enter(&call);
    const XrOsIoStatus host = xr_os_io_system_username(&values.policy, &bytes);
    xrt_blocking_leave(&call);
    return host_bytes_or_refusal(&values, host, bytes, source);
}
XRAY_API XrtManagedHeader *xrt_os_account_home(uint32_t source) {
    const XrtHostValues values = xrt_host_values(source);
    char *bytes = NULL;
    XrtBlockingCall call = {.operation="os.homeDir", .source_id=source};
    xrt_blocking_enter(&call);
    const XrOsIoStatus host = xr_os_io_system_homedir(&values.policy, &bytes);
    xrt_blocking_leave(&call);
    return host_bytes_or_refusal(&values, host, bytes, source);
}

/* A host stores names up to their first NUL and splits entries at '=', so a
 * name holding either can never exist. Reads and edits agree on that. */
static bool environment_name_valid(const XrtStringBacking *name) {
    XRT_PROVEN(name && xrt_backing_string_matches(&name->managed), "an environment name is a String");
    return name->length && !memchr(name->bytes, '=', name->length) && !memchr(name->bytes, 0, name->length);
}

XRAY_API XrtManagedHeader *xrt_os_env_value(const XrtStringBacking *name, uint32_t source) {
    if (!environment_name_valid(name)) return NULL;
    const XrtHostValues values = xrt_host_values(source);
    char *bytes = NULL;
    const XrOsIoStatus host = xr_os_io_environment_bytes(&values.policy, name->bytes, &bytes);
    if (host == XR_OS_IO_NOT_FOUND) return NULL;
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    return host_bytes(&values, bytes, strlen(bytes), source);
}

/* The provider borrows this query during the synchronous edit only. Its policy
 * context belongs to the billing owner; cancellation belongs to the active call. */
static bool host_environment_current(void *billing) {
    (void)billing;
    const XrtHostExecutionControl *control = xrt_execution_host_control();
    return !control || control->current(control->context);
}
/* Removes the variable when TEXT is NULL. False is an ordinary refusal. */
static bool host_environment_edit(const XrtStringBacking *name, const char *text, uint32_t source) {
    const XrOsIoPolicy policy = xrt_host_values(source).policy;
    bool applied = false;
    const XrOsIoStatus host = xr_os_io_environment_set(&policy, name->bytes, text, host_environment_current, &applied);
    if (xrt_host_io_withdrawn(host)) return false;
    if (host != XR_OS_IO_OK) xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source);
    return applied;
}
XRAY_API bool xrt_os_set_env(const XrtStringBacking *name, const XrtStringBacking *value, uint32_t source) {
    XRT_PROVEN(value && xrt_backing_string_matches(&value->managed), "an environment value is a String");
    return environment_name_valid(name) && !memchr(value->bytes, 0, value->length) &&
        host_environment_edit(name, value->bytes, source);
}
XRAY_API bool xrt_os_unset_env(const XrtStringBacking *name, uint32_t source) {
    return environment_name_valid(name) && host_environment_edit(name, NULL, source);
}

XRAY_API void xrt_os_exit(int64_t code, uint32_t source) {
    (void)source;
    xrt_fatal_process_exit(xrt_exec_current(), code);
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
