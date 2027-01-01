/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_workspace.c - Filling the index of names from files and folders
 */
#include "xlsp_workspace.h"
#include "xlsp_async.h"
#include "xlsp_index_pool.h"
#include "xlsp_index_scan.h"
#include "xlsp_source_index_store.h"
#include "../../base/xmalloc.h"
#include "../../os/os_thread.h"
#include "../../types/xcompile_memory.h"
#include <stdio.h>
#include <string.h>

enum { WORKSPACE_MAXIMUM_WORKERS = 8 };

static void workspace_wake(void *context) {
    xlsp_async_wake(context);
}
/* One processor is left for the editor and the event thread. */
static XrXirStatus workspace_pool(XrLspServer *server) {
    if (server->index_pool) return XR_XIR_OK;
    unsigned workers = xr_os_cpu_count();
    workers = workers > 2 ? workers - 1 : 1;
    if (workers > WORKSPACE_MAXIMUM_WORKERS) workers = WORKSPACE_MAXIMUM_WORKERS;
    XlspIndexPoolOptions options = {.resources = server->index_resources,
        .maximum_file_bytes = XLSP_SOURCE_MAXIMUM_FILE_BYTES, .workers = workers,
        .notify = workspace_wake, .notify_context = server->async};
    return xlsp_index_pool_new(&options, &server->index_pool);
}

// ============================================================================
// Files
// ============================================================================

static bool workspace_separator(char c) {
#ifdef XR_OS_WINDOWS
    if (c == '\\') return true;
#endif
    return c == '/';
}
/* What follows the folder in the path, or NULL when the file lies elsewhere. */
static const char *workspace_inside(const char *folder, const char *path) {
    size_t i = 0;
    for (; folder[i]; ++i)
        if (folder[i] != path[i] && !(workspace_separator(folder[i]) && workspace_separator(path[i]))) return NULL;
    if (i && workspace_separator(folder[i - 1])) return path + i;
    return workspace_separator(path[i]) ? path + i + 1 : NULL;
}
/* The same rule that the scan of a folder follows. */
static bool workspace_ignored(const XlspConfig *config, const char *relative) {
    char name[256];
    while (*relative) {
        size_t length = 0;
        while (relative[length] && !workspace_separator(relative[length])) ++length;
        if (length < sizeof(name)) {
            memcpy(name, relative, length);
            name[length] = '\0';
            if (length && xlsp_config_should_ignore(config, name, relative[length] != '\0')) return true;
        }
        relative += length;
        if (*relative) ++relative;
    }
    return false;
}
static bool workspace_has(const XrLspServer *server, const char *path) {
    for (int i = 0; i < server->workspace_folder_count; ++i) {
        const char *relative = workspace_inside(server->workspace_folders[i].path, path);
        if (relative && !workspace_ignored(&server->config, relative)) return true;
    }
    return false;
}
/* Whatever a worker still finds out about the former file is out of date. */
static XrXirStatus workspace_drop(XrLspServer *server, const char *uri, char **path, char **canonical) {
    XrXirStatus status = xlsp_source_uri_path(server->index_resources, uri, strlen(uri), path);
    if (status == XR_XIR_OK) status = xlsp_index_file_uri(server->index_resources, *path, canonical);
    if (status != XR_XIR_OK) return status;
    xlsp_index_pool_cancel_file(server->index_pool, *path);
    return xlsp_source_index_store_remove(server->source_index, *canonical);
}
static void workspace_update(XrLspServer *server, const char *uri, bool exists) {
    char *path = NULL, *canonical = NULL;
    XrXirStatus status = workspace_drop(server, uri, &path, &canonical);
    if (status == XR_XIR_OK && exists && workspace_has(server, path)) {
        status = workspace_pool(server);
        if (status == XR_XIR_OK) status = xlsp_index_pool_submit(server->index_pool, path, canonical);
    }
    if (status != XR_XIR_OK) lsp_log("A file is missing from the index: %s (status %u)", uri, (unsigned)status);
    xr_compile_resources_free(canonical);
    xr_compile_resources_free(path);
}
XR_FUNC void xlsp_workspace_index_file(XrLspServer *server, const char *uri) {
    workspace_update(server, uri, true);
}
XR_FUNC void xlsp_workspace_forget_file(XrLspServer *server, const char *uri) {
    workspace_update(server, uri, false);
}

// ============================================================================
// Folders
// ============================================================================

static bool workspace_ignore(const char *name, bool directory, void *context) {
    return xlsp_config_should_ignore(context, name, directory);
}
static void workspace_end_progress(XrLspServer *server, const char *message) {
    xlsp_progress_end(server, server->index_progress_token, message);
    xr_free(server->index_progress_token);
    server->index_progress_token = NULL;
}
XR_FUNC void xlsp_workspace_index_folders(XrLspServer *server) {
    const char *roots[MAX_WORKSPACE_FOLDERS];
    size_t count = (size_t)server->workspace_folder_count;
    for (size_t i = 0; i < count; ++i) roots[i] = server->workspace_folders[i].path;
    if (server->index_progress_token) workspace_end_progress(server, "The workspace folders changed");
    if (!count) return;
    XlspIndexPaths paths = {0};
    XlspIndexScanOptions options = {server->index_resources, roots, count, workspace_ignore, &server->config};
    XrXirStatus status = xlsp_index_scan(&options, &paths);
    if (status == XR_XIR_OK && paths.count) {
        status = workspace_pool(server);
        if (status == XR_XIR_OK) status = xlsp_index_pool_submit_batch(server->index_pool, paths.values, paths.count);
        if (status == XR_XIR_OK) {
            server->index_percentage = 0;
            server->index_progress_token = xlsp_progress_begin(server, "Indexing", "Reading source files", true);
        }
    }
    if (status != XR_XIR_OK) lsp_log("The workspace folders are not indexed (status %u)", (unsigned)status);
    else lsp_log("Indexing %zu files in %zu folders", paths.count, count);
    xlsp_index_paths_free(&paths);
}

// ============================================================================
// Results
// ============================================================================

static void workspace_progress(XrLspServer *server) {
    uint64_t submitted = 0, completed = 0;
    xlsp_index_pool_get_progress(server->index_pool, &submitted, &completed);
    if (completed == submitted) {
        char message[64];
        snprintf(message, sizeof(message), "%zu names in %llu files", xlsp_source_index_store_count(server->source_index),
            (unsigned long long)completed);
        lsp_log("Indexed: %s", message);
        if (server->index_progress_token) workspace_end_progress(server, message);
        return;
    }
    int percentage = (int)(completed * 100 / submitted);
    if (!server->index_progress_token || percentage <= server->index_percentage) return;
    server->index_percentage = percentage;
    char message[64];
    snprintf(message, sizeof(message), "%llu/%llu files", (unsigned long long)completed, (unsigned long long)submitted);
    xlsp_progress_report(server, server->index_progress_token, message, percentage);
}
/* A file that cannot be read has no names; the others still have theirs. */
static void workspace_take(XrLspServer *server, XrLspIndexResult *result) {
    if (atomic_load(&result->cancel_requested)) return;
    XrXirStatus status = result->status;
    if (status == XR_XIR_OK && result->index) status = xlsp_source_index_store_replace(server->source_index, &result->index);
    if (status != XR_XIR_OK) lsp_log("Not indexed: %s (status %u)", result->path, (unsigned)status);
}
XR_FUNC void xlsp_workspace_receive_index(XrLspServer *server) {
    XrLspIndexResult *results = xlsp_index_pool_poll(server->index_pool);
    if (!results) return;
    for (XrLspIndexResult *result = results; result; result = result->next) workspace_take(server, result);
    xlsp_index_result_free_list(results);
    workspace_progress(server);
}
