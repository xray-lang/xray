/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_query_internal.h - Source-owner snapshot publication boundary
 *
 * KEY CONCEPT:
 *   Publication copies only semantic facts, using the source owner's resource context.
 */
#ifndef XXIR_SOURCE_QUERY_INTERNAL_H
#define XXIR_SOURCE_QUERY_INTERNAL_H
#include "xxir_source_query.h"
#include "xxir_source_dependencies.h"
#include "xxir_source_observed.h"
#include "xxir_source_builtin.h"
typedef struct SourceQueryMemory { struct SourceQueryMemory *next; } SourceQueryMemory;
struct XrXirSourceSnapshot {
    XrXirCompileContext context;
    XrXirSourceView view;
    XrXirSourceObserved observed;
    XrXirSourceDependencies dependencies;
    bool dependencies_ready;
    XrXirSourceDebugView debug;
    bool debug_ready;
    XrXirSourceBuiltinBinding builtin_bindings[4];
    SourceQueryMemory *memory;
};
struct XrXirSourceRequest;
/* Only the Core Source loader publishes this executable binding. The supplied
 * Checked owner and debug function must retain the same numerical identity. */
XR_FUNC XrXirStatus xr_xir_compile_source_builtin_bind(XrXirSourceSnapshot *,
    XrXirSourceBuiltinBinding, const XrXirModule *);
/* OBSERVED may be NULL. */
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_copy(const XrXirCompileContext *context,
    const XrXirSourceView *view, const XrXirSourceObserved *observed, XrXirSourceSnapshot **output);
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_debug_copy(XrXirSourceSnapshot *,
    const XrXirSourceDebugView *, const XrXirModule *);
/* Internal pre-publication attachment only. Failure preserves existing facts;
 * it never authorizes execution or mutates the checked construction owner. */
struct XrModuleGraph;
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_dependencies_copy(
    XrXirSourceSnapshot *snapshot, const struct XrModuleGraph *graph);
#endif // XXIR_SOURCE_QUERY_INTERNAL_H
