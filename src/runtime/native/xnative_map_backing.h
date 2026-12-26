/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_map_backing.h - Fixed String-key owners with independent insertion order
 *
 * KEY CONCEPT:
 *   The storage of Map<string, i64>. A row owns its key, and its value,
 *   bucket, insertion order and rank are numbers.
 */
#ifndef XNATIVE_MAP_BACKING_H
#define XNATIVE_MAP_BACKING_H
#include "xnative_string_backing.h"
#include "xnative_place.h"

#include "xray_native_map.h"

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
/* The same entries and room in another Map. */
XR_FUNC XrtManagedStatus xrt_map_backing_copy_create(
    const XrtBackingTypes *, const XrtMapBacking *, XrtManagedHeader **empty);
XR_FUNC bool xrt_map_ops_match(const XrtManagedOps *);
#endif // XNATIVE_MAP_BACKING_H
