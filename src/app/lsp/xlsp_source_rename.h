/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_rename.h - Change a name at every place, or say why not
 *
 * KEY CONCEPT:
 *   A program may have mistakes while a name in it is changed. What matters is
 *   that no use is missed: a name that could be meant where nothing is certain
 *   refuses the change, and so does a new mistake.
 */
#ifndef XLSP_SOURCE_RENAME_H
#define XLSP_SOURCE_RENAME_H
#include "xlsp_source_names.h"
#include "../../base/xjson.h"

typedef struct XlspSourceRename {
    const XrXirCompileContext *context;
    const XlspSourceCorpus *corpus;
    const XlspSourceBindings *bindings; // Of the corpus
    const XlspSourceNames *names;       // Of the bindings
    XlspSourceNamed named;              // What changes its name
    const char *replacement;
    size_t replacement_length;
    XrCompileRequestControl *control;   // Optional
} XlspSourceRename;
/* A reason that the user can act on: a static text, and its place if it has one. */
typedef struct XlspSourceRefusal {
    const char *problem; // NULL after a failure for another reason
    XlspSourceDetail detail;
} XlspSourceRefusal;
/* The edits carry the version of a file that the client has open, and null for
 * the others. They come out only when every name of the edited programs means
 * what it meant before. */
XR_FUNC XrXirStatus xlsp_source_rename_json(const XlspSourceRename *, XrJsonValue **, XlspSourceRefusal *);
/* The name at the position and its range. UNRESOLVED when it cannot be changed. */
XR_FUNC XrXirStatus xlsp_source_rename_prepare_json(const XlspSourceRename *, XrLspPosition, XrJsonValue **);

/* The parts of the decision, which look at facts alone. */
/* Whether one of the two names stands where nothing is known about it. */
XR_FUNC bool xlsp_source_rename_uncertain(const XlspSourceRename *, const char *former, const char *replacement,
    XlspSourceDetail *);
/* Whether a name means another declaration than before, which says where. */
XR_FUNC bool xlsp_source_rename_confuses(const XlspSourceRename *, const XlspSourceBindings *edited, XlspSourceDetail *);
/* Whether a check finds a mistake that was not on its line before. */
XR_FUNC XrXirStatus xlsp_source_rename_breaks(const XlspSourceRename *, const XlspSourceCorpus *edited, bool *,
    XlspSourceDetail *);
#endif // XLSP_SOURCE_RENAME_H
