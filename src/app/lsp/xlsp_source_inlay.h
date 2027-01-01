/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_inlay.h - Words that an editor shows between those of the text
 */
#ifndef XLSP_SOURCE_INLAY_H
#define XLSP_SOURCE_INLAY_H
#include "xlsp_source_query.h"

typedef struct XlspSourceInlayRequest {
    const char *uri;
    size_t uri_length;
    XrLspRange range;
    bool types;      // Of names whose type the text does not show
    bool parameters; // That take a bare literal, in a call with several arguments
} XlspSourceInlayRequest;
/* What the program does not explain has no hint. */
XR_FUNC XrXirStatus xlsp_source_inlay_json(const XlspSourceSnapshot *, const XlspSourceInlayRequest *, XrJsonValue **output);
#endif // XLSP_SOURCE_INLAY_H
