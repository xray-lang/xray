/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_query_params.h - The kinds of queries and what the client sends with each
 */
#ifndef XLSP_QUERY_PARAMS_H
#define XLSP_QUERY_PARAMS_H
#include "xlsp_types.h"
#include "../../base/xjson.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum XlspQueryKind {
    XLSP_QUERY_DEFINITION,
    XLSP_QUERY_REFERENCES,
    XLSP_QUERY_HIGHLIGHTS,
    XLSP_QUERY_HOVER,
    XLSP_QUERY_SIGNATURE,
    XLSP_QUERY_CALL_PREPARE,
    XLSP_QUERY_CALL_INCOMING,
    XLSP_QUERY_CALL_OUTGOING,
    XLSP_QUERY_TYPE_PREPARE,
    XLSP_QUERY_TYPE_SUPERTYPES,
    XLSP_QUERY_TYPE_SUBTYPES,
    XLSP_QUERY_CODE_LENS,
    XLSP_QUERY_RENAME,
    XLSP_QUERY_PREPARE_RENAME,
    XLSP_QUERY_SEMANTIC_FULL,
    XLSP_QUERY_SEMANTIC_DELTA,
    XLSP_QUERY_SEMANTIC_RANGE,
    XLSP_QUERY_DOCUMENT_LINKS,
    XLSP_QUERY_FOLDING,
    XLSP_QUERY_SELECTION,
    XLSP_QUERY_DOCUMENT_SYMBOLS,
    XLSP_QUERY_FORMATTING,
    XLSP_QUERY_ON_TYPE,
    XLSP_QUERY_WORKSPACE_SYMBOLS,
    XLSP_QUERY_COMPLETION,
    XLSP_QUERY_INLAY,
    XLSP_QUERY_COUNT
} XlspQueryKind;

/* A field is set when the query has it. Texts and arrays borrow the JSON. */
typedef struct XlspQueryParams {
    const char *uri; // The document, or the file of a hierarchy item
    size_t uri_length;
    XrLspPosition position;
    XrLspRange range;
    const XrJsonValue *positions;
    bool include_declaration;
    const char *text; // New name, search text or number of the former tokens
    size_t text_length;
    int tab_size;
    bool insert_spaces;
    char trigger;
} XlspQueryParams;

/* Checks presence, type and range of every field that the query needs. False
 * without output when the client sent something else. */
XR_FUNC bool xlsp_query_params_decode(XlspQueryKind kind, const XrJsonValue *params, XlspQueryParams *output);
/* The document and the range of `textDocument/codeAction`, and whether the client
 * wants fixes: it may ask for actions of some kinds only. */
XR_FUNC bool xlsp_code_action_params_decode(const XrJsonValue *params, XlspQueryParams *output, bool *fixes);
#endif // XLSP_QUERY_PARAMS_H
