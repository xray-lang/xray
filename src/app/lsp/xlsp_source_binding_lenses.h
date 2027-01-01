/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlsp_source_binding_lenses.h - Complete CodeLens counts from Source bindings
 *
 * KEY CONCEPT:
 *   Declaration display and reference counts consume canonical Source facts
 *   directly; semantic-token classification supplies no prerequisite authority.
 */
#ifndef XLSP_SOURCE_BINDING_LENSES_H
#define XLSP_SOURCE_BINDING_LENSES_H
#include "xlsp_source_bindings.h"
#include "../../base/xjson.h"
/* One lens for each function, class and structure of the file in question, with
 * the number of places in all programs that name it. */
XR_FUNC XrXirStatus xlsp_source_binding_lenses_json(XrCompileResources *,const XlspSourceCorpus *,
    const XlspSourceBindings *,XrJsonValue **,XrCompileRequestControl *control);
#endif // XLSP_SOURCE_BINDING_LENSES_H
