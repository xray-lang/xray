/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_handlers_lifecycle.c - What the client can do and where its files are
 */
#include "xlsp_handlers_lifecycle.h"
#include "xlsp_server.h"
#include "xlsp_source_initialize.h"
#include "xlsp_watcher_registration.h"
#include "xlsp_workspace.h"
#include "../../api/xsource_compile.h"
#include "../../types/xcompile_memory.h"

XR_FUNC XrXirStatus xlsp_handle_lc_initialize(XrLspServer *server, XrJsonValue *params, XrJsonValue **result) {
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrCompileResources *resources = NULL;
    XlspSourceInitialize *owner = NULL;
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_new(&limits, &resources));
    if (status == XR_XIR_OK) status = xlsp_source_initialize_prepare(resources, server, params, &owner);
    if (status == XR_XIR_OK) status = xlsp_source_initialize_commit(owner, server, result);
    xlsp_source_initialize_free(owner);
    xr_compile_resources_release(resources);
    if (status != XR_XIR_OK) {
        lsp_log("Initialization failed (status %u)", (unsigned)status);
        return status;
    }
    /* The first folder with an [lsp] section decides. */
    for (int i = 0; i < server->workspace_folder_count; ++i) {
        lsp_log("Workspace folder: %s", server->workspace_folders[i].path);
        if (server->config_loaded || !xlsp_config_load_from_toml(&server->config, server->workspace_folders[i].path)) continue;
        server->config_loaded = true;
        lsp_log("The configuration comes from this folder");
    }
    server->project = server->config;
    server->project.ignore_patterns = NULL;
    server->project.ignore_pattern_count = server->project.ignore_pattern_capacity = 0;
    return XR_XIR_OK;
}

XR_FUNC void xlsp_handle_lc_initialized(XrLspServer *server, XrJsonValue *params) {
    (void)params;
    if (server->client.watched_files) {
        XrJsonValue *registration = xlsp_watcher_registration_params();
        if (registration) xlsp_send_request(server, "client/registerCapability", registration);
        else xlsp_server_fail(server, "no memory for the file watchers", (unsigned)XR_XIR_OUT_OF_MEMORY);
    }
    xlsp_workspace_index_folders(server);
}
