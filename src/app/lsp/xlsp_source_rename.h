/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_rename.h - Source-backed rename candidate for an explicit source corpus
 *
 * KEY CONCEPT:
 *   Canonical Source owns binding semantics. Consumers retain exact owned facts
 *   and reject unavailable evidence without publishing partial edits.
 */
#ifndef XLSP_SOURCE_RENAME_H
#define XLSP_SOURCE_RENAME_H
#include "xlsp_source_bindings.h"
#include "../../base/xjson.h"
typedef struct XlspSourceRenameInput {
    XrLspPosition position;
    const char *name; // Only for a rename
    size_t name_length;
    bool prepare;     // Only say what would be renamed; null when nothing would
} XlspSourceRenameInput;
/* Every place that names the symbol in the file in question, in all files of
 * the corpus. The edited programs are checked once more, and the edits are only
 * given out when every name still means what it meant before. Edits carry the
 * version of a file that the client has open and null for the others.
 *
 * A rename that cannot be done for a reason of the program or of the new name
 * sets a static text; it is NULL after any other failure. */
XR_FUNC XrXirStatus xlsp_source_rename_json(const XrXirCompileContext *,const XlspSourceCorpus *,const XlspSourceBindings *,
    const XlspSourceRenameInput *,XrJsonValue **,const char **problem,XrCompileRequestControl *control);
#endif // XLSP_SOURCE_RENAME_H
