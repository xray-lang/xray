/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_host_links.c - Publish the text one path query names
 */
#include "xnative_host_links.h"
#include "xnative_execution.h"
#include "xnative_host_io.h"
#include "xnative_status.h"
#include "xnative_string_backing.h"
#include "xnative_values.h"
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

XR_FUNC XrtHostLinkResult xrt_host_link_text_publish(const XrtManagedHeader *path, bool follow,
    uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && xrt_backing_string_matches(path), "a link query reads a String path");
    const XrtStringBacking *text = (const XrtStringBacking *)path;
    if (!xrt_host_io_begin(text->bytes, text->length)) return (XrtHostLinkResult){0};
    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtHostLinkResult result = {0};
    XrtBillingOwner *billing = NULL;
    XrOsFileMetadataOwner *owner = NULL;
    result.managed = xrt_native_values_stat_prepare(execution, &billing, &owner);
    const XrtBackingTypes *types = NULL;
    if (result.managed == XRT_MANAGED_OK) result.managed = xrt_native_values_backings(execution, &types);
    if (result.managed != XRT_MANAGED_OK) return result;

    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const XrOsPathSpan span = {text->bytes, text->length};
    XrOsFileLinkText answer = {0};
    HostLinkRequest request = {.billed=policy, .control=xrt_execution_host_control()};
    policy = (XrOsIoPolicy){&request, host_link_allocate, host_link_free};
    bool (*current)(void *) = request.control ? host_link_current : NULL;
    result.host = follow ? xr_os_io_path_realpath(&policy, span, current, owner, &answer) :
        xr_os_io_path_readlink(&policy, span, current, owner, &answer);
    size_t skip = 0;
#if defined(XR_OS_WINDOWS)
    if (follow && result.host == XR_OS_IO_OK && answer.text)
        result.host = host_realpath_offset(&policy, &answer, &skip);
#endif
    /* Every answer the host cannot give is this leaf's empty optional, with
     * the reason recorded: a missing path, a leaf that is not a link, or a
     * link or platform the query does not understand. */
    if (result.host == XR_OS_IO_UNSUPPORTED) {
        xr_io_refuse(XR_IO_NOT_SUPPORTED);
        result.host = XR_OS_IO_OK;
    }
    const bool present = result.host == XR_OS_IO_OK && answer.text != NULL;
    XrtManagedHeader *made = NULL;
    if (present)
        result.managed = xrt_string_backing_create(types, answer.text + skip, answer.length - skip, 0, &made);
    if (answer.text) policy.free(policy.context, answer.text);
    if (result.managed == XRT_MANAGED_OK && result.host == XR_OS_IO_OK && current && !current(policy.context))
        result.host = XR_OS_IO_CANCELLED;
    if (result.managed != XRT_MANAGED_OK || result.host != XR_OS_IO_OK) {
        xrt_managed_drop(made);
        return result;
    }
    XR_CHECK(!owner->handle, "a successful link query closes its handle before publishing");
    *empty = made;
    result.present = present;
    return result;
}
