/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_query.h - One question of the client, captured and answered apart
 *
 * KEY CONCEPT:
 *   The event thread copies everything that the answer depends on. The worker
 *   then computes the answer from the copy alone, so the client can go on
 *   editing meanwhile.
 */
#ifndef XLSP_QUERY_H
#define XLSP_QUERY_H
#include "xlsp_open_texts.h"
#include "xlsp_query_params.h"
#include "xlsp_server.h"
#include <stdatomic.h>

typedef struct XlspQuery XlspQuery;
typedef struct XlspTokenUpdate XlspTokenUpdate;
typedef struct XlspQueryResult {
    XrXirStatus status;
    const char *problem;           // Static text when the status is not OK
    XlspSourceMistake mistake;     // Of the program, which explains the problem; may be empty
    bool refused;                  // For a reason of the program or the request, not of the server
    bool cancelled;                // Goes before every other outcome
    XrJsonValue *json;             // Owned; present only on success
    XlspTokenUpdate *token_update; // Owned; becomes valid with the answer
} XlspQueryResult;

/* What a query is made from. All of it is copied except the texts, which the
 * query takes over. The configuration and the folders matter to queries over
 * whole projects, the former tokens to semantic ones. */
typedef struct XlspQueryInput {
    XrXirCompileContext context;
    XlspQueryKind kind;
    const XrJsonValue *params;
    XlspOpenTexts **texts;
    const XlspConfig *config;
    const XlspWorkspaceFolder *folders;
    size_t folder_count;
    const XlspSourceTokens *former_tokens;
    uint32_t former_result_id;
} XlspQueryInput;

typedef enum XlspQueryRefusal {
    XLSP_QUERY_ACCEPTED,
    XLSP_QUERY_BAD_PARAMS, // The client sent something that the protocol does not allow
    XLSP_QUERY_NOT_OPEN,   // The named document is not open
    XLSP_QUERY_NO_MEMORY
} XlspQueryRefusal;
XR_FUNC XlspQueryRefusal xlsp_query_new(const XlspQueryInput *, XlspQuery **);
/* The same from the state of the server. Only the event thread may call this. */
XR_FUNC XlspQueryRefusal xlsp_query_capture(const XrLspServer *, XlspQueryKind, const XrJsonValue *params, XlspQuery **);
/* Runs once, on any thread. The cancellation flag must stay until the return. */
XR_FUNC void xlsp_query_run(XlspQuery *, const _Atomic bool *cancel, XlspQueryResult *);
XR_FUNC void xlsp_query_free(XlspQuery *);
#endif // XLSP_QUERY_H
