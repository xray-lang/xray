/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_links.c - Publish the text one path query names
 */
#include "xray_native_entries.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_values.h"
#include "os/os_file_links.h"
#include "base/xchecks.h"
#include "xray_native_values.h"
#if defined(XR_OS_WINDOWS)
#include "base/xwindows_utf8.h"
#include <string.h>
#endif

typedef struct HostLinkRequest {
    XrOsIoPolicy billed;
    const XrtHostExecutionControl *control;
    bool revoked;
} HostLinkRequest;

static XrOsIoStatus host_link_allocate(void *context, size_t size, void **output) {
    const HostLinkRequest *request = context;
    return request->billed.alloc(request->billed.context, size, output);
}

static void host_link_free(void *context, void *memory) {
    const HostLinkRequest *request = context;
    request->billed.free(request->billed.context, memory);
}

static bool host_link_current(void *context) {
    HostLinkRequest *request = context;
    if (request->revoked) return false;
    request->revoked = request->control && !request->control->current(request->control->context);
    return !request->revoked;
}

#if defined(XR_OS_WINDOWS)
static bool ordinary_component(XrIoContext *shape, const wchar_t *text, size_t count) {
    if (!xr_win_path_component(shape, text, count)) return false;
    const wchar_t *extension = wmemchr(text, L'.', count);
    if (!extension || extension == text || extension[-1] != L' ') return true;
    /* Some Win32 versions ignore spaces before a device name's extension. */
    do { --extension; } while (extension != text && extension[-1] == L' ');
    return xr_win_path_component(shape, text, (size_t)(extension - text));
}

/* Project only final paths that ordinary Win32 parsing can open unchanged. */
static bool ordinary_final_path(const XrOsIoPolicy *policy, const wchar_t *wide, size_t units, bool unc) {
    size_t component = unc ? 8 : 7;
    unsigned parts = 0;
    XrIoContext shape = {policy, XR_OS_IO_OK};
    for (size_t i = component; i <= units; ++i) {
        if (!(i & 4095u) && !host_link_current(policy->context)) return false;
        wchar_t ch = wide[i];
        if (i < units && ch != L'\\') {
            if (ch < 32 || wcschr(L"/:*?\"<>|", ch)) return false;
            continue;
        }
        if (i == component) {
            if (i < units) return false;
        } else {
            if (!ordinary_component(&shape, wide + component, i - component)) return false;
            ++parts;
        }
        component = i + 1;
    }
    return !unc || parts >= 2;
}

static XrOsIoStatus host_realpath_offset(const XrOsIoPolicy *policy, const XrOsFileLinkText *answer,
    size_t *skip) {
    char *text = answer->text;
    if (answer->length < 7 || memcmp(text, "\\\\?\\", 4)) return XR_OS_IO_OK;
    const bool drive = text[5] == ':' && text[6] == '\\' &&
        ((text[4] >= 'A' && text[4] <= 'Z') || (text[4] >= 'a' && text[4] <= 'z'));
    const bool unc = answer->length >= 8 && !memcmp(text + 4, "UNC\\", 4);
    if (!drive && !unc) return XR_OS_IO_OK;

    wchar_t *wide = NULL;
    size_t units = 0;
    XrOsIoStatus status = xr_win_utf8_owned(policy, text, &wide, &units);
    if (status != XR_OS_IO_OK) return status;
    bool ordinary = ordinary_final_path(policy, wide, units, unc);
    policy->free(policy->context, wide);
    if (!host_link_current(policy->context)) return XR_OS_IO_CANCELLED;
    if (ordinary) {
        if (unc) text[6] = '\\';
        *skip = unc ? 6 : 4;
    }
    return XR_OS_IO_OK;
}
#endif

/* The text a path query answers, or NULL when the host has none: a missing
 * path, a leaf that is not a link, or a platform without a proven bound. */
static XrtManagedHeader *host_link_text(const XrtStringBacking *path, bool follow, uint32_t source_id) {
    XRT_PROVEN(path && xrt_backing_string_matches(&path->managed), "a link query reads a String path");
    if (!xrt_host_io_begin(path->bytes, path->length)) return NULL;
    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtBillingOwner *billing = NULL;
    XrOsFileMetadataOwner *owner = NULL;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus managed = xrt_native_values_stat_prepare(execution, &billing, &owner);
    if (managed == XRT_MANAGED_OK) managed = xrt_native_values_backings(execution, &types);
    if (managed != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), managed, source_id);

    HostLinkRequest request = {.billed=xrt_host_io_policy(billing), .control=xrt_execution_host_control()};
    const XrOsIoPolicy policy = {&request, host_link_allocate, host_link_free};
    const XrOsPathSpan span = {path->bytes, path->length};
    XrOsFileLinkText answer = {0};
    XrOsIoStatus host = follow ? xr_os_io_path_realpath(&policy, span, host_link_current, owner, &answer) :
        xr_os_io_path_readlink(&policy, span, host_link_current, owner, &answer);
    size_t skip = 0;
#if defined(XR_OS_WINDOWS)
    if (follow && host == XR_OS_IO_OK && answer.text) host = host_realpath_offset(&policy, &answer, &skip);
#endif
    if (host == XR_OS_IO_UNSUPPORTED) {
        xr_io_refuse(XR_IO_NOT_SUPPORTED);
        host = XR_OS_IO_OK;
    }
    XrtManagedHeader *made = NULL;
    if (host == XR_OS_IO_OK && answer.text)
        managed = xrt_string_backing_create(types, answer.text + skip, answer.length - skip, 0, &made);
    if (answer.text) policy.free(policy.context, answer.text);
    if (managed != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), managed, source_id);
    if (host == XR_OS_IO_OK && !host_link_current(&request)) host = XR_OS_IO_CANCELLED;
    if (host != XR_OS_IO_OK) {
        xrt_managed_drop(made);
        if (xrt_host_io_withdrawn(host)) return NULL;
        xrt_fatal_status(xrt_exec_current(), xrt_host_io_failure(host), source_id);
    }
    XR_CHECK(!owner->handle, "a successful link query closes its handle before it answers");
    return made;
}

XRAY_API XrtManagedHeader *xrt_io_readlink(const XrtStringBacking *path, uint32_t source_id) {
    return host_link_text(path, false, source_id);
}

XRAY_API XrtManagedHeader *xrt_io_realpath(const XrtStringBacking *path, uint32_t source_id) {
    return host_link_text(path, true, source_id);
}
