/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_initialization.h - Compiler-owned detached initialization obligations
 */
#ifndef XXIR_INITIALIZATION_H
#define XXIR_INITIALIZATION_H
#include "xxir.h"

/* A source-owned snapshot; never serialized or admitted as executable XIR.
 * It keeps its own numbering. Its checkpoint denotes the state before the
 * indexed instruction of the parent, or of the executable function. */
typedef struct XrXirInitializationRegion {
    struct XrXirInitializationRegion *next, *parent;
    XrXirFunction function;
    uint32_t *values; /* The executable name of each of its values, or UINT32_MAX. */
    uint32_t first_instruction, first_block, checkpoint;
} XrXirInitializationRegion;

/* Requires structurally checked executable input and compiler-owned regions.
 * The function index names the executable owner; diagnostics are output only. */
XR_FUNC XrXirStatus xr_xir_compile_initialization_check(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function, const XrXirInitializationRegion *regions, XrXirDiagnostic *diagnostic);
/* Requires a module that passed structural verification. WAITS holds one byte
 * for each instruction of the function where a cancelled task can stop. Checks
 * that no unwind tree reads a value that one of those points has moved away or
 * not yet initialized. */
XR_FUNC XrXirStatus xir_compile_unwind_values_check(const XrXirCompileContext *compile_context, const XrXirModule *module, uint32_t function, const uint8_t *waits, XrXirDiagnostic *diagnostic);
#endif // XXIR_INITIALIZATION_H
