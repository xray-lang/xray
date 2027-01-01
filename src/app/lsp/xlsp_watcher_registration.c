/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_watcher_registration.c - Complete owned dynamic-registration parameters
 */
#include "xlsp_watcher_registration.h"
#include "xlsp_index_json.h"
#include "xlsp_types.h"
static bool registration_push(XrJsonValue *array, XrJsonValue *child) {
    int count = array->as.array.count;
    if (child) xjson_array_push(array, child);
    if (array->as.array.count == count + 1) return true;
    xjson_free(child); return false;
}
static XrJsonValue *registration_array(XrJsonValue *child) {
    XrJsonValue *array = xjson_new_array(); if (!array) { xjson_free(child); return NULL; }
    if (!registration_push(array, child)) { xjson_free(array); return NULL; }
    return array;
}
static XrJsonValue *registration_watcher(const char *pattern) {
    XrJsonValue *watcher = xjson_new_object(); if (!watcher) return NULL;
    if (!index_json_member(watcher, "globPattern", xjson_new_string(pattern)) ||
        !index_json_member(watcher, "kind", xjson_new_number(LSP_WATCH_ALL))) { xjson_free(watcher); return NULL; }
    return watcher;
}
/* A manifest or a lockfile decides what an import means. */
static XrJsonValue *registration_options(void) {
    static const char *const patterns[] = {"**/*.xr", "**/xray.toml", "**/xray.lock"};
    XrJsonValue *watchers = xjson_new_array(), *options = xjson_new_object();
    bool built = watchers && options;
    for (size_t i = 0; built && i < sizeof(patterns) / sizeof(*patterns); ++i)
        built = registration_push(watchers, registration_watcher(patterns[i]));
    if (!built) xjson_free(watchers);
    else built = index_json_member(options, "watchers", watchers);
    if (built) return options;
    xjson_free(options); return NULL;
}
static XrJsonValue *registration_entry(void) {
    XrJsonValue *entry = xjson_new_object(); if (!entry) return NULL;
    if (!index_json_member(entry, "id", xjson_new_string("xray-file-watcher")) ||
        !index_json_member(entry, "method", xjson_new_string("workspace/didChangeWatchedFiles")) ||
        !index_json_member(entry, "registerOptions", registration_options())) { xjson_free(entry); return NULL; }
    return entry;
}
XR_FUNC XrJsonValue *xlsp_watcher_registration_params(void) {
    XrJsonValue *params = xjson_new_object(); if (!params) return NULL;
    if (!index_json_member(params, "registrations", registration_array(registration_entry()))) { xjson_free(params); return NULL; }
    return params;
}
