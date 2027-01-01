/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#ifndef XLSP_SOURCE_LINKS_H
#define XLSP_SOURCE_LINKS_H
#include "xlsp_source_imports.h"

typedef struct XlspSourceLinks XlspSourceLinks;
/* The files that the imports of one document name, resolved as the compiler
 * does with the project of the document and the open documents. An import that
 * leads to no file has no link. Other documents whose project cannot be used
 * are left out. */
XR_FUNC XrXirStatus xlsp_source_links_build(const XrXirCompileContext *,const XlspSourceDocument *,size_t,size_t,XlspSourceLinks **);
/* Complete independently owned JSON; failure preserves an empty output. */
XR_FUNC XrXirStatus xlsp_source_links_json(const XlspSourceLinks *,XrJsonValue **);
XR_FUNC void xlsp_source_links_free(XlspSourceLinks *);
#endif // XLSP_SOURCE_LINKS_H
