/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_backing.h - One fixed prefix for typed Array tails
 *
 * KEY CONCEPT:
 *   String arrays own exactly the initialized prefix. The underlying allocation
 *   still tracks its complete capacity for extent and billing.
 */
#ifndef XNATIVE_ARRAY_BACKING_H
#define XNATIVE_ARRAY_BACKING_H
#include "xnative_string_backing.h"
#include "xnative_value_plan.h"

#include "xray_native_array.h"
#include "xray_native_place.h"

/* Capacity counts elements and is derived by prepare from the actual extent.
 * Typed factories select only their setup's descriptor. Inputs remain borrowed;
 * String producers retain each element, install it, then advance length.
 * Failure retires the initialized prefix and keeps the old slot unchanged. */
XR_FUNC XrtManagedStatus xrt_array_backing_i64_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const int64_t *, size_t count, size_t capacity);
/* Borrows an unpublished scalar tail. The caller completes it before setting
 * its length and committing the slot, or aborts the pending owner. */
XR_FUNC XrtManagedStatus xrt_array_backing_scalar_prepare(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, XrtBackingArrayKind, size_t count, XrtManagedHeader **empty_pending);
XR_FUNC XrtManagedStatus xrt_array_backing_string_map_prepare(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, size_t count, XrtManagedHeader **pending);
XR_FUNC XrtManagedStatus xrt_array_backing_string_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, XrtStringBacking *const *, size_t count, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_u8_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const uint8_t *, size_t count, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_u64_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const uint64_t *, size_t count, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_u32_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const uint32_t *, size_t count, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_f64_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const double *, size_t count, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_bool_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const uint8_t *, size_t count, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_rune_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const uint64_t *, size_t count, size_t capacity);
/* An empty Array whose allocated tail holds `capacity` rows. The capacity is
 * language-supplied rather than derived from input, so a negative request is
 * an argument failure and an unrepresentable one is an overflow failure. */
XR_FUNC XrtManagedStatus xrt_array_backing_with_capacity_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, XrtBackingArrayKind, int64_t capacity);

/* The bound Ops owns the exact inline aggregate plan and its physical schema.
 * Bind once during receiving-layout preparation, then use those Ops throughout
 * construction. Each input row has the admitted plan's size and alignment;
 * pointer fields borrow real live references for the duration of the copy. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_bind(XrtBillingOwner *,
    const XrtValuePlan *element, XrtManagedOps **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_inline_create(XrtManagedFrame *, size_t,
    XrtManagedOps *, const void *rows, size_t count, size_t capacity);
/* ABI rows are caller-stable for this synchronous construction. Pin active
 * JSON owners before resolving potentially cold receiving metadata. */
typedef struct XrtJsonArrayInputs {
    const unsigned char *rows;
    size_t count;
} XrtJsonArrayInputs;
XR_FUNC XrtManagedStatus xrt_array_json_inputs_pin(const void *, size_t, XrtJsonArrayInputs *);
XR_FUNC void xrt_array_json_inputs_drop(XrtJsonArrayInputs *);
XR_FUNC XrtManagedStatus xrt_array_backing_json_create_pinned(XrtManagedFrame *, size_t,
    XrtManagedOps *, size_t capacity, XrtJsonArrayInputs *);
XR_FUNC XrtManagedStatus xrt_array_backing_json_edit_pinned(XrtPlace, size_t temporary,
    XrtManagedOps *, const XrtJsonArrayInputs *, bool setting, int64_t index);
typedef struct XrtJsonArrayProjection {
    XrtManagedOps *ops;
    const XrtValuePlan *element;
    size_t count;
    XrtManagedStatus (*next)(void *context, const void **row);
    void *context;
} XrtJsonArrayProjection;
/* Copies exact JSON scalar rows from a pinned source while the destination
 * Root is guarded. The iterator reports failure by status and returns a null
 * row only at the end. */
XR_FUNC XrtManagedStatus xrt_array_backing_json_project(XrtManagedFrame *, size_t,
    const XrtJsonArrayProjection *);
/* The State boundary accepts only the exact runtime element identity. */
XR_FUNC const XrtValuePlan *xrt_array_backing_inline_element(const XrtManagedHeader *);
XR_FUNC bool xrt_array_backing_inline_matches(const XrtManagedHeader *, const XrtValuePlan *element);
/* A class-owned field must exclude derived rows admitted by ordinary class Arrays. */
XR_FUNC bool xrt_array_backing_sum_row_valid(const XrtValuePlanSpec *, const unsigned char *);
XR_FUNC bool xrt_array_backing_inline_exact_class_rows(const XrtManagedHeader *, const XrtValuePlan *element);
/* A synchronous row borrow. The caller keeps the Array live and may publish
 * an independent result through the ordinary owned inline destination. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_at(const XrtArrayBacking *,
    const XrtValuePlan *element, int64_t index, const void **empty_borrow);
/* Appends a borrowed Class using its verified inline Array producer and the
 * caller's distinct empty replacement slot. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_class_append(XrtPlace, XrtManagedFrame *,
    size_t temporary, XrtManagedOps *, const XrtValuePlan *element, XrtManagedHeader *item);
/* The caller keeps the exact row live throughout the append and provides its
 * empty replacement slot, including when the Array lives in a guarded field. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_aggregate_append(XrtPlace, XrtManagedFrame *,
    size_t temporary, XrtManagedOps *, const XrtValuePlan *element, const void *row);
XR_FUNC XrtManagedStatus xrt_array_backing_inline_aggregate_set(XrtPlace, XrtManagedFrame *, size_t temporary,
    XrtManagedOps *, const XrtValuePlan *element, int64_t index, const void *row);
XR_FUNC XrtManagedStatus xrt_array_backing_inline_nested_set(XrtPlace, size_t temporary,
    XrtManagedOps *, int64_t index, XrtManagedHeader *item);
XR_FUNC XrtManagedStatus xrt_array_backing_growth_capacity(size_t prefix, size_t current,
    size_t required, size_t stride, size_t *output);

/* The admitted caller supplies the source's exact kind. This constructs a new
 * same-kind COW candidate and does not modify the source or any of its owners. */
XR_FUNC XrtManagedStatus xrt_array_backing_copy_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtArrayBacking *, size_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_append_bytes_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, const XrtManagedHeader *prefix, const XrtManagedHeader *suffix);
XR_FUNC XrtManagedStatus xrt_array_backing_capacity(const XrtManagedHeader *, XrtBackingArrayKind, int64_t *);
/* Produce one owned candidate in a true-empty slot. The source remains live
 * and unchanged through both the reuse and allocation paths. */
XR_FUNC XrtManagedStatus xrt_array_backing_reserve_create(XrtManagedFrame *, size_t,
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtManagedHeader *, int64_t capacity);
XR_FUNC XrtManagedStatus xrt_array_backing_rune_at(const XrtArrayBacking *, size_t, uint64_t *);
/* Scalar bits are copied without pointer aliasing; compact scalars are zero extended. */
XR_FUNC XrtManagedStatus xrt_array_backing_read_bits(const XrtArrayBacking *,
    XrtBackingArrayKind, size_t, uint64_t *output);
XR_FUNC XrtManagedStatus xrt_array_backing_string_at(const XrtArrayBacking *, size_t,
    const XrtStringBacking **empty_borrow);
#endif // XNATIVE_ARRAY_BACKING_H
