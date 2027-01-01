/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_requests.h - Requests that the worker answers
 *
 * KEY CONCEPT:
 *   Every request gets exactly one answer, whatever happens to its query. An
 *   answer that was computed from a former state is never sent.
 */
#ifndef XLSP_REQUESTS_H
#define XLSP_REQUESTS_H
#include "xlsp_query_params.h"
#include "xlsp_server.h"

/* Starts the query or refuses the request at once. The method is a static text. */
XR_FUNC void xlsp_request_start(XrLspServer *server, const XlspRequestId *id, const char *method,
    XlspQueryKind kind, const XrJsonValue *params);
/* The client has lost interest. An unknown id has no effect. */
XR_FUNC void xlsp_request_cancel(XrLspServer *server, const XlspRequestId *id);
/* The state has changed, so no query that runs can still be used. */
XR_FUNC void xlsp_requests_outdate(XrLspServer *server);
#endif // XLSP_REQUESTS_H
