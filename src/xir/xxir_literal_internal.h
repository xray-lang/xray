/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_literal_internal.h - Owned literal definitions from genuine instance results
 *
 * KEY CONCEPT:
 *   Current verified instance owners supply values and substitutions. The same
 *   ordinary recipe writer needs no AST and preserves the generic definition.
 */
#ifndef XXIR_LITERAL_INTERNAL_H
#define XXIR_LITERAL_INTERNAL_H
#include "xxir_ctfe_instance_internal.h"
#include "xxir_construction.h"

typedef struct XirLiteralRequest {
    const XrXirCompileContext *context;
    const XirCtfeInstanceBatch *instances;
    uint32_t count;
    XrCompileRequestControl *control; /* Borrowed only during this synchronous request. */
} XirLiteralRequest;
typedef struct XirLiteralBinding {
    uint32_t definition,instance,provider;
    const XrXirType *arguments;
    uint32_t argument_count;
} XirLiteralBinding;
typedef struct XirLiteralDefinitions {
    XrXirArtifact *definition;
    XirLiteralBinding *bindings;
    uint32_t count;
} XirLiteralDefinitions;

XR_FUNC void xr_xir_compile_instance_literals_free(XirLiteralDefinitions *result);
#endif // XXIR_LITERAL_INTERNAL_H
