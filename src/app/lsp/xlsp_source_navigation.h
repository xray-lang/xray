/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#ifndef XLSP_SOURCE_NAVIGATION_H
#define XLSP_SOURCE_NAVIGATION_H
#include "xlsp_source_query.h"
#include "../../base/xjson.h"
/* Each program with the document has to mean the same. */
XR_FUNC XrXirStatus xlsp_source_definition_many_json(XrCompileResources *,
    XlspSourceSnapshot *const *,size_t,const char *,size_t,XrLspPosition,XrJsonValue **);
/* The places of the name in the document alone, as reads and writes. */
XR_FUNC XrXirStatus xlsp_source_highlights_many_json(XrCompileResources *,
    XlspSourceSnapshot *const *,size_t,const char *,size_t,XrLspPosition,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_hover_many_json(XrCompileResources *,
    XlspSourceSnapshot *const *,size_t,const char *,size_t,XrLspPosition,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_tokens_json(XrCompileResources *,const XlspSourceTokens *,
    const XlspSourceTokens *,uint32_t,bool,const XrLspRange *,XrJsonValue **);
#endif
