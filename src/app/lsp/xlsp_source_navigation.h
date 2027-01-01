/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#ifndef XLSP_SOURCE_NAVIGATION_H
#define XLSP_SOURCE_NAVIGATION_H
#include "xlsp_source_query.h"
#include "../../base/xjson.h"
/* Union actual root closures, deduplicating URI/range under the same ledger.
 * Every closure containing the selected document must resolve the same target.
 * mode: 0 definition, 1 references, 2 same-document read/write highlights. */
XR_FUNC XrXirStatus xlsp_source_navigation_many_json(XrCompileResources *,
    XlspSourceSnapshot *const *,size_t,const char *,size_t,XrLspPosition,unsigned,bool,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_hover_many_json(XrCompileResources *,
    XlspSourceSnapshot *const *,size_t,const char *,size_t,XrLspPosition,XrJsonValue **);
XR_FUNC XrXirStatus xlsp_source_tokens_json(XrCompileResources *,const XlspSourceTokens *,
    const XlspSourceTokens *,uint32_t,bool,const XrLspRange *,XrJsonValue **);
#endif
