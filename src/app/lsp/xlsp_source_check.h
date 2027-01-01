/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_check.h - Every mistake in the open documents and what they import
 *
 * KEY CONCEPT:
 *   One check reads all open texts at once and yields one list for each file.
 *   It is a function of its input and knows neither the server nor the queue.
 */
#ifndef XLSP_SOURCE_CHECK_H
#define XLSP_SOURCE_CHECK_H
#include "xlsp_source_query.h"
#include "../../base/xcompile_request.h"
#include "../../base/xjson.h"

typedef struct XlspFileDiagnostics {
    char *uri;
    bool open;          // An input document, whose version the list belongs to
    int version;
    /* The `diagnostics` array. NULL for a document whose check could not be
     * finished, so that nothing is known about it. */
    XrJsonValue *list;
} XlspFileDiagnostics;
typedef struct XlspSourceCheck {
    /* The input documents in their order, then the other files with mistakes. */
    XlspFileDiagnostics *files;
    size_t count, capacity;
    size_t unfinished;  // Documents without a list
    XrXirStatus reason; // Why the last of those has none
} XlspSourceCheck;

/* A mistake of the program is a result and not a failure. A failed or
 * cancelled check leaves the output empty. */
XR_FUNC XrXirStatus xlsp_source_check_run(const XrXirCompileContext *,const XlspSourceDocument *,size_t,
    XrCompileRequestControl *,XlspSourceCheck *);
XR_FUNC void xlsp_source_check_free(XlspSourceCheck *);
#endif // XLSP_SOURCE_CHECK_H
