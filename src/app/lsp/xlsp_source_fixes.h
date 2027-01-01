/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_fixes.h - The changes that take the shown mistakes back
 *
 * KEY CONCEPT:
 *   A check yields the mistakes together with their fixes. The server keeps
 *   the fixes of the last check and answers from them, so that a fix is never
 *   offered for a mistake that the editor does not show.
 */
#ifndef XLSP_SOURCE_FIXES_H
#define XLSP_SOURCE_FIXES_H
#include "xlsp_source_query.h"
#include "../../base/xjson.h"

typedef struct XlspSourceFix {
    char *uri, *message; // The mistake
    XrLspRange range;
    char *title, *target, *text; // What to do in which file
    XrLspRange place;
    bool open; // The file is an open document, whose version the place belongs to
    int version;
} XlspSourceFix;
typedef struct XlspSourceFixes {
    XlspSourceFix *items;
    size_t count, capacity;
} XlspSourceFixes;

/* Copies every text. False when there is no memory; the list stays as it was. */
XR_FUNC bool xlsp_source_fixes_add(XlspSourceFixes *fixes, const XlspSourceFix *fix);
XR_FUNC void xlsp_source_fixes_free(XlspSourceFixes *fixes);
/* A mistake as the editor gets it: one item of `diagnostics`. NULL without memory. */
XR_FUNC XrJsonValue *xlsp_source_mistake_json(XrLspRange range, const char *message);
/* The code actions for the mistakes that a cursor or a selection is at. */
XR_FUNC XrXirStatus xlsp_source_fixes_json(const XlspSourceFixes *fixes, const char *uri, XrLspRange range, XrJsonValue **output);
#endif // XLSP_SOURCE_FIXES_H
