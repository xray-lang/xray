/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_references.h - The places of a name as locations of the protocol
 */
#ifndef XLSP_SOURCE_REFERENCES_H
#define XLSP_SOURCE_REFERENCES_H
#include "xlsp_source_names.h"
#include "../../base/xjson.h"

/* Every place once, file by file, with those that reach the name through an
 * import. A file outside of the documents, as one of the library, is read for
 * its places and left out when it has changed. */
XR_FUNC XrXirStatus xlsp_source_references_json(XrCompileResources *, const XlspSourceCorpus *, const XlspSourceBindings *,
    const XlspSourceNames *, size_t name, bool include_declaration, XrJsonValue **);
#endif // XLSP_SOURCE_REFERENCES_H
