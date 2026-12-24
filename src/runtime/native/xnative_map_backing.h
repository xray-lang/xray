/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_map_backing.h - Fixed String-key owners with independent insertion order
 *
 * KEY CONCEPT:
 *   The scalar layout owns each key. The String layout owns each key and
 *   value. Bucket, insertion order and rank are scalar indexes.
 */
#ifndef XNATIVE_MAP_BACKING_H
#define XNATIVE_MAP_BACKING_H
#include "xnative_string_backing.h"
#include "xnative_place.h"

#include "xray_native_map.h"

typedef struct XrtValuePlan XrtValuePlan;
typedef struct XrtBoundJsonMap XrtBoundJsonMap;
typedef struct XrtBoundRecordMap XrtBoundRecordMap;
typedef struct XrtBoundInlineArray XrtBoundInlineArray;

/* Keys are admitted live String borrows. Equal bytes replace the value while
 * preserving the first stored key and its insertion position. Hashing uses the
 * existing deterministic FNV64 content seed, with no new per-instance seed. */
XR_FUNC XrtManagedStatus xrt_map_backing_create(
    const XrtBackingTypes *, XrtStringBacking *const *keys, const int64_t *, size_t count, XrtManagedHeader **empty);
/* Explicit entries remain distinct from overwriting spreads. Duplicate output
 * changes only on DUPLICATE_KEY and names the first and second explicit input
 * ordinals. All failures preserve the old slot and retire this pending value. */
XR_FUNC XrtManagedStatus xrt_map_backing_literal_create(
    const XrtBackingTypes *, const XrtMapLiteral *, const XrtMapLiteralInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
/* Synchronous constructor pins precede every allocator callback. Retain either
 * holds all inputs or refunds its prefix; release consumes that complete hold.
 * The caller still supplies real typed borrows, not arbitrary pointer bytes. */
XR_FUNC XrtManagedStatus xrt_map_literal_inputs_retain(const XrtMapLiteral *,
    const XrtMapLiteralInput *, size_t *capacity);
XR_FUNC void xrt_map_literal_inputs_drop(const XrtMapLiteral *, const XrtMapLiteralInput *);
/* A miss publishes value=0 and found=false; a failure leaves both unchanged. */
XR_FUNC XrtManagedStatus xrt_map_backing_get(const XrtMapBacking *,
    const XrtStringBacking *, int64_t *value, bool *found);
/* The caller holds an independent Map pin before preparing backing types and
 * until the Array commits or aborts. Keys retain their own String references. */
XR_FUNC XrtManagedStatus xrt_map_backing_snapshot_held(
    const XrtBackingTypes *, const XrtMapBacking *, bool keys, XrtManagedHeader **empty);
/* The entry at an insertion position below the length. */
XR_FUNC const XrtMapBackingRow *xrt_map_backing_at(const XrtMapBacking *, size_t ordinal);
XR_FUNC XrtManagedStatus xrt_map_backing_display_held(
    const XrtBackingTypes *, const XrtMapBacking *, XrtManagedHeader **empty);

/* The caller already owns mutation authority for the actual binding. A borrow
 * never grants it. No allocation occurs; OK with applied=false requires COW or
 * growth. Missing removal and empty clear complete without a write or detach.
 * Removed is published only when the operation actually completes. */
XR_FUNC XrtManagedStatus xrt_map_backing_try_update(XrtMapBacking *,
    const XrtMapUpdate *, bool *applied, bool *removed);
/* The caller supplies an admitted local binding of the real private Frame,
 * whose domain stays held through key retirement. With OK and applied=false
 * a normal replacement is still needed. */
XR_FUNC XrtManagedStatus xrt_map_try_update_local(XrtManagedFrame *,
    size_t binding, const XrtMapUpdate *, bool *applied, bool *removed);
/* All candidate key owners are installed before one commit. Source and RHS
 * borrows remain live through that commit; failure preserves the old binding
 * and retires only this call's pending candidate. Call try_update first to avoid
 * allocating a candidate for an already complete no-op. */
XR_FUNC XrtManagedStatus xrt_map_backing_update_create(
    const XrtBackingTypes *, const XrtMapBacking *, const XrtMapUpdate *, bool *removed, XrtManagedHeader **empty);
/* The caller already owns mutation authority for this exact String/I64 Map
 * binding. REPLACE is consumed at begin; no extra source retain forces COW.
 * Publication precedes old-owner retirement, and failure preserves the binding
 * and removed. A guarded external binding's domain rejects reentry through
 * allocation and retirement. */
XR_FUNC XrtManagedStatus xrt_map_update_place(XrtPlace,
    const XrtBackingTypes *, const XrtMapUpdate *, bool *removed);
/* String-valued maps retain both row owners. Lookup keeps misses distinct
 * from an owned empty String and only publishes a result owner on a hit. */
XR_FUNC XrtManagedStatus xrt_map_string_value_ops(XrtBillingOwner *, XrtManagedOps **);
XR_FUNC bool xrt_map_string_value_matches(const XrtManagedHeader *);
XR_FUNC bool xrt_map_scalar_ops_match(const XrtManagedOps *);
/* Bool uses the ordered scalar row with a distinct owner and values 0 or 1. */
XR_FUNC XrtManagedStatus xrt_map_bool_value_ops(XrtBillingOwner *, XrtManagedOps **);
XR_FUNC bool xrt_map_bool_ops_match(const XrtManagedOps *);
XR_FUNC XrtManagedStatus xrt_map_bool_set_place(XrtPlace,
    XrtBillingOwner *, const XrtStringBacking *, bool);
XR_FUNC XrtManagedStatus xrt_map_bool_literal_inputs_retain(const XrtMapLiteral *,
    const XrtMapLiteralInput *, size_t *);
XR_FUNC XrtManagedStatus xrt_map_bool_literal_create(XrtManagedOps *,
    const XrtMapLiteral *, const XrtMapLiteralInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_bool_get(const XrtMapBacking *, const XrtStringBacking *, bool *, bool *);
/* F64 values occupy the same byte lane as i64, with an independent owner. */
XR_FUNC XrtManagedStatus xrt_map_f64_value_ops(XrtBillingOwner *, XrtManagedOps **);
XR_FUNC bool xrt_map_f64_ops_match(const XrtManagedOps *);
XR_FUNC XrtManagedStatus xrt_map_f64_literal_inputs_retain(const XrtMapLiteral *,
    const XrtMapLiteralInput *, size_t *);
XR_FUNC XrtManagedStatus xrt_map_f64_literal_create(XrtManagedOps *,
    const XrtMapLiteral *, const XrtMapLiteralInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_f64_from_arrays_held(XrtManagedOps *,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_f64_set_bits_place(XrtPlace,
    XrtBillingOwner *, const XrtStringBacking *, int64_t bits);
XR_FUNC XrtManagedStatus xrt_map_f64_get_bits(const XrtMapBacking *, const XrtStringBacking *, int64_t *, bool *);
XR_FUNC bool xrt_map_string_ops_match(const XrtManagedOps *);
/* Both input arrays remain live and unchanged through the synchronous call. */
XR_FUNC XrtManagedStatus xrt_map_string_create(XrtManagedOps *,
    XrtStringBacking *const *, XrtStringBacking *const *, size_t, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_string_literal_inputs_retain(const XrtMapLiteral *,
    const XrtMapStringLiteralInput *, size_t *);
XR_FUNC void xrt_map_string_literal_inputs_drop(const XrtMapLiteral *, const XrtMapStringLiteralInput *);
XR_FUNC XrtManagedStatus xrt_map_string_literal_create(XrtManagedOps *,
    const XrtMapLiteral *, const XrtMapStringLiteralInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
/* Both Array headers remain retained until this construction returns. */
XR_FUNC XrtManagedStatus xrt_map_string_from_arrays_held(XrtManagedOps *,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_bool_from_arrays_held(XrtManagedOps *,
    const XrtManagedHeader *keys, const XrtManagedHeader *values, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_string_get(
    const XrtMapBacking *, const XrtStringBacking *, bool *, XrtManagedHeader **empty);
/* The caller holds mutation authority for the actual binding. A unique Map
 * with room is edited in place; otherwise a copy replaces it. */
XR_FUNC XrtManagedStatus xrt_map_string_set_place(XrtPlace,
    XrtBillingOwner *, const XrtStringBacking *key, const XrtStringBacking *value);
/* A record Map and each immutable value box hold the same exact record plan.
 * The first carrier admits records with fixed owner offsets. */
XR_FUNC XrtManagedStatus xrt_map_record_value_ops(XrtBillingOwner *, const XrtValuePlan *, XrtManagedOps **);
XR_FUNC const XrtValuePlan *xrt_map_record_ops_plan(const XrtManagedOps *);
XR_FUNC const XrtValuePlan *xrt_map_record_value_plan(const XrtManagedHeader *);
XR_FUNC XrtManagedStatus xrt_map_record_box_bind(XrtBillingOwner *, const XrtValuePlan *, XrtManagedOps **);
/* Scratch is an independent, empty payload home for the same plan. It is
 * emptied on return. Snapshot the row before the allocation can call out. */
XR_FUNC XrtManagedStatus xrt_map_record_box_create(
    XrtManagedOps *, const void *row, void *scratch, XrtManagedHeader **empty);
typedef struct XrtMapRecordInput {
    XrtStringBacking *key;
    XrtManagedHeader *box;
} XrtMapRecordInput;
/* Entries are stable through the call. Their key and box owners are pinned
 * before any allocation callback, including on partial construction. */
XR_FUNC XrtManagedStatus xrt_map_record_create(XrtManagedOps *,
    const XrtMapRecordInput *, size_t, XrtManagedHeader **empty);
/* Row addresses name fully initialized typed values. The caller's scratch
 * array and row bytes stay stable through callbacks; this call holds the
 * selected owners independently through construction and cleanup. */
XR_FUNC XrtManagedStatus xrt_map_record_literal_values_create(const XrtBoundRecordMap *,
    const XrtMapLiteral *, const XrtMapRecordValueInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
typedef XrtManagedStatus (*XrtMapRecordResolve)(void *, XrtBoundRecordMap *);
/* Resolve the record Map binding, then build the literal. A failure is
 * recorded on the current execution and returns NULL. */
XR_FUNC XrtManagedHeader *xrt_map_record_literal_values_publish(
    const XrtMapLiteral *, const XrtMapRecordValueInput *, XrtMapRecordResolve, void *, uint32_t);
/* A miss preserves the empty output. On a hit the caller owns the copied row. */
XR_FUNC XrtManagedStatus xrt_map_record_get(const XrtMapBacking *, const XrtValuePlan *,
    const XrtStringBacking *, void *output, bool *);
/* The caller holds the Map borrow until finished with this borrowed row. */
XR_FUNC XrtManagedStatus xrt_map_record_at(const XrtMapBacking *, const XrtValuePlan *,
    const XrtStringBacking *, const void **empty);
/* The caller supplies a writable binding and the already bound descriptor
 * for this record type. */
XR_FUNC XrtManagedStatus xrt_map_record_set_place(XrtPlace,
    XrtManagedOps *, const XrtMapRecordInput *);
XR_FUNC XrtManagedStatus xrt_map_record_set_value(XrtPlace,
    const XrtBoundRecordMap *, const XrtStringBacking *, const void *row);
/* JSON scalar Map rows hold an immutable box bound to the same exact value
 * plan as the Map. Both descriptors own independent leases on that plan. */
typedef struct XrtMapJsonLiteralInput {
    XrtMapLiteralSource source;
    XrtManagedHeader *value;
} XrtMapJsonLiteralInput;
XR_FUNC XrtManagedStatus xrt_map_json_value_ops(XrtBillingOwner *, const XrtValuePlan *, XrtManagedOps **);
XR_FUNC const XrtValuePlan *xrt_map_json_ops_plan(const XrtManagedOps *);
XR_FUNC const XrtValuePlan *xrt_map_json_value_plan(const XrtManagedHeader *);
XR_FUNC bool xrt_map_json_value_matches(const XrtManagedHeader *, const XrtValuePlan *);
XR_FUNC XrtManagedStatus xrt_map_json_box_bind(XrtBillingOwner *, const XrtValuePlan *, XrtManagedOps **);
XR_FUNC XrtManagedStatus xrt_map_json_box_create(XrtManagedOps *, const void *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_map_json_literal_create(XrtManagedOps *,
    const XrtMapLiteral *, const XrtMapJsonLiteralInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);

typedef XrtManagedStatus (*XrtMapJsonResolve)(void *, XrtBoundJsonMap *);
/* Resolve the JSON Map binding, then build the literal. A failure is
 * recorded on the current execution and returns NULL. */
XR_FUNC XrtManagedHeader *xrt_map_json_literal_values_publish(const XrtMapLiteral *,
    const XrtMapJsonValueInput *, XrtMapJsonResolve, void *, uint32_t source);
XR_FUNC XrtManagedStatus xrt_map_json_literal_values_retain(const XrtMapLiteral *,
    const XrtMapJsonValueInput *, const XrtBoundJsonMap *);
XR_FUNC void xrt_map_json_literal_values_drop(const XrtMapLiteral *,
    const XrtMapJsonValueInput *, const XrtBoundJsonMap *);
XR_FUNC XrtManagedStatus xrt_map_json_literal_values_create(const XrtBoundJsonMap *,
    const XrtMapLiteral *, const XrtMapJsonValueInput *, XrtMapLiteralDuplicate *, XrtManagedHeader **empty);
/* Passing a null output tests presence. A miss does not write the payload. The
 * receiver and key are synchronous, live borrows. */
XR_FUNC XrtManagedStatus xrt_map_json_get(const XrtMapBacking *, const XrtValuePlan *,
    const XrtStringBacking *, void *output, bool *found);
/* Exactly one result is requested. A successful key read transfers ownership. */
XR_FUNC XrtManagedStatus xrt_map_json_at(const XrtMapBacking *, const XrtValuePlan *,
    int64_t ordinal, XrtManagedHeader **key, void *value);
XR_FUNC XrtManagedStatus xrt_map_json_values_held(
    const XrtMapBacking *, const XrtBoundInlineArray *, XrtManagedHeader **empty);
typedef struct XrtMapValuesResolver {
    XrtManagedStatus (*resolve)(void *, XrtBoundInlineArray *);
    void *context;
} XrtMapValuesResolver;
/* Binds the receiving Array while holding the Map across cold allocation.
 * A failure is recorded on the current execution and returns NULL. */
XR_FUNC XrtManagedHeader *xrt_map_json_values_publish(const XrtManagedHeader *,
    const XrtMapValuesResolver *, uint32_t source);
typedef struct XrtMapJsonUpdate {
    XrtMapJsonResolve resolve;
    void *context;
    XrtMapUpdateKind operation;
    const XrtStringBacking *key;
    const void *scalar;
} XrtMapJsonUpdate;
/* The resolver returns borrowed descriptors that remain live for the call.
 * It may allocate while the binding and keyed operand are held. It reports
 * failures by status so the update can unwind. */
XR_FUNC XrtManagedStatus xrt_map_json_update_place(XrtPlace,
    const XrtMapJsonUpdate *, bool *removed);
#endif // XNATIVE_MAP_BACKING_H
