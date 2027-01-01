/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_lenses.h - How often the declarations of a file are used
 */
#ifndef XLSP_SOURCE_LENSES_H
#define XLSP_SOURCE_LENSES_H
#include "xlsp_source_names.h"
#include "../../base/xjson.h"

typedef struct XlspSourceLenses {
    XrCompileResources *resources;
    const XlspSourceCorpus *corpus;
    const XlspSourceBindings *bindings; // Of the corpus
    const XlspSourceNames *names;       // Of the bindings
    XrCompileRequestControl *control;   // Optional
} XlspSourceLenses;
/* Marks the names that get a lens, by their number. */
XR_FUNC void xlsp_source_lenses_names(const XlspSourceLenses *, bool *names);
/* One lens for each function, class and structure of the file in question. Its
 * number is that of the references without declarations in the documents. */
XR_FUNC XrXirStatus xlsp_source_lenses_json(const XlspSourceLenses *, XrJsonValue **);
#endif // XLSP_SOURCE_LENSES_H
