/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_workspace_symbols.h - Names of the workspace that contain a text
 *
 * KEY CONCEPT:
 *   The file index knows the files as they are on the disk. An open document
 *   can differ from its file, so its names come from its text instead.
 */
#ifndef XLSP_WORKSPACE_SYMBOLS_H
#define XLSP_WORKSPACE_SYMBOLS_H
#include "xlsp_document_store.h"
#include "xlsp_open_texts.h"
#include "xlsp_source_index_store.h"
#include "../../base/xcompile_request.h"
#include "../../base/xjson.h"

typedef struct XlspWorkspaceSymbols XlspWorkspaceSymbols;
/* Collects the matches of the file index, without the files that are open.
 * Only the event thread may call this. The ledger must outlive the result. */
XR_FUNC XrXirStatus xlsp_workspace_symbols_capture(XrCompileResources *, const XlspSourceIndexStore *,
    const XrLspDocTable *, const char *text, size_t length, XlspWorkspaceSymbols **);
XR_FUNC void xlsp_workspace_symbols_free(XlspWorkspaceSymbols *);
/* Any thread. The matches of the open texts come first. */
XR_FUNC XrXirStatus xlsp_workspace_symbols_json(const XlspWorkspaceSymbols *, const XlspOpenTexts *,
    XrCompileRequestControl *, XrJsonValue **);
#endif // XLSP_WORKSPACE_SYMBOLS_H
