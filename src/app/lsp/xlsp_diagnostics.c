/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_diagnostics.c - One check task at a time and the lists that the client holds
 */
#include "xlsp_diagnostics.h"
#include "xlsp_index_json.h"
#include "xlsp_open_texts.h"
#include "xlsp_protocol_output.h"
#include "xlsp_query_params.h"
#include "xlsp_server.h"
#include "xlsp_source_check.h"
#include "../../api/xsource_compile.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../os/os_time.h"
#include "../../types/xcompile_memory.h"

struct XlspPublishedDiagnostics {
    char *uri;
    char *list;      // The serialized array
    bool open;
    int version;
    bool seen;       // Listed by the check that is being published
    XlspPublishedDiagnostics *next;
};
typedef struct DiagnosticCheck {
    XrLspServer *server;
    XrCompileResources *resources;
    XlspOpenTexts *texts;
    XrLspTask *task;
    uint64_t revision;
    XrXirStatus status;
    XlspSourceCheck result;
} DiagnosticCheck;

// ---------------------------------------------------------------------------
// Lists that the client holds
// ---------------------------------------------------------------------------

static void published_free(XlspPublishedDiagnostics *entry) {
    if (!entry) return;
    xr_free(entry->uri);
    xr_free(entry->list);
    xr_free(entry);
}
XR_FUNC void xlsp_diagnostics_free(XlspDiagnostics *diagnostics) {
    xlsp_source_fixes_free(&diagnostics->fixes);
    while (diagnostics->published) {
        XlspPublishedDiagnostics *entry = diagnostics->published;
        diagnostics->published = entry->next;
        published_free(entry);
    }
}
static XlspPublishedDiagnostics **published_find(XlspDiagnostics *diagnostics, const char *uri) {
    XlspPublishedDiagnostics **link = &diagnostics->published;
    while (*link && strcmp((*link)->uri, uri)) link = &(*link)->next;
    return link;
}
static bool diagnostics_send(XrLspServer *server, const char *uri, bool open, int version, XrJsonValue *list) {
    XrJsonValue *params = xjson_new_object();
    bool built = params && index_json_member(params, "uri", xjson_new_string(uri)) &&
        (!open || index_json_member(params, "version", xjson_new_number(version)));
    if (!built) xjson_free(list);
    else built = index_json_member(params, "diagnostics", list);
    if (!built) {
        xjson_free(params);
        xlsp_server_fail(server, "no memory for diagnostics", (unsigned)XR_XIR_OUT_OF_MEMORY);
        return false;
    }
    xlsp_send_notification(server, "textDocument/publishDiagnostics", params);
    return !server->exit_received;
}
/* The client keeps a list until it gets another one for the same file. */
static void published_retract(XrLspServer *server, XlspPublishedDiagnostics **link) {
    XlspPublishedDiagnostics *entry = *link;
    *link = entry->next;
    if (strcmp(entry->list, "[]")) (void)diagnostics_send(server, entry->uri, false, 0, xjson_new_array());
    published_free(entry);
}
XR_FUNC void xlsp_diagnostics_clear(XrLspServer *server) {
    xlsp_source_fixes_free(&server->diagnostics.fixes);
    while (server->diagnostics.published) published_retract(server, &server->diagnostics.published);
}
static bool published_remember(XlspDiagnostics *diagnostics, const XlspFileDiagnostics *file, char *text) {
    XlspPublishedDiagnostics *entry = xr_calloc(1, sizeof(*entry));
    if (!entry) { xr_free(text); return false; }
    *entry = (XlspPublishedDiagnostics){.uri = xr_strdup(file->uri), .list = text, .open = file->open,
        .version = file->version, .seen = true};
    if (!entry->uri) { published_free(entry); return false; }
    entry->next = diagnostics->published;
    diagnostics->published = entry;
    return true;
}
/* Sends the list when it differs from what the client has. An empty list is
 * sent for every new version of an open document, so that the client knows
 * that this version is correct. */
static void diagnostics_publish_file(XrLspServer *server, XlspFileDiagnostics *file) {
    XlspDiagnostics *diagnostics = &server->diagnostics;
    XlspPublishedDiagnostics **link = published_find(diagnostics, file->uri), *former = *link;
    if (!file->list) {
        if (former) former->seen = true;
        return;
    }
    char *text = xjson_stringify(file->list, NULL);
    if (!text) {
        xlsp_server_fail(server, "no memory for diagnostics", (unsigned)XR_XIR_OUT_OF_MEMORY);
        return;
    }
    if (former && former->open == file->open && former->version == file->version && !strcmp(former->list, text)) {
        former->seen = true;
        xr_free(text);
        return;
    }
    if (former) {
        *link = former->next;
        published_free(former);
    }
    XrJsonValue *list = file->list;
    file->list = NULL;
    if (!published_remember(diagnostics, file, text)) {
        xjson_free(list);
        xlsp_server_fail(server, "no memory for diagnostics", (unsigned)XR_XIR_OUT_OF_MEMORY);
        return;
    }
    (void)diagnostics_send(server, file->uri, file->open, file->version, list);
}
static void diagnostics_publish(XrLspServer *server, XlspSourceCheck *check) {
    XlspDiagnostics *diagnostics = &server->diagnostics;
    for (XlspPublishedDiagnostics *entry = diagnostics->published; entry; entry = entry->next) entry->seen = false;
    for (size_t i = 0; i < check->count && !server->exit_received; ++i)
        diagnostics_publish_file(server, &check->files[i]);
    /* An unfinished document may still have mistakes in the files it imports. */
    for (XlspPublishedDiagnostics **link = &diagnostics->published; *link && !server->exit_received;) {
        if ((*link)->seen || check->unfinished) link = &(*link)->next;
        else published_retract(server, link);
    }
    xlsp_source_fixes_free(&diagnostics->fixes);
    diagnostics->fixes = check->fixes;
    check->fixes = (XlspSourceFixes){0};
    diagnostics->fixed_revision = server->source_revision;
}
XR_FUNC void xlsp_diagnostics_actions(XrLspServer *server, const XlspRequestId *id, const XrJsonValue *params) {
    static const XlspSourceFixes none = {0};
    const XlspDiagnostics *diagnostics = &server->diagnostics;
    XlspQueryParams read = {0};
    bool fixes = false;
    if (!xlsp_code_action_params_decode(params, &read, &fixes)) {
        xlsp_send_refusal(server, id, XLSP_ERROR_INVALID_PARAMS, "textDocument/codeAction: the parameters are not valid");
        return;
    }
    const bool current = fixes && diagnostics->fixed_revision == server->source_revision;
    XrJsonValue *list = NULL;
    const XrXirStatus status = xlsp_source_fixes_json(current ? &diagnostics->fixes : &none, read.uri, read.range, &list);
    if (status == XR_XIR_OK) xlsp_send_reply(server, id, list);
    else xlsp_server_fail(server, "no memory for code actions", (unsigned)status);
}

// ---------------------------------------------------------------------------
// The check
// ---------------------------------------------------------------------------

static bool check_cancel_poll(const void *context) {
    return xlsp_task_is_cancelled(context);
}
static void check_free(DiagnosticCheck *check) {
    if (!check) return;
    xlsp_source_check_free(&check->result);
    xlsp_open_texts_free(check->texts);
    xr_compile_resources_release(check->resources);
    xr_free(check);
}
static void check_execute(void *data) {
    DiagnosticCheck *check = data;
    XrCompileRequestControl control = {0};
    const XrCompileRequestOptions options = {.cancel_poll = check_cancel_poll, .cancel_context = check->task,
        .deadline_mode = XR_COMPILE_DEADLINE_NONE};
    XrXirCompileContext context = {check->resources, xr_xir_compile_default_limits()};
    uint64_t start = xr_time_monotonic_ms();
    check->status = xir_compile_resource_status(xr_compile_request_control_init(&options, &control));
    size_t count = 0;
    const XlspSourceDocument *documents = xlsp_open_texts_items(check->texts, &count);
    if (check->status == XR_XIR_OK)
        check->status = xlsp_source_check_run(&context, documents, count, &control, &check->result);
    lsp_log("Checked %zu documents in %llu ms (status %u)", count,
        (unsigned long long)(xr_time_monotonic_ms() - start), (unsigned)check->status);
    check->task->result = check;
}
static void check_complete(void *data, void *result) {
    DiagnosticCheck *check = data;
    XrLspServer *server = check->server;
    const bool wanted = server->diagnostics.task_id == check->task->task_id;
    if (wanted) server->diagnostics.task_id = 0;
    if (!wanted || !result || server->exit_received || check->revision != server->source_revision) {
        check_free(check);
        return;
    }
    if (check->status != XR_XIR_OK) lsp_log("Diagnostics failed (status %u)", (unsigned)check->status);
    else {
        if (check->result.unfinished)
            lsp_log("%zu documents have no diagnostics (status %u)", check->result.unfinished, (unsigned)check->result.reason);
        diagnostics_publish(server, &check->result);
        xlsp_server_refresh_views(server);
    }
    check_free(check);
}
static XrXirStatus check_start(XrLspServer *server) {
    DiagnosticCheck *check = xr_calloc(1, sizeof(*check));
    if (!check) return XR_XIR_OUT_OF_MEMORY;
    check->server = server;
    check->revision = server->source_revision;
    XrCompileResourceLimits limits = xr_source_compile_default_resource_limits();
    XrXirStatus status = xir_compile_resource_status(xr_compile_resources_new(&limits, &check->resources));
    if (status == XR_XIR_OK) status = xlsp_open_texts_capture(check->resources, server->doc_table, &check->texts);
    if (status == XR_XIR_OK) {
        check->task = xlsp_task_new(check_execute, check_complete, check);
        if (!check->task) status = XR_XIR_OUT_OF_MEMORY;
    }
    if (status == XR_XIR_OK) {
        server->diagnostics.task_id = xlsp_async_submit(server->async, check->task);
        if (server->diagnostics.task_id) return XR_XIR_OK;
        xlsp_task_free(check->task);
        status = XR_XIR_BUDGET;
    }
    check_free(check);
    return status;
}
XR_FUNC void xlsp_diagnostics_schedule(XrLspServer *server, XlspCheckTime when) {
    XlspDiagnostics *diagnostics = &server->diagnostics;
    if (diagnostics->task_id) {
        (void)xlsp_async_cancel_task(server->async, diagnostics->task_id);
        diagnostics->task_id = 0;
    }
    uint64_t pause = when == XLSP_CHECK_NOW ? 0 : (uint64_t)server->config.diagnostic_debounce_ms;
    diagnostics->deadline = xr_time_monotonic_ms() + pause;
    diagnostics->due = true;
}
XR_FUNC uint64_t xlsp_diagnostics_delay(const XrLspServer *server) {
    const XlspDiagnostics *diagnostics = &server->diagnostics;
    if (!diagnostics->due) return XLSP_WAIT_FOREVER;
    uint64_t now = xr_time_monotonic_ms();
    return now >= diagnostics->deadline ? 0 : (diagnostics->deadline - now) * UINT64_C(1000000);
}
XR_FUNC void xlsp_diagnostics_start_due(XrLspServer *server) {
    XlspDiagnostics *diagnostics = &server->diagnostics;
    if (!diagnostics->due || xr_time_monotonic_ms() < diagnostics->deadline) return;
    diagnostics->due = false;
    if (server->shutdown_received || server->exit_received) return;
    if (!server->config.diagnostics_enabled) {
        xlsp_server_refresh_views(server); // No check will say that the texts are settled
        return;
    }
    if (!server->doc_table->doc_count) {
        xlsp_diagnostics_clear(server);
        return;
    }
    XrXirStatus status = check_start(server);
    if (status != XR_XIR_OK) lsp_log("Diagnostics were not started (status %u)", (unsigned)status);
}
