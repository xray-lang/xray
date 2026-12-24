/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_scalar_core.h - One numeric and predecessor-aware instruction kernel
 *
 * KEY CONCEPT:
 *   Compiler and runtime use the same actual values and target frame offsets.
 */
#ifndef XXIR_SCALAR_CORE_H
#define XXIR_SCALAR_CORE_H
#include "xxir.h"
#include "xxir_scalar.h"
typedef struct XirScalarCoreRun {
    const XrXirModule *module;
    const XrXirFunction *function;
    const XrXirFunctionLayout *layout;
    void *frame;
    const XrXirTypeArena *arena;
    XrCompileResources *compile_resources;
    const XrXirType *binding_cells; /* The Cell type that holds a binding of each type. */
} XirScalarCoreRun;
typedef enum XirScalarCoreActionKind { XIR_SCALAR_CONTINUE, XIR_SCALAR_RETURN } XirScalarCoreActionKind;
typedef struct XirScalarCoreAction { XirScalarCoreActionKind kind;XrXirValue value; } XirScalarCoreAction;
/* Generic runtime equality keeps its own arena/domain admission. Only its
 * canonical bool/integer/Rune leaf operation shares this numeric implementation. */
XR_FUNC XrXirRunStatus xir_scalar_core_equal(XrXirType type,int64_t left,int64_t right,bool *output);
XR_FUNC XrXirRunStatus xir_scalar_core_edge(XirScalarCoreRun *run,uint32_t instruction,uint32_t target);
XR_FUNC XrXirRunStatus xir_scalar_core_step(XirScalarCoreRun *run,uint32_t *instruction,XirScalarCoreAction *action);
#endif // XXIR_SCALAR_CORE_H
