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

XR_FUNC XrtHostLinkResult xrt_host_link_text_publish(const XrtManagedHeader *path, bool follow,
    uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty && xrt_backing_string_matches(path), "a link query reads a String path");
    XrtValueRoot *execution = xrt_value_root_current(source_id);
    XrtHostLinkResult result = {0};
    XrtBillingOwner *billing = NULL;
    XrOsFileMetadataOwner *owner = NULL;
    result.managed = xrt_native_values_stat_prepare(execution, &billing, &owner);
    const XrtBackingTypes *types = NULL;
    if (result.managed == XRT_MANAGED_OK) result.managed = xrt_native_values_backings(execution, &types);
    if (result.managed != XRT_MANAGED_OK) return result;

    const XrOsIoPolicy policy = xrt_host_io_policy(billing);
    const XrtStringBacking *text = (const XrtStringBacking *)path;
    const XrOsPathSpan span = {text->bytes, text->length};
    XrOsFileLinkText answer = {0};
    result.host = follow ? xr_os_io_path_realpath(&policy, span, NULL, owner, &answer) :
        xr_os_io_path_readlink(&policy, span, NULL, owner, &answer);
    /* Every answer the host cannot give is this leaf's empty optional: a
     * missing path, a leaf that is not a link, a target outside the proven
     * native bound, or a refusal after the query began. */
    bool present = result.host == XR_OS_IO_OK && answer.text != NULL;
    XrtManagedHeader *made = NULL;
    if (present) result.managed = xrt_string_backing_create(types, answer.text, answer.length, 0, &made);
    if (answer.text) policy.free(policy.context, answer.text);
    if (result.managed != XRT_MANAGED_OK || result.host != XR_OS_IO_OK) {
        xrt_managed_drop(made);
        return result;
    }
    /* A recoverable close failure is the query's own host status, which the
     * caller maps to the empty optional; only a still-open handle here would
     * mean the transport broke its contract. */
    XR_CHECK(!owner->handle, "a successful link query closes its handle before publishing");
    *empty = made;
    result.present = present;
    return result;
}
