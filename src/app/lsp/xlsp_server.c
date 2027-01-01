/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_server.c - The state of a session and the loop that owns it
 *
 * KEY CONCEPT:
 *   One thread owns the server. It waits on one queue, which receives the
 *   messages of the client and the finished work of the other threads, and it
 *   handles one entry at a time.
 */
#include "xlsp_server.h"
#include "xlsp_async.h"
#include "xlsp_handlers_lifecycle.h"
#include "xlsp_handlers_textdoc.h"
#include "xlsp_handlers_workspace.h"
#include "xlsp_index_json.h"
#include "xlsp_index_pool.h"
#include "xlsp_protocol_output.h"
#include "xlsp_requests.h"
#include "xlsp_source_index_store.h"
#include "xlsp_workspace.h"
#include "../../api/xsource_compile.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include <stdio.h>
#include <string.h>

enum { SERVER_INPUT = 0, SERVER_OUTPUT = 1 };

// ============================================================================
// Session state
// ============================================================================

static void server_default_config(XlspConfig *config) {
    *config = (XlspConfig){
        .diagnostic_debounce_ms = 300,
        .diagnostics_enabled = true,
        .format_max_line_length = 100,
        .format_align_branch_arrows = true,
        .format_multiline_trailing_comma = true,
        .inlay_types = true,
        .inlay_parameters = true,
    };
}
XR_FUNC XrLspServer *xlsp_server_new(void) {
    XrLspServer *server = xr_calloc(1, sizeof(*server));
    if (!server) return NULL;
    server_default_config(&server->config);
    server->output = (XlspOutput){.fd = SERVER_OUTPUT, .connected = true};
    server->doc_table = xlsp_document_store_new(xlsp_document_destroy);
    server->async = xlsp_async_new();
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    if (!server->doc_table || !server->async ||
        xr_compile_resources_new(&limits, &server->index_resources) != XR_COMPILE_RESOURCE_OK ||
        xlsp_source_index_store_new(server->index_resources, &server->source_index) != XR_XIR_OK) {
        xlsp_server_free(server);
        return NULL;
    }
    return server;
}
XR_FUNC void xlsp_server_free(XrLspServer *server) {
    if (!server) return;
    server->exit_received = true;
    /* The threads that fill the queue end before the queue does. */
    xlsp_reader_stop(server->reader);
    xlsp_index_pool_free(server->index_pool);
    xlsp_async_free(server->async);
    xlsp_diagnostics_free(&server->diagnostics);
    xlsp_document_store_free(server->doc_table);
    for (int i = 0; i < server->workspace_folder_count; ++i) {
        xr_free(server->workspace_folders[i].uri);
        xr_free(server->workspace_folders[i].name);
        xr_free(server->workspace_folders[i].path);
    }
    xlsp_config_free_ignores(&server->config);
    xr_free(server->index_progress_token);
    xlsp_source_index_store_free(server->source_index);
    xr_compile_resources_release(server->index_resources);
    xr_free(server);
}
XR_FUNC void xlsp_server_sources_changed(XrLspServer *server, XlspCheckTime when) {
    ++server->source_revision;
    if (server->doc_table->doc_count > 1) server->views_old = true;
    xlsp_requests_outdate(server);
    xlsp_diagnostics_schedule(server, when);
}
XR_FUNC void xlsp_server_fail(XrLspServer *server, const char *what, unsigned status) {
    if (server->exit_received) return;
    server->exit_received = true;
    lsp_log("The session ends: %s (status %u)", what, status);
    fprintf(stderr, "xray lsp: %s (status %u)\n", what, status);
}

// ============================================================================
// Messages of the server
// ============================================================================

static void server_sent(XrLspServer *server, XrXirStatus status) {
    if (status != XR_XIR_OK) xlsp_server_fail(server, "a message cannot be sent", (unsigned)status);
}
XR_FUNC void xlsp_send_notification(XrLspServer *server, const char *method, XrJsonValue *params) {
    server_sent(server, xlsp_protocol_send_notification(server, method, params));
}
XR_FUNC void xlsp_send_request(XrLspServer *server, const char *method, XrJsonValue *params) {
    server_sent(server, xlsp_protocol_send_request(server, method, params));
}
XR_FUNC void xlsp_send_reply(XrLspServer *server, const XlspRequestId *id, XrJsonValue *result) {
    server_sent(server, xlsp_protocol_reply(server, id, result));
}
XR_FUNC void xlsp_send_refusal(XrLspServer *server, const XlspRequestId *id, int code, const char *reason) {
    server_sent(server, xlsp_protocol_refuse(server, id, code, reason));
}

XR_FUNC void xlsp_server_refresh_hints(XrLspServer *server) {
    if (server->client.refreshes_hints) xlsp_send_request(server, "workspace/inlayHint/refresh", NULL);
}
XR_FUNC void xlsp_server_refresh_views(XrLspServer *server) {
    if (!server->views_old) return;
    server->views_old = false;
    xlsp_server_refresh_hints(server);
    if (server->client.refreshes_lenses) xlsp_send_request(server, "workspace/codeLens/refresh", NULL);
    if (server->client.refreshes_tokens) xlsp_send_request(server, "workspace/semanticTokens/refresh", NULL);
}

/* Takes the value, which is NULL for the request that creates the token. */
static void progress_send(XrLspServer *server, const char *token, XrJsonValue *value, bool built) {
    XrJsonValue *params = xjson_new_object();
    built = built && params && index_json_member(params, "token", xjson_new_string(token));
    if (!built) xjson_free(value);
    else if (value) built = index_json_member(params, "value", value);
    if (!built) {
        xjson_free(params);
        xlsp_server_fail(server, "no memory for a progress message", (unsigned)XR_XIR_OUT_OF_MEMORY);
    } else if (value) xlsp_send_notification(server, "$/progress", params);
    else xlsp_send_request(server, "window/workDoneProgress/create", params);
}
static bool progress_value(const char *kind, const char *message, XrJsonValue **output) {
    XrJsonValue *value = xjson_new_object();
    *output = value;
    return value && index_json_member(value, "kind", xjson_new_string(kind)) &&
        (!message || index_json_member(value, "message", xjson_new_string(message)));
}
XR_FUNC char *xlsp_progress_begin(XrLspServer *server, const char *title, const char *message, bool cancellable) {
    if (!server->client.work_done_progress) return NULL;
    char token[32];
    snprintf(token, sizeof(token), "xray-progress-%d", ++server->progress_token_counter);
    char *name = xr_strdup(token);
    if (!name) return NULL;
    progress_send(server, token, NULL, true);
    XrJsonValue *value = NULL;
    bool built = progress_value("begin", message, &value) &&
        index_json_member(value, "title", xjson_new_string(title)) &&
        index_json_member(value, "cancellable", xjson_new_bool(cancellable)) &&
        index_json_member(value, "percentage", xjson_new_number(0));
    progress_send(server, token, value, built);
    return name;
}
XR_FUNC void xlsp_progress_report(XrLspServer *server, const char *token, const char *message, int percentage) {
    if (!token) return;
    XrJsonValue *value = NULL;
    bool built = progress_value("report", message, &value) &&
        index_json_member(value, "percentage", xjson_new_number(percentage));
    progress_send(server, token, value, built);
}
XR_FUNC void xlsp_progress_end(XrLspServer *server, const char *token, const char *message) {
    if (!token) return;
    XrJsonValue *value = NULL;
    bool built = progress_value("end", message, &value);
    progress_send(server, token, value, built);
}

// ============================================================================
// Messages of the client
// ============================================================================

typedef struct QueryMethod {
    const char *name;
    XlspQueryKind kind;
} QueryMethod;
/* Each of these must be announced in the answer to `initialize`. */
static const QueryMethod query_methods[] = {
    {"textDocument/definition", XLSP_QUERY_DEFINITION},
    {"textDocument/references", XLSP_QUERY_REFERENCES},
    {"textDocument/documentHighlight", XLSP_QUERY_HIGHLIGHTS},
    {"textDocument/hover", XLSP_QUERY_HOVER},
    {"textDocument/signatureHelp", XLSP_QUERY_SIGNATURE},
    {"textDocument/prepareCallHierarchy", XLSP_QUERY_CALL_PREPARE},
    {"callHierarchy/incomingCalls", XLSP_QUERY_CALL_INCOMING},
    {"callHierarchy/outgoingCalls", XLSP_QUERY_CALL_OUTGOING},
    {"textDocument/prepareTypeHierarchy", XLSP_QUERY_TYPE_PREPARE},
    {"typeHierarchy/supertypes", XLSP_QUERY_TYPE_SUPERTYPES},
    {"typeHierarchy/subtypes", XLSP_QUERY_TYPE_SUBTYPES},
    {"textDocument/codeLens", XLSP_QUERY_CODE_LENS},
    {"textDocument/rename", XLSP_QUERY_RENAME},
    {"textDocument/prepareRename", XLSP_QUERY_PREPARE_RENAME},
    {"textDocument/semanticTokens/full", XLSP_QUERY_SEMANTIC_FULL},
    {"textDocument/semanticTokens/full/delta", XLSP_QUERY_SEMANTIC_DELTA},
    {"textDocument/semanticTokens/range", XLSP_QUERY_SEMANTIC_RANGE},
    {"textDocument/documentLink", XLSP_QUERY_DOCUMENT_LINKS},
    {"textDocument/foldingRange", XLSP_QUERY_FOLDING},
    {"textDocument/selectionRange", XLSP_QUERY_SELECTION},
    {"textDocument/documentSymbol", XLSP_QUERY_DOCUMENT_SYMBOLS},
    {"textDocument/formatting", XLSP_QUERY_FORMATTING},
    {"textDocument/onTypeFormatting", XLSP_QUERY_ON_TYPE},
    {"workspace/symbol", XLSP_QUERY_WORKSPACE_SYMBOLS},
    {"textDocument/completion", XLSP_QUERY_COMPLETION},
    {"textDocument/inlayHint", XLSP_QUERY_INLAY},
};
XR_STATIC_ASSERT(sizeof(query_methods) / sizeof(query_methods[0]) == XLSP_QUERY_COUNT, "every query has one method");

static void handle_cancel_request(XrLspServer *server, XrJsonValue *params) {
    XlspRequestId id = {0};
    if (params && xlsp_request_id_parse(params, &id) == XLSP_PROTOCOL_OK && xlsp_request_id_valid(&id))
        xlsp_request_cancel(server, &id);
    xlsp_request_id_free(&id);
}
static void handle_cancel_progress(XrLspServer *server, XrJsonValue *params) {
    const char *token = params ? xjson_get_string(params, "token") : NULL;
    if (token && server->index_progress_token && !strcmp(token, server->index_progress_token))
        xlsp_index_pool_cancel_all(server->index_pool);
}
static void handle_exit(XrLspServer *server, XrJsonValue *params) {
    (void)params;
    server->exit_received = true;
}
typedef struct NotificationMethod {
    const char *name;
    void (*handle)(XrLspServer *server, XrJsonValue *params);
} NotificationMethod;
static const NotificationMethod notification_methods[] = {
    {"textDocument/didChange", xlsp_handle_td_did_change},
    {"$/cancelRequest", handle_cancel_request},
    {"textDocument/didOpen", xlsp_handle_td_did_open},
    {"textDocument/didClose", xlsp_handle_td_did_close},
    {"workspace/didChangeWatchedFiles", xlsp_handle_ws_did_change_watched_files},
    {"workspace/didChangeWorkspaceFolders", xlsp_handle_ws_did_change_workspace_folders},
    {"workspace/didChangeConfiguration", xlsp_handle_ws_did_change_configuration},
    {"window/workDoneProgress/cancel", handle_cancel_progress},
    {"initialized", xlsp_handle_lc_initialized},
    {"exit", handle_exit},
};

/* A client may send any notification; the unknown ones have no effect. */
static void server_notify(XrLspServer *server, const char *method, XrJsonValue *params) {
    bool early = !server->initialized && strcmp(method, "exit");
    if (early || (server->shutdown_received && strcmp(method, "exit"))) return;
    for (size_t i = 0; i < sizeof(notification_methods) / sizeof(notification_methods[0]); ++i) {
        if (strcmp(notification_methods[i].name, method)) continue;
        notification_methods[i].handle(server, params);
        return;
    }
}
static void server_initialize(XrLspServer *server, const XlspRequestId *id, XrJsonValue *params) {
    XrJsonValue *result = NULL;
    XrXirStatus status = xlsp_handle_lc_initialize(server, params, &result);
    if (status == XR_XIR_OK) {
        xlsp_send_reply(server, id, result);
        return;
    }
    bool wrong = status == XR_XIR_BAD_STRUCTURE || status == XR_XIR_BAD_VALUE;
    xlsp_send_refusal(server, id, wrong ? XLSP_ERROR_INVALID_PARAMS : XLSP_ERROR_INTERNAL,
        wrong ? "initialize: the parameters are not valid" : "initialize: the workspace cannot be used");
}
/* The first request is `initialize` and the last one `shutdown`. */
static void server_request(XrLspServer *server, const XlspRequestId *id, const char *method, XrJsonValue *params) {
    bool initialize = !strcmp(method, "initialize");
    if (server->shutdown_received || (initialize && server->initialized)) {
        xlsp_send_refusal(server, id, XLSP_ERROR_INVALID_REQUEST,
            server->shutdown_received ? "the server was shut down" : "the server is initialized already");
        return;
    }
    if (initialize) {
        server_initialize(server, id, params);
        return;
    }
    if (!server->initialized) {
        xlsp_send_refusal(server, id, XLSP_ERROR_NOT_INITIALIZED, "the server is not initialized");
        return;
    }
    if (!strcmp(method, "shutdown")) {
        server->shutdown_received = true;
        xlsp_send_reply(server, id, NULL);
        return;
    }
    for (size_t i = 0; i < XLSP_QUERY_COUNT; ++i) {
        if (strcmp(query_methods[i].name, method)) continue;
        xlsp_request_start(server, id, query_methods[i].name, query_methods[i].kind, params);
        return;
    }
    if (server->client.code_actions && !strcmp(method, "textDocument/codeAction")) {
        xlsp_diagnostics_actions(server, id, params);
        return;
    }
    xlsp_send_refusal(server, id, XLSP_ERROR_METHOD_NOT_FOUND, "the server has no such method");
}
static void server_message(XrLspServer *server, XrJsonValue *message) {
    XlspProtocolEnvelope envelope = {0};
    switch (xlsp_protocol_envelope_decode(message, &envelope)) {
    case XLSP_PROTOCOL_OK: break;
    case XLSP_PROTOCOL_OUT_OF_MEMORY:
        xlsp_server_fail(server, "no memory for a message", (unsigned)XR_XIR_OUT_OF_MEMORY);
        return;
    case XLSP_PROTOCOL_BAD_ARGUMENT:
        xlsp_send_refusal(server, NULL, XLSP_ERROR_INVALID_REQUEST, "not a message of the protocol");
        return;
    default: return; // Nobody waits for an answer
    }
    if (envelope.kind == XLSP_ENVELOPE_REQUEST) server_request(server, &envelope.id, envelope.method, envelope.params);
    else if (envelope.kind == XLSP_ENVELOPE_NOTIFICATION) server_notify(server, envelope.method, envelope.params);
    xlsp_protocol_envelope_clear(&envelope);
}
static void server_receive(void *context, XlspReaderEvent event, XrJsonValue *message, const char *reason) {
    XrLspServer *server = context;
    if (server->exit_received) return;
    switch (event) {
    case XLSP_READER_MESSAGE: server_message(server, message); break;
    case XLSP_READER_INVALID_JSON:
        xlsp_send_refusal(server, NULL, XLSP_ERROR_PARSE, "the message is not JSON");
        break;
    case XLSP_READER_END:
        lsp_log("The client closed the connection");
        server->exit_received = true;
        break;
    case XLSP_READER_FAILED: xlsp_server_fail(server, reason, 0); break;
    }
}

// ============================================================================
// Loop
// ============================================================================

XR_FUNC int xlsp_server_run(XrLspServer *server) {
    XR_DCHECK(server && !server->reader, "a session runs once");
    if (!xlsp_transport_prepare_stdio()) xlsp_server_fail(server, "the standard streams cannot be used", 0);
    else {
        server->reader = xlsp_reader_start(server->async, SERVER_INPUT, server_receive, server);
        if (!server->reader) xlsp_server_fail(server, "the reading thread cannot start", 0);
    }
    while (!server->exit_received) {
        switch (xlsp_async_wait(server->async, xlsp_diagnostics_delay(server))) {
        case XLSP_WAIT_COMPLETED: break;
        case XLSP_WAIT_WOKEN: xlsp_workspace_receive_index(server); break;
        case XLSP_WAIT_TIMEOUT: xlsp_diagnostics_start_due(server); break;
        }
    }
    lsp_log("The session ended %s", server->shutdown_received ? "in order" : "without a shutdown");
    return server->shutdown_received ? 0 : 1;
}
