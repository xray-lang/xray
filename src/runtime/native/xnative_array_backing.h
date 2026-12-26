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
 * Failure retires the initialized prefix and leaves the output empty. */
XR_FUNC XrtManagedStatus xrt_array_backing_i64_create(
    const XrtBackingTypes *, const int64_t *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_string_create(
    const XrtBackingTypes *, XrtStringBacking *const *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_u8_create(
    const XrtBackingTypes *, const uint8_t *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_u64_create(
    const XrtBackingTypes *, const uint64_t *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_u32_create(
    const XrtBackingTypes *, const uint32_t *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_f64_create(
    const XrtBackingTypes *, const double *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_bool_create(
    const XrtBackingTypes *, const uint8_t *, size_t count, size_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_rune_create(
    const XrtBackingTypes *, const uint32_t *, size_t count, size_t capacity, XrtManagedHeader **empty);
/* The Array of a literal of any family. */
XR_FUNC XrtManagedStatus xrt_array_backing_values_create(
    const XrtBackingTypes *, XrtBackingArrayKind, const void *values, size_t count, XrtManagedHeader **empty);
/* `count` copies of one row of the bound element. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_repeat_create(XrtManagedOps *, const void *row, int64_t count,
    XrtManagedHeader **empty);
/* The same rows in an Array with room for `capacity` of them. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_reserve_create(XrtManagedOps *, const XrtManagedHeader *source,
    int64_t capacity, XrtManagedHeader **empty);
/* An empty Array whose allocated tail holds `capacity` rows. The capacity is
 * language-supplied rather than derived from input, so a negative request is
 * an argument failure and an unrepresentable one is an overflow failure. */
XR_FUNC XrtManagedStatus xrt_array_backing_with_capacity_create(
    const XrtBackingTypes *, XrtBackingArrayKind, int64_t capacity, XrtManagedHeader **empty);

/* The bound Ops owns the exact inline aggregate plan and its physical schema.
 * Bind once during receiving-layout preparation, then use those Ops throughout
 * construction. Each input row has the admitted plan's size and alignment;
 * pointer fields borrow real live references for the duration of the copy. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_bind(XrtBillingOwner *,
    const XrtValuePlan *element, XrtManagedOps **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_inline_create(
    XrtManagedOps *, const void *rows, size_t count, size_t capacity, XrtManagedHeader **empty);
/* ABI rows are caller-stable for this synchronous construction. Pin active
 * JSON owners before resolving potentially cold receiving metadata. */
typedef struct XrtJsonArrayInputs {
    const unsigned char *rows;
    size_t count;
} XrtJsonArrayInputs;
XR_FUNC XrtManagedStatus xrt_array_json_inputs_pin(const void *, size_t, XrtJsonArrayInputs *);
XR_FUNC void xrt_array_json_inputs_drop(XrtJsonArrayInputs *);
XR_FUNC XrtManagedStatus xrt_array_backing_json_create_pinned(XrtManagedOps *, size_t capacity,
    XrtJsonArrayInputs *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_json_edit_pinned(XrtPlace,
    XrtManagedOps *, const XrtJsonArrayInputs *, bool setting, int64_t index);
typedef struct XrtJsonArrayProjection {
    XrtManagedOps *ops;
    const XrtValuePlan *element;
    size_t count;
    XrtManagedStatus (*next)(void *context, const void **row);
    void *context;
} XrtJsonArrayProjection;
/* Copies exact JSON scalar rows from a pinned source into a new Array in the
 * true-empty output. The iterator reports failure by status and returns a
 * null row only at the end. */
XR_FUNC XrtManagedStatus xrt_array_backing_json_project(const XrtJsonArrayProjection *,
    XrtManagedHeader **empty);
/* One row of an Array that is made from the results of tasks: the low bytes of
 * a word, or one owner. A lane is an Array: the row itself when the rows are
 * Arrays, else an Array of the same type whose only row it is. */
typedef struct XrtArrayRowSource {
    XrtManagedHeader *owner;
    bool lane;
    int64_t word;
} XrtArrayRowSource;
/* An Array of COUNT rows in order. Every source lives through the call. */
XR_FUNC XrtManagedStatus xrt_array_backing_collect(XrtManagedOps *, size_t count,
    XrtArrayRowSource (*row)(void *context, size_t index), void *context, XrtManagedHeader **empty);
/* The State boundary accepts only the exact runtime element identity. */
XR_FUNC const XrtValuePlan *xrt_array_backing_inline_element(const XrtManagedHeader *);
XR_FUNC bool xrt_array_backing_inline_matches(const XrtManagedHeader *, const XrtValuePlan *element);
/* Whether every row also holds an object of the element's class or of one that
 * extends it. */
XR_FUNC bool xrt_array_backing_inline_class_rows(const XrtManagedHeader *, const XrtValuePlan *element);
/* A synchronous row borrow. The caller keeps the Array live and may publish
 * an independent result through the ordinary owned inline destination. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_at(const XrtArrayBacking *,
    const XrtValuePlan *element, int64_t index, const void **empty_borrow);
/* Appends a borrowed Class to the bound Array using its verified inline Array
 * producer. A shared or full Array is replaced by a grown copy. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_class_append(XrtPlace,
    XrtManagedOps *, const XrtValuePlan *element, XrtManagedHeader *item);
/* The caller keeps the exact row live throughout the append or the store. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_aggregate_append(XrtPlace,
    XrtManagedOps *, const XrtValuePlan *element, const void *row);
/* Replace one checked index with a record row or a nested collection owner
 * through the same binding transaction. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_aggregate_set(XrtPlace,
    XrtManagedOps *, const XrtValuePlan *element, int64_t index, const void *row);
XR_FUNC XrtManagedStatus xrt_array_backing_inline_nested_set(XrtPlace,
    XrtManagedOps *, int64_t index, XrtManagedHeader *item);
/* Leaves an empty owner in one row of an Array that no one else holds then.
 * Only a store to that row and the release of the Array may follow. */
XR_FUNC XrtManagedStatus xrt_array_backing_vacate(XrtPlace, XrtManagedOps *, int64_t index);
/* Removes `count` rows from `start` on, and the rows behind them move down.
 * The kind is that of an Array without inline rows. */
XR_FUNC XrtManagedStatus xrt_array_backing_cut(XrtPlace, XrtManagedOps *, XrtBackingArrayKind kind,
    int64_t start, int64_t count);
XR_FUNC XrtManagedStatus xrt_array_backing_growth_capacity(size_t prefix, size_t current,
    size_t required, size_t stride, size_t *output);

/* The admitted caller supplies the source's exact kind. This constructs a new
 * same-kind COW candidate and does not modify the source or any of its owners. */
XR_FUNC XrtManagedStatus xrt_array_backing_copy_create(
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtArrayBacking *, size_t capacity, XrtManagedHeader **empty);
/* The same rows and room in another Array of the source's own inline type. */
XR_FUNC XrtManagedStatus xrt_array_backing_inline_copy_create(const XrtArrayBacking *, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_capacity(const XrtManagedHeader *, XrtBackingArrayKind, int64_t *);
/* Produce one owned candidate in a true-empty output. The source remains live
 * and unchanged through both the reuse and allocation paths. */
XR_FUNC XrtManagedStatus xrt_array_backing_reserve_create(
    const XrtBackingTypes *, XrtBackingArrayKind, const XrtManagedHeader *, int64_t capacity, XrtManagedHeader **empty);
XR_FUNC XrtManagedStatus xrt_array_backing_rune_at(const XrtArrayBacking *, size_t, uint32_t *);
/* Scalar bits are copied without pointer aliasing; compact scalars are zero extended. */
XR_FUNC XrtManagedStatus xrt_array_backing_read_bits(const XrtArrayBacking *,
    XrtBackingArrayKind, size_t, uint64_t *output);
XR_FUNC XrtManagedStatus xrt_array_backing_string_at(const XrtArrayBacking *, size_t,
    const XrtStringBacking **empty_borrow);
#endif // XNATIVE_ARRAY_BACKING_H
