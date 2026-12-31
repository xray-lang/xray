/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_match_internal.h - Operation-owned active matching stacks
 *
 * KEY CONCEPT:
 *   Scratch stores only capacity; every invocation recomputes its type proof.
 */
#ifndef XTY_MATCH_INTERNAL_H
#define XTY_MATCH_INTERNAL_H
#include "xty_pool.h"
#include "xcompile_scratch.h"
struct TypeMatchMemory;
typedef struct XrXirTypeMatchScratch {
    XrCompileResources *resources;
    struct TypeMatchMemory *memory;
} XrXirTypeMatchScratch;
typedef struct XirTypeMatchRead {
    const XrXirTypes *source_types,*actual_types;
    const XrXirType *arguments;
    uint32_t argument_count;
    XrXirType expected,actual;
    XirReadScratch *memory;
    bool open_wait; /* the actual type may leave open whether a call of it waits */
} XirTypeMatchRead;
XR_FUNC XrXirStatus xir_type_match_read(const XrXirCompileContext *context,const XirTypeMatchRead *request);
/* The declaration reader borrows the current request and finite work counter;
 * no cancellation state or matching fact survives the synchronous call. */
/* Several projections in one proof debit the same remaining work. */
XR_FUNC XrXirStatus xir_type_match_read_metered(const XrXirCompileContext *context,
    const XirTypeMatchRead *request,XrCompileRequestControl *control,
    void *owner,XrXirNominalMatch nominal_match,uint64_t *remaining);
XR_FUNC XrXirStatus xir_type_match_read_controlled(const XrXirCompileContext *context,
    const XirTypeMatchRead *request,XrCompileRequestControl *control,
    void *owner,XrXirNominalMatch nominal_match);
/* An independent receiving pool must agree on the owner of every nominal
 * used by the declared type. The name-comparison allowance can span reads. */
XR_FUNC XrXirStatus xir_type_match_read_identities(const XrXirCompileContext *context,
    const XirTypeMatchRead *request, XrCompileRequestControl *control, uint64_t *nominal_work);
/* The operation borrows its live ledger and excludes concurrent users. Active
 * invocations claim distinct blocks, including nested destination matching. */
XR_FUNC XrXirStatus xr_xir_compile_type_substitution_matches_between_scratch(
    const XrXirCompileContext *context, const XrXirTypes *source_types,
    const XrXirTypes *types, const XrXirType *arguments, uint32_t count,
    XrXirType expected, XrXirType actual, XrXirTypeMatchScratch *scratch);
/* Only after all invocations have returned. No proof survives this operation. */
XR_FUNC void xr_xir_type_match_scratch_free(XrXirTypeMatchScratch *scratch);
#endif // XTY_MATCH_INTERNAL_H
