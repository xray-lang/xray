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
#include "xxir_source_calls.h"
#include "xxir_source_offers.h"
#include "xxir_source_type_facts.h"
#include "xxir_source_builtin.h"
typedef struct SourceQueryMemory { struct SourceQueryMemory *next; } SourceQueryMemory;
struct XrXirSourceSnapshot {
    XrXirCompileContext context;
    XrXirSourceView view;
    XrXirConstruction *construction;
    XrXirSourceSyntaxView syntax;
    bool syntax_ready;
    XrXirSourceCalls calls;
    bool calls_ready;
    XrXirSourceTypeFacts type_facts;
    bool type_facts_ready;
    XrXirSourceOffers offers;
    bool offers_ready;
    XrXirSourceDependencies dependencies;
    bool dependencies_ready;
    XrXirSourceDebugView debug;
    bool debug_ready;
    XrXirSourceBuiltinBinding builtin_bindings[4];
    SourceQueryMemory *memory;
};
/* Zeroed memory that lasts as long as the snapshot, or NULL for none and after
 * a failure. */
XR_FUNC void *xr_xir_source_snapshot_allocate(XrXirSourceSnapshot *snapshot, size_t count, size_t size,
    XrXirStatus *status);
struct XrXirSourceRequest;
/* Only the Core Source loader publishes this executable binding. The supplied
 * Checked owner and debug function must retain the same numerical identity. */
XR_FUNC XrXirStatus xr_xir_compile_source_builtin_bind(XrXirSourceSnapshot *,
    XrXirSourceBuiltinBinding, const XrXirModule *);
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_copy_v2(const XrXirCompileContext *context,
    const XrXirSourceView *view, const XrXirConstruction *construction, XrXirSourceSnapshot **output);
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_syntax_copy(XrXirSourceSnapshot *, const XrXirSourceSyntaxView *);
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_calls_copy(XrXirSourceSnapshot *, const XrXirSourceCalls *);
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_type_facts_copy(XrXirSourceSnapshot *, const XrXirSourceTypeFacts *);
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_debug_copy(XrXirSourceSnapshot *,
    const XrXirSourceDebugView *, const XrXirModule *);
/* Internal pre-publication attachment only. Failure preserves existing facts;
 * it never authorizes execution or mutates the checked construction owner. */
struct XrModuleGraph;
XR_FUNC XrXirStatus xr_xir_compile_source_snapshot_dependencies_copy(
    XrXirSourceSnapshot *snapshot, const struct XrModuleGraph *graph);
#endif // XXIR_SOURCE_QUERY_INTERNAL_H
