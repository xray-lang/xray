/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_completion.h - What can be written where the cursor stands
 *
 * KEY CONCEPT:
 *   The word at the cursor is replaced by a name that the program does not
 *   have. The compiler then tells what it would have found at that place, and
 *   the parser which keywords it would have taken. So the list follows from the
 *   rules of the language and not from a second description of them.
 */
#ifndef XLSP_SOURCE_COMPLETION_H
#define XLSP_SOURCE_COMPLETION_H
#include "xlsp_source_workspace.h"

typedef struct XlspSourceCompletionRequest {
    const XrXirCompileContext *context;
    const XlspSourceCorpus *corpus; // With the one program that starts at the document
    XrLspPosition position;
    XrCompileRequestControl *control;
} XlspSourceCompletionRequest;
/* An array of completion items, which is empty inside a string, a comment or a
 * number and where the program declares a new name. A build that fails leaves
 * its step in STAGE. Failure preserves the output. */
XR_FUNC XrXirStatus xlsp_source_completion_json(const XlspSourceCompletionRequest *, XrJsonValue **, XlspWorkspaceStage *);
#endif // XLSP_SOURCE_COMPLETION_H
