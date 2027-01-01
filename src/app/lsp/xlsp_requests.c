/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_requests.c - From an admitted request to its one answer
 */
#include "xlsp_requests.h"
#include "xlsp_pending_requests.h"
#include "xlsp_protocol_output.h"
#include "xlsp_query.h"
#include "xlsp_token_update.h"
#include "../../base/xchecks.h"
#include "../../base/xmalloc.h"
#include "../../os/os_time.h"
#include <stdio.h>

typedef struct QueryTask {
    XrLspServer *server;
    XlspQueryKind kind;
    XlspRequestId id;
    XlspQuery *query;
    XrLspTask *task;
    uint64_t revision;
    XlspQueryResult result;
} QueryTask;

static uint64_t request_clock(void) {
    return xr_time_monotonic_ns() / 1000000u;
}
static void query_task_free(QueryTask *task) {
    if (!task) return;
    xjson_free(task->result.json);
    xlsp_token_update_free(task->result.token_update);
    xlsp_query_free(task->query);
    xlsp_request_id_free(&task->id);
    xr_free(task);
}
static void query_task_execute(void *data) {
    QueryTask *task = data;
    xlsp_query_run(task->query, &task->task->cancel_requested, &task->result);
    task->task->result = task;
}

/* An editor asks for colors at every edit. One that can keep its former colors
 * while the program has a mistake does not show the refusal to the user. */
static int request_error_code(const XrLspServer *server, const QueryTask *task) {
    bool tokens = task->kind == XLSP_QUERY_SEMANTIC_FULL || task->kind == XLSP_QUERY_SEMANTIC_DELTA ||
        task->kind == XLSP_QUERY_SEMANTIC_RANGE;
    if (!task->result.refused) return XLSP_ERROR_INTERNAL;
    return tokens && server->client.tokens_server_cancel ? XLSP_ERROR_SERVER_CANCELLED : XLSP_ERROR_REQUEST_FAILED;
}
/* The server stops queries itself when a text changes, and the client may ask
 * again then. Only its own cancellation is a cancellation to the client. */
static void request_answer(XrLspServer *server, QueryTask *task, const XlspPendingRequest *pending, bool ran) {
    XlspQueryResult *result = &task->result;
    if (pending->cancelled) {
        xlsp_send_refusal(server, &task->id, XLSP_ERROR_CANCELLED, "the request was cancelled");
        return;
    }
    bool current = server->source_revision == task->revision &&
        (!result->token_update || xlsp_token_update_matches(server, result->token_update));
    if (!current) {
        xlsp_send_refusal(server, &task->id, XLSP_ERROR_CONTENT_MODIFIED, "a file changed during the query");
        return;
    }
    if (!ran || result->cancelled || result->status != XR_XIR_OK) {
        const char *problem = result->problem ? result->problem : "the query was stopped";
        char reason[640];
        if (result->mistake.text[0]) snprintf(reason, sizeof(reason), "%s: %s", problem, result->mistake.text);
        else if (result->refused) snprintf(reason, sizeof(reason), "%s", problem);
        else snprintf(reason, sizeof(reason), "%s: %s (status %u)", pending->method, problem, (unsigned)result->status);
        lsp_log("%s: %s", pending->method, reason);
        /* An editor shows the text of a refusal as it is. */
        xlsp_send_refusal(server, &task->id, request_error_code(server, task), reason);
        return;
    }
    XrJsonValue *json = result->json;
    result->json = NULL;
    xlsp_send_reply(server, &task->id, json);
    if (result->token_update && !server->exit_received) xlsp_token_update_commit(server, result->token_update);
}
static void query_task_complete(void *data, void *result) {
    QueryTask *task = data;
    XrLspServer *server = task->server;
    XlspPendingRequest *pending = xlsp_pending_request_find(&server->pending_requests, &task->id);
    XR_DCHECK(pending, "a request stays pending until its query completes");
    if (!server->exit_received) {
        lsp_log("%s took %llu ms", pending->method, (unsigned long long)(request_clock() - pending->start_time));
        request_answer(server, task, pending, result != NULL);
    }
    xlsp_pending_request_remove(&server->pending_requests, &task->id);
    query_task_free(task);
}

static void request_refuse(XrLspServer *server, const XlspRequestId *id, const char *method, XlspQueryRefusal refusal) {
    char reason[192];
    const char *text = refusal == XLSP_QUERY_BAD_PARAMS ? "the parameters are not valid" :
        refusal == XLSP_QUERY_NOT_OPEN ? "the document is not open" : "there is no room for another request";
    snprintf(reason, sizeof(reason), "%s: %s", method, text);
    lsp_log("%s", reason);
    xlsp_send_refusal(server, id, refusal == XLSP_QUERY_NO_MEMORY ? XLSP_ERROR_INTERNAL : XLSP_ERROR_INVALID_PARAMS, reason);
}
/* Takes the query on success. */
static bool request_submit(XrLspServer *server, const XlspRequestId *id, const char *method, XlspQueryKind kind,
    XlspQuery *query) {
    QueryTask *task = xr_calloc(1, sizeof(*task));
    XlspRequestId slot = {0};
    if (!task) return false;
    task->server = server;
    task->kind = kind;
    task->revision = server->source_revision;
    bool named = xlsp_request_id_clone(id, &task->id) == XLSP_PROTOCOL_OK &&
        xlsp_request_id_clone(id, &slot) == XLSP_PROTOCOL_OK;
    task->task = named ? xlsp_task_new(query_task_execute, query_task_complete, task) : NULL;
    if (!task->task || !xlsp_pending_request_add(&server->pending_requests, slot, method, request_clock())) {
        xlsp_task_free(task->task);
        xlsp_request_id_free(&slot);
        query_task_free(task);
        return false;
    }
    task->query = query;
    uint64_t task_id = xlsp_async_submit(server->async, task->task);
    XR_CHECK(task_id, "the worker runs as long as the server");
    xlsp_pending_request_find(&server->pending_requests, id)->source_task_id = task_id;
    return true;
}
XR_FUNC void xlsp_request_start(XrLspServer *server, const XlspRequestId *id, const char *method,
    XlspQueryKind kind, const XrJsonValue *params) {
    XlspQuery *query = NULL;
    XlspQueryRefusal refusal = xlsp_query_capture(server, kind, params, &query);
    if (refusal == XLSP_QUERY_ACCEPTED && !request_submit(server, id, method, kind, query)) {
        xlsp_query_free(query);
        refusal = XLSP_QUERY_NO_MEMORY;
    }
    if (refusal != XLSP_QUERY_ACCEPTED) request_refuse(server, id, method, refusal);
}
XR_FUNC void xlsp_request_cancel(XrLspServer *server, const XlspRequestId *id) {
    XlspPendingRequest *pending = xlsp_pending_request_find(&server->pending_requests, id);
    if (!pending) return;
    pending->cancelled = true;
    xlsp_async_cancel_task(server->async, pending->source_task_id);
}
XR_FUNC void xlsp_requests_outdate(XrLspServer *server) {
    for (int i = 0; i < MAX_PENDING_REQUESTS; ++i) {
        const XlspPendingRequest *pending = &server->pending_requests.requests[i];
        if (pending->id.kind != XLSP_ID_NONE) xlsp_async_cancel_task(server->async, pending->source_task_id);
    }
}
