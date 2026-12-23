/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_collection.h - Exact collection types and syntactic constant key facts
 */
#ifndef XXIR_TYPED_COLLECTION_H
#define XXIR_TYPED_COLLECTION_H
#include "xxir.h"
#include "../base/xcompile_request.h"
typedef enum XrXirTypedCollectionKind { XR_XIR_TYPED_COLLECTION_ARRAY,XR_XIR_TYPED_COLLECTION_MAP } XrXirTypedCollectionKind;
typedef struct XrXirTypedCollectionEntry {
    XrXirType key,value;
    XrXirConstantKey constant;
    bool spread;
} XrXirTypedCollectionEntry;
typedef struct XrXirTypedCollectionInput {
    XrXirTypedCollectionKind kind;
    XrXirType expected;
    bool has_expected;
    const XrXirTypedCollectionEntry *entries;
    uint32_t count;
} XrXirTypedCollectionInput;
typedef struct XrXirTypedCollection {
    XrXirTypedCollectionKind kind;
    XrXirType key,value;
    uint32_t count,operands;
} XrXirTypedCollection;
typedef enum XrXirTypedCollectionErrorKind {
    XR_XIR_TYPED_COLLECTION_OK,XR_XIR_TYPED_COLLECTION_EMPTY,XR_XIR_TYPED_COLLECTION_KEY_TYPE,
    XR_XIR_TYPED_COLLECTION_VALUE_TYPE,XR_XIR_TYPED_COLLECTION_DUPLICATE,XR_XIR_TYPED_COLLECTION_CONTEXT,
    XR_XIR_TYPED_COLLECTION_SPREAD_SOURCE,XR_XIR_TYPED_COLLECTION_NONVALUE
} XrXirTypedCollectionErrorKind;
typedef struct XrXirTypedCollectionError {
    XrXirTypedCollectionErrorKind kind;
    XrXirType expected,actual;
    uint32_t first,second;
} XrXirTypedCollectionError;
struct XrXirImplementationTable;
typedef struct XrXirTypedArrayInterface {
    uint32_t declaration,count;
    uint32_t *implementations,*ordinals;
} XrXirTypedArrayInterface;
/* For an Array without a common class, find a single direct, closed interface
 * shared by every distinct concrete class. The returned declaration is one
 * based. No witness or competing witnesses leave it zero. This observation
 * grants neither conversion nor dispatch authority. The implementation
 * order is canonical within the verified table. The caller owns the result
 * and frees it after copying the selected identities into its own storage. */
XR_FUNC XrXirStatus xr_xir_typed_array_shared_interface(const XrXirCompileContext *,const XrXirTypes *,
    const struct XrXirImplementationTable *,const XrXirTypedCollectionInput *,XrCompileRequestControl *,XrXirTypedArrayInterface *);
XR_FUNC void xr_xir_typed_array_interface_free(XrXirTypedArrayInterface *);
typedef struct XrXirTypedInterfaceCall {
    uint32_t requirement,member;
    XrXirType result;
} XrXirTypedInterfaceCall;
XR_FUNC XrXirStatus xr_xir_typed_interface_call(const XrXirTypes *,uint32_t,XrXirLiteral,
    XrCompileRequestControl *,XrXirTypedInterfaceCall *);
XR_FUNC XrXirStatus xr_xir_typed_interface_target(const XrXirModule *,const XrXirTypedInterfaceCall *,
    uint32_t,XrXirType,XrCompileRequestControl *,uint32_t *);
/* Explicit items and whole-collection spreads share one effective type
 * projection. Semantic failures use ordinal zero for caller remapping. */
XR_FUNC XrXirStatus xr_xir_typed_collection_entry_types(const XrXirTypes *,XrXirTypedCollectionKind,
    const XrXirTypedCollectionEntry *,XrXirTypedCollection *,XrXirTypedCollectionError *);
/* The checked node owns scalar facts by value and retains no input pointer.
 * Resource/cancellation failure preserves both outputs; semantic failure
 * supplies ordinals for the bridge's actual source spans. */
XR_FUNC XrXirStatus xr_xir_typed_collection_check(const XrXirCompileContext *,const XrXirTypes *,
    const XrXirTypedCollectionInput *,XrCompileRequestControl *,XrXirTypedCollection *,XrXirTypedCollectionError *);
#endif
