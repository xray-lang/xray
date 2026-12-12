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
#include "xnative_string_backing.h"
#include "xnative_values.h"
#include "base/xchecks.h"
#include "xray_native_values.h"
#if defined(XR_OS_WINDOWS)
#include "xnative_task_record.h"
#include "base/xwindows_utf8.h"
#include <string.h>

typedef struct HostLinkRequest {
    XrOsIoPolicy billed;
    const XrtHostExecutionControl *control;
    XrtTaskResult cancelled;
    uint32_t source;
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
    if (request->revoked || request->cancelled.kind == XRT_TASK_CANCELLED) return false;
    if (xrt_sched_cancel_due(xrt_execution_tasks()) &&
        xrt_native_task_take_cancel(request->source, &request->cancelled)) return false;
    request->revoked = request->control && !request->control->current(request->control->context);
    return !request->revoked;
}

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

XR_FUNC XrtHostLinkResult xrt_host_link_text_publish(const XrtHostNullableSlots *output,
    const XrtManagedHeader *path, bool follow, uint32_t source_id) {
    if (!output || !xrt_backing_string_matches(path))
        return (XrtHostLinkResult){.managed=XRT_MANAGED_ARGUMENT};
    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtManagedRoot *frame_root = xrt_native_values_existing_root(execution);
    if (!frame_root) return (XrtHostLinkResult){.managed=XRT_MANAGED_ARGUMENT};
    XrtHostNullablePlaces places;
    XrtHostLinkResult result = {.managed=xrt_host_nullable_prepare(output, frame_root, &places)};
    if (result.managed != XRT_MANAGED_OK) return result;
    if (places.current && !xrt_backing_string_matches(places.current))
        return (XrtHostLinkResult){.managed=XRT_MANAGED_ARGUMENT};

    XrtBillingOwner *billing = NULL;
    XrOsFileMetadataOwner *owner = NULL;
    result.managed = xrt_native_values_stat_prepare(execution, &billing, &owner);
    const XrtBackingTypes *types = NULL;
    if (result.managed == XRT_MANAGED_OK) result.managed = xrt_native_values_backings(execution, &types);
    if (result.managed != XRT_MANAGED_OK) return result;

    XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const XrtStringBacking *text = (const XrtStringBacking *)path;
    const XrOsPathSpan span = {text->bytes, text->length};
    XrOsFileLinkText answer = {0};
    bool (*current)(void *) = NULL;
#if defined(XR_OS_WINDOWS)
    HostLinkRequest request = {.billed=policy, .control=xrt_execution_host_control(), .source=source_id};
    if (follow) {
        policy = (XrOsIoPolicy){&request, host_link_allocate, host_link_free};
        current = host_link_current;
    }
#endif
    result.host = follow ? xr_os_io_path_realpath(&policy, span, current, owner, &answer) :
        xr_os_io_path_readlink(&policy, span, NULL, owner, &answer);
    size_t skip = 0;
#if defined(XR_OS_WINDOWS)
    if (follow && result.host == XR_OS_IO_OK && answer.text)
        result.host = host_realpath_offset(&policy, &answer, &skip);
#endif
    const bool present = result.host == XR_OS_IO_OK && answer.text != NULL;
    if (present) {
        result.managed = xrt_string_backing_create(places.temporary.frame, places.temporary.slot,
            types, answer.text + skip, answer.length - skip, 0);
    }
    if (answer.text) policy.free(policy.context, answer.text);
    if (result.managed == XRT_MANAGED_OK && result.host == XR_OS_IO_OK && current && !current(policy.context))
        result.host = XR_OS_IO_CANCELLED;
    if (result.managed != XRT_MANAGED_OK || result.host != XR_OS_IO_OK) {
        XrtManagedStatus cleared = xrt_managed_slot_drop(output->frame, output->temporary);
        if (result.managed == XRT_MANAGED_OK) result.managed = cleared;
#if defined(XR_OS_WINDOWS)
        if (request.cancelled.kind == XRT_TASK_CANCELLED)
            xrt_native_task_check_result(request.cancelled, source_id);
#endif
        return result;
    }
    /* A recoverable close failure is the query's own host status, which the
     * caller maps to the empty optional; only a still-open handle here would
     * mean the transport broke its contract. */
    XR_CHECK(!owner->handle, "a successful link query closes its handle before publishing");
    result.managed = xrt_host_nullable_publish(&places, present);
    result.present = present && result.managed == XRT_MANAGED_OK;
    return result;
}
