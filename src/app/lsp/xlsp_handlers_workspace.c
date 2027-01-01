/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_handlers_workspace.c - Changes of files, folders and settings
 */
#include "xlsp_handlers_workspace.h"
#include "xlsp_server.h"
#include "xlsp_source_folders.h"
#include "xlsp_source_settings.h"
#include "xlsp_source_watch.h"
#include "xlsp_workspace.h"
#include "../../api/xsource_compile.h"
#include "../../types/xcompile_memory.h"
#include <string.h>

static XrXirStatus workspace_ledger(XrCompileResources **resources) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    return xir_compile_resource_status(xr_compile_resources_new(&limits, resources));
}
static bool workspace_is_source(const char *path) {
    size_t length = strlen(path);
    return length > 3 && !strcmp(path + length - 3, ".xr");
}

/* The text of an open document counts, not its file. Saving one changes
 * nothing that the server knows. */
XR_FUNC void xlsp_handle_ws_did_change_watched_files(XrLspServer *server, XrJsonValue *params) {
    XrCompileResources *resources = NULL;
    XlspSourceWatch *batch = NULL;
    XrXirStatus status = workspace_ledger(&resources);
    if (status == XR_XIR_OK) status = xlsp_source_watch_read(resources, params, &batch);
    if (status != XR_XIR_OK) lsp_log("File changes were not understood (status %u)", (unsigned)status);
    size_t count = 0;
    const XlspSourceWatchEvent *events = xlsp_source_watch_items(batch, &count);
    bool changed = false;
    for (size_t i = 0; i < count; ++i) {
        if (workspace_is_source(events[i].path)) {
            if (events[i].kind == LSP_FILE_CHANGE_DELETED) xlsp_workspace_forget_file(server, events[i].uri);
            else xlsp_workspace_index_file(server, events[i].uri);
        }
        if (!xlsp_document_get(server, events[i].uri)) changed = true;
    }
    if (changed) {
        server->views_old = true;
        xlsp_server_sources_changed(server, XLSP_CHECK_NOW);
    }
    xlsp_source_watch_free(batch);
    xr_compile_resources_release(resources);
}

XR_FUNC void xlsp_handle_ws_did_change_workspace_folders(XrLspServer *server, XrJsonValue *params) {
    XrCompileResources *resources = NULL;
    XlspSourceFolders *folders = NULL;
    bool changed = false;
    XrXirStatus status = workspace_ledger(&resources);
    if (status == XR_XIR_OK) status = xlsp_source_folders_read(resources, server, params, &folders);
    if (status == XR_XIR_OK) status = xlsp_source_folders_commit(folders, server, &changed);
    if (status != XR_XIR_OK) lsp_log("The workspace folders stay as they were (status %u)", (unsigned)status);
    xlsp_source_folders_free(folders);
    xr_compile_resources_release(resources);
    if (!changed) return;
    xlsp_workspace_index_folders(server);
    server->views_old = true;
    xlsp_server_sources_changed(server, XLSP_CHECK_NOW);
}

/* Without an `xray` section the notification is about somebody else. */
XR_FUNC void xlsp_handle_ws_did_change_configuration(XrLspServer *server, XrJsonValue *params) {
    XrCompileResources *resources = NULL;
    XlspSourceSettings *settings = NULL;
    XrXirStatus status = workspace_ledger(&resources);
    if (status == XR_XIR_OK) status = xlsp_source_settings_read(resources, xjson_get(params, "settings"), &settings);
    if (status == XR_XIR_OK) {
        const bool shown = server->config.diagnostics_enabled;
        const bool types = server->config.inlay_types, parameters = server->config.inlay_parameters;
        xlsp_source_settings_apply(settings, &server->project, &server->config);
        if (types != server->config.inlay_types || parameters != server->config.inlay_parameters) xlsp_server_refresh_hints(server);
        if (shown && !server->config.diagnostics_enabled) xlsp_diagnostics_clear(server);
        if (shown != server->config.diagnostics_enabled) xlsp_diagnostics_schedule(server, XLSP_CHECK_NOW);
    } else if (status != XR_XIR_UNRESOLVED) lsp_log("The settings stay as they were (status %u)", (unsigned)status);
    xlsp_source_settings_free(settings);
    xr_compile_resources_release(resources);
}
