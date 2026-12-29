/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_array_slice.c - Stable keeper publication for readonly natural windows
 */
#include "xnative_array_slice.h"
#include "xnative_array_ops.h"
#include "xnative_values.h"
#include "xnative_buffer_storage.h"
#include "xnative_managed_frame.h"
#include "xnative_value_plan.h"
#include "xnative_status.h"
#include "base/xchecks.h"
#include "xray_native_values.h"
#include <string.h>

static bool array_window_kind(XrtBackingArrayKind kind) {
    return kind == XRT_BACKING_ARRAY_I64 || kind == XRT_BACKING_ARRAY_U8 ||
        kind == XRT_BACKING_ARRAY_U32 || kind == XRT_BACKING_ARRAY_U64;
}

static const XrtFixedLoan *fixed_loan(const XrtManagedHeader *owner) {
    const XrtWindowLoan *window = xrt_window_loan(owner);
    return window && window->kind == XRT_LOAN_FIXED ? &window->source.fixed : NULL;
}
static bool fixed_bounds(const XrtFixedLoan *loan, const XrtReadonlyWindow *slice) {
    if (slice->start < loan->start) return false;
    const size_t offset = slice->start - loan->start;
    return offset <= loan->count && slice->count <= loan->count - offset;
}

static XrtManagedStatus slice_span(const XrtReadonlyWindow *slice, XrtBackingArrayKind kind,
    const unsigned char **output) {
    if (!slice || !slice->owner) return XRT_MANAGED_ARGUMENT;
    const XrtWindowLoan *window = xrt_window_loan(slice->owner);
    if (window && window->kind == XRT_LOAN_FIXED) {
        const XrtFixedLoan *loan = &window->source.fixed;
        /* Record windows share the range operations, but only a read with
         * the exact element plan may expose a row. */
        if (loan->kind == XRT_VALUE_RECORD ? (kind != XRT_BACKING_ARRAY_COUNT || output) :
            xrt_backing_array_element_kind(kind) != loan->kind) return XRT_MANAGED_ARGUMENT;
        if (!fixed_bounds(loan, slice)) return XRT_MANAGED_BOUNDS;
        if (output) *output = loan->data + slice->start * loan->stride;
        return XRT_MANAGED_OK;
    }
    if (!array_window_kind(kind)) return XRT_MANAGED_ARGUMENT;
    /* Windows only view borrowed owners: State borrows are checked for
     * readiness first, and lowering names a window element kind. */
    if (window) {
        if (kind != XRT_BACKING_ARRAY_U8) return XRT_MANAGED_ARGUMENT;
        const unsigned char *data = NULL;
        XrtManagedStatus status = xrt_buffer_readonly_loan_bytes(slice, &data);
        if (status == XRT_MANAGED_OK && output) *output = data;
        return status;
    }
    size_t stride = xrt_backing_array_stride(kind), length;
    const unsigned char *data;
    if (kind == XRT_BACKING_ARRAY_U8 && xrt_backing_string_matches(slice->owner)) {
        const XrtStringBacking *string = (const XrtStringBacking *)slice->owner;
        data = (const unsigned char *)string->bytes;
        length = string->length;
    } else {
        XRT_PROVEN(xrt_backing_array_matches(slice->owner, kind), "a window views an Array of its element kind");
        const XrtArrayBacking *array = (const XrtArrayBacking *)slice->owner;
        XRT_PROVEN(array->length <= array->capacity && array->capacity <= (SIZE_MAX - sizeof(*array)) / stride,
            "a published Array keeps its extent");
        data = array->elements;
        length = array->length;
    }
    XRT_PROVEN(length <= INT64_MAX, "an allocated extent fits int64_t");
    if (slice->start > length || slice->count > length - slice->start)
        return XRT_MANAGED_BOUNDS;
    if (output) *output = data + slice->start * stride;
    return XRT_MANAGED_OK;
}

XRAY_API XrtInlineValueSpec xrt_array_slice_bundle_spec(void) {
    static const size_t owned[] = {offsetof(XrtArraySliceBundle, hold)};
    return (XrtInlineValueSpec){sizeof(XrtArraySliceBundle), _Alignof(XrtArraySliceBundle), owned, 1};
}
/* The home lies in its frame's payload and its hold is that frame's slot. */
static bool slice_home_valid(const XrtInlineValueHome *home) {
    void *payload = NULL;
    size_t extent = 0;
    XrtManagedSlotLocation slot = {0};
    if (!home || !home->frame || !home->frame->root || home->first_owner >= home->frame->slot_count ||
        !home->value || (uintptr_t)home->value % _Alignof(XrtArraySliceBundle) ||
        xrt_managed_frame_payload(home->frame, &payload, &extent) != XRT_MANAGED_OK ||
        xrt_managed_slot_location(home->frame, home->first_owner, &slot) != XRT_MANAGED_OK) return false;
    uintptr_t begin = (uintptr_t)payload, address = (uintptr_t)home->value;
    return address >= begin && extent >= sizeof(XrtArraySliceBundle) &&
        address - begin <= extent - sizeof(XrtArraySliceBundle) &&
        (const unsigned char *)slot.owner == (const unsigned char *)home->value + offsetof(XrtArraySliceBundle, hold);
}
/* Every bundle is three words and the owner it holds. A loop binds and clears
 * one view in each round, so this writes the one known shape directly. */
static XrtManagedStatus slice_publish(const XrtInlineValueHome *home, const void *bundle) {
    XRT_PROVEN(bundle && slice_home_valid(home), "a view is published into its own keeper");
    unsigned char *place = home->value;
    XrtManagedHeader *held, *old;
    memcpy(&held, (const unsigned char *)bundle + offsetof(XrtArraySliceBundle, hold), sizeof(held));
    if (!xrt_managed_retain(held)) return XRT_MANAGED_REFCOUNT;
    memcpy(&old, place + offsetof(XrtArraySliceBundle, hold), sizeof(old));
    memcpy(place, bundle, sizeof(XrtArraySliceBundle));
    if (old) xrt_managed_release(old);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus window_publish(const XrtInlineValueHome *home, XrtReadonlyWindow window) {
    if (fixed_loan(window.owner) && (!slice_home_valid(home) ||
        !xrt_managed_frame_uses_billing(home->frame, window.owner->ops->billing))) return XRT_MANAGED_ARGUMENT;
    const XrtReadonlyWindowBundle bundle = {.value=window, .hold=(XrtManagedHeader *)window.owner};
    return slice_publish(home, &bundle);
}
XRAY_API XrtManagedStatus xrt_fixed_window_bind(const XrtInlineValueHome *home,
    const XrtValuePlan *fixed, const void *data, int64_t start, int64_t limit) {
    size_t count = 0;
    const XrtValuePlan *element = xrt_value_plan_fixed_element(fixed, &count);
    XrtValuePlanSpec spec;
    if (!element || count > UINT16_MAX || !data || !slice_home_valid(home) ||
        xrt_value_plan_view(element, &spec) != XRT_MANAGED_OK ||
        (uintptr_t)data % spec.alignment) return XRT_MANAGED_ARGUMENT;
    if (start < 0 || limit < start || (uint64_t)limit > count) return XRT_MANAGED_BOUNDS;
    XrtManagedHeader *owner = NULL;
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_window_loan_prepare(home->frame->header.ops->billing, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtWindowLoan *window = (XrtWindowLoan *)pending.value;
    XrtFixedLoan *loan = &window->source.fixed;
    if (!xrt_value_plan_retain((XrtValuePlan *)element)) status = XRT_MANAGED_REFCOUNT;
    else {
        loan->element = (XrtValuePlan *)element;
        loan->kind = spec.kind;
        loan->stride = spec.size;
        loan->data = data;
        loan->start = (uint16_t)start;
        loan->count = (uint16_t)(limit - start);
        window->kind = XRT_LOAN_FIXED;
        status = xrt_managed_commit(&pending, &owner);
    }
    if (status == XRT_MANAGED_OK)
        status = window_publish(home, (XrtReadonlyWindow){owner, loan->start, loan->count});
    xrt_managed_abort(&pending);
    xrt_managed_drop(owner);
    return status;
}

XRAY_API XrtManagedStatus xrt_window_read_record(const XrtReadonlyWindow *slice,
    const XrtValuePlan *element, int64_t index, const void **out) {
    const XrtFixedLoan *loan = slice ? fixed_loan(slice->owner) : NULL;
    if (!loan || !out || loan->kind != XRT_VALUE_RECORD || loan->element != element) return XRT_MANAGED_ARGUMENT;
    if (!fixed_bounds(loan, slice) || index < 0 || (uint64_t)index >= slice->count) return XRT_MANAGED_BOUNDS;
    *out = loan->data + (slice->start + (size_t)index) * loan->stride;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus array_publish(const XrtInlineValueHome *home, XrtReadonlyWindow window) {
    /* Only the Array API constructs this installed Array-specific C value. */
    const XrtArraySliceBundle bundle = {
        .value={(const XrtArrayBacking *)window.owner, window.start, window.count},
        .hold=(XrtManagedHeader *)window.owner};
    return slice_publish(home, &bundle);
}
static XrtReadonlyWindow array_window(const XrtReadonlyArraySlice *slice) {
    return slice ? (XrtReadonlyWindow){(const XrtManagedHeader *)slice->backing, slice->start, slice->count} :
        (XrtReadonlyWindow){0};
}
static XrtManagedStatus slice_subwindow(const XrtReadonlyWindow *parent, size_t start, size_t count,
    XrtReadonlyWindow *output) {
    if (start > parent->count || count > parent->count - start) return XRT_MANAGED_BOUNDS;
    *output = (XrtReadonlyWindow){parent->owner, parent->start + start, count};
    return XRT_MANAGED_OK;
}
static XrtManagedStatus slice_range_reborrow(const XrtReadonlyWindow *parent, XrtBackingArrayKind kind,
    int64_t start, int64_t limit, bool open, XrtReadonlyWindow *output) {
    XrtManagedStatus status = slice_span(parent, kind, NULL);
    if (status != XRT_MANAGED_OK) return status;
    if (open) limit = (int64_t)parent->count;
    if (start < 0 || limit < start || (uint64_t)limit > parent->count) return XRT_MANAGED_BOUNDS;
    return slice_subwindow(parent, (size_t)start, (size_t)(limit - start), output);
}

XRAY_API XrtManagedStatus xrt_string_bytes_bind(const XrtInlineValueHome *home, const XrtManagedHeader *owner) {
    if (!xrt_backing_string_matches(owner)) return XRT_MANAGED_ARGUMENT;
    const XrtStringBacking *string = (const XrtStringBacking *)owner;
    XRT_PROVEN(string->length <= INT64_MAX, "an allocated extent fits int64_t");
    return window_publish(home, (XrtReadonlyWindow){owner, 0, string->length});
}
XRAY_API XrtManagedStatus xrt_window_range_bind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtManagedHeader *array, int64_t start, int64_t limit) {
    if (start < 0 || limit < start) return XRT_MANAGED_BOUNDS;
    if (!array_window_kind(kind) || !xrt_backing_array_matches(array, kind)) return XRT_MANAGED_ARGUMENT;
    if ((uint64_t)limit > ((const XrtArrayBacking *)array)->length) return XRT_MANAGED_BOUNDS;
    return window_publish(home, (XrtReadonlyWindow){array, (size_t)start, (size_t)(limit - start)});
}
XRAY_API XrtManagedStatus xrt_window_rebind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtReadonlyWindow *source) {
    XrtManagedStatus status = slice_span(source, kind, NULL);
    return status == XRT_MANAGED_OK ? window_publish(home, *source) : status;
}
XRAY_API XrtManagedStatus xrt_window_range_reborrow(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtReadonlyWindow *parent, int64_t start, int64_t limit, bool open) {
    XrtReadonlyWindow window = {0};
    XrtManagedStatus status = slice_range_reborrow(parent, kind, start, limit, open, &window);
    return status == XRT_MANAGED_OK ? window_publish(home, window) : status;
}
XRAY_API XrtManagedStatus xrt_window_length(const XrtReadonlyWindow *slice, int64_t *output) {
    const XrtFixedLoan *loan = slice ? fixed_loan(slice->owner) : NULL;
    if (loan && !fixed_bounds(loan, slice)) return XRT_MANAGED_BOUNDS;
    XRT_PROVEN(slice && slice->owner && output && slice->count <= INT64_MAX, "a window length has a live window");
    *output = (int64_t)slice->count;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus slice_element(const XrtReadonlyWindow *slice, XrtBackingArrayKind kind,
    int64_t index, const unsigned char **element) {
    const unsigned char *data = NULL;
    XrtManagedStatus status = slice_span(slice, kind, &data);
    if (status != XRT_MANAGED_OK) return status;
    if (index < 0 || (uint64_t)index >= slice->count) return XRT_MANAGED_BOUNDS;
    *element = data + (size_t)index * xrt_backing_array_stride(kind);
    return XRT_MANAGED_OK;
}
static uint64_t window_read_bits(const unsigned char *element, XrtBackingArrayKind kind) {
    if (kind == XRT_BACKING_ARRAY_U8) return *element;
    if (kind == XRT_BACKING_ARRAY_U32) {
        uint32_t word;
        memcpy(&word, element, sizeof(word));
        return word;
    }
    uint64_t word;
    memcpy(&word, element, sizeof(word));
    return word;
}
XRAY_API XrtManagedStatus xrt_window_read_bits(const XrtReadonlyWindow *slice,
    XrtBackingArrayKind kind, int64_t index, uint64_t *output) {
    XRT_PROVEN(output, "a window read has a destination");
    const unsigned char *element = NULL;
    XrtManagedStatus status = slice_element(slice, kind, index, &element);
    if (status != XRT_MANAGED_OK) return status;
    *output = window_read_bits(element, kind);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_mutable_window_bind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, XrtPlace binding, int64_t start, int64_t limit, uint32_t source) {
    if (!array_window_kind(kind)) return XRT_MANAGED_ARGUMENT;
    XRT_PROVEN(home && home->frame &&
        (binding.external || binding.frame != home->frame || binding.slot != home->first_owner),
        "a mutable window binds an Array beside its own home");
    if (start < 0 || limit < start) return XRT_MANAGED_BOUNDS;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    const XrtManagedHeader *owner = NULL;
    if (status == XRT_MANAGED_OK) status = xrt_place_borrow(binding, &owner);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_backing_array_matches(owner, kind)) return XRT_MANAGED_ARGUMENT;
    XrtReadonlyWindow bounds = {owner, (size_t)start, (size_t)(limit - start)};
    status = slice_span(&bounds, kind, NULL);
    if (status != XRT_MANAGED_OK) return status;
    const XrtArrayUpdate detach = {XRT_ARRAY_UPDATE_UNSHARE, 0, {kind, {0}}};
    status = xrt_array_update_place(binding, kind, types, &detach);
    if (status == XRT_MANAGED_OK) status = xrt_place_borrow(binding, &owner);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_backing_array_matches(owner, kind), "an unshared Array keeps its element kind");
    const XrtMutableWindowBundle bundle = {
        .value={(XrtManagedHeader *)owner, bounds.start, bounds.count},
        .hold=(XrtManagedHeader *)owner};
    return slice_publish(home, &bundle);
}
static XrtManagedStatus mutable_window_span(const XrtMutableWindow *slice,
    XrtBackingArrayKind kind, const unsigned char **bytes) {
    if (!slice || !array_window_kind(kind)) return XRT_MANAGED_ARGUMENT;
    if (kind == XRT_BACKING_ARRAY_U8 && xrt_window_loan(slice->owner)) {
        unsigned char *mutable = NULL;
        XrtManagedStatus status = xrt_buffer_loan_span(slice, bytes ? &mutable : NULL);
        if (status == XRT_MANAGED_OK && bytes) *bytes = mutable;
        return status;
    }
    if (!xrt_backing_array_matches(slice->owner, kind)) return XRT_MANAGED_ARGUMENT;
    const XrtReadonlyWindow window = {slice->owner,slice->start,slice->count};
    return slice_span(&window, kind, bytes);
}
XRAY_API XrtManagedStatus xrt_mutable_window_transfer(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtMutableWindow *source) {
    XrtManagedStatus status = mutable_window_span(source, kind, NULL);
    if (status != XRT_MANAGED_OK) return status;
    const XrtMutableWindowBundle bundle = {.value=*source, .hold=source->owner};
    return slice_publish(home, &bundle);
}
XRAY_API XrtManagedStatus xrt_mutable_window_length(const XrtMutableWindow *slice,
    XrtBackingArrayKind kind, int64_t *length) {
    XRT_PROVEN(length, "a window length has a destination");
    XrtManagedStatus status = mutable_window_span(slice, kind, NULL);
    if (status == XRT_MANAGED_OK) *length = (int64_t)slice->count;
    return status;
}
static XrtManagedStatus mutable_window_element(const XrtMutableWindow *slice,
    XrtBackingArrayKind kind, int64_t index, const unsigned char **element) {
    const unsigned char *bytes = NULL;
    XrtManagedStatus status = mutable_window_span(slice, kind, &bytes);
    if (status != XRT_MANAGED_OK) return status;
    if (index < 0 || (uint64_t)index >= slice->count) return XRT_MANAGED_BOUNDS;
    *element = bytes + (size_t)index * xrt_backing_array_stride(kind);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_mutable_window_read_bits(const XrtMutableWindow *slice,
    XrtBackingArrayKind kind, int64_t index, uint64_t *bits) {
    XRT_PROVEN(bits, "a window read has a destination");
    const unsigned char *element = NULL;
    XrtManagedStatus status = mutable_window_element(slice, kind, index, &element);
    if (status == XRT_MANAGED_OK) *bits = window_read_bits(element, kind);
    return status;
}
XRAY_API XrtManagedStatus xrt_mutable_window_write_bits(const XrtMutableWindow *slice,
    XrtBackingArrayKind kind, int64_t index, uint64_t bits) {
    XRT_PROVEN((kind != XRT_BACKING_ARRAY_U8 || bits <= UINT8_MAX) && (kind != XRT_BACKING_ARRAY_U32 || bits <= UINT32_MAX),
        "a typed element value fits the window element");
    const unsigned char *element = NULL;
    XrtManagedStatus status = mutable_window_element(slice, kind, index, &element);
    if (status != XRT_MANAGED_OK) return status;
    if (kind == XRT_BACKING_ARRAY_U8) *(unsigned char *)element = (unsigned char)bits;
    else if (kind == XRT_BACKING_ARRAY_U32) {
        uint32_t word = (uint32_t)bits;
        memcpy((void *)element, &word, sizeof(word));
    } else memcpy((void *)element, &bits, sizeof(bits));
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_window_copy_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtReadonlyWindow *slice, XrtManagedHeader **empty) {
    const unsigned char *data = NULL;
    XrtManagedStatus status = slice_span(slice, kind, &data);
    if (status != XRT_MANAGED_OK) return status;
    if (kind == XRT_BACKING_ARRAY_U8)
        return xrt_array_backing_u8_create(types, data, slice->count, slice->count, empty);
    if (kind == XRT_BACKING_ARRAY_U64)
        return xrt_array_backing_u64_create(types,
            (const uint64_t *)(const void *)data, slice->count, slice->count, empty);
    if (kind == XRT_BACKING_ARRAY_U32)
        return xrt_array_backing_u32_create(types,
            (const uint32_t *)(const void *)data, slice->count, slice->count, empty);
    return xrt_array_backing_i64_create(types,
        (const int64_t *)(const void *)data, slice->count, slice->count, empty);
}
XRAY_API XrtManagedStatus xrt_native_window_copy(XrtBackingArrayKind kind, const XrtReadonlyWindow *slice,
    uint32_t source_id, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "copying a window fills an empty output");
    if (!array_window_kind(kind)) return XRT_MANAGED_ARGUMENT;
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = slice_span(slice, kind, NULL);
    if (status == XRT_MANAGED_OK)
        status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    return status == XRT_MANAGED_OK ? xrt_window_copy_create(types, kind, slice, empty) : status;
}
XRAY_API XrtManagedStatus xrt_window_strict_utf8(const XrtReadonlyWindow *bytes, uint32_t source,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "decoding fills an empty output");
    const unsigned char *data = NULL;
    XrtManagedStatus status = slice_span(bytes, XRT_BACKING_ARRAY_U8, &data);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;
    /* Validation precedes allocation, so invalid input leaves *empty NULL. */
    status = xrt_string_backing_create(types, (const char *)data, bytes->count, 0, empty);
    return status == XRT_MANAGED_BAD_UTF8 ? XRT_MANAGED_OK : status;
}

XRAY_API XrtManagedStatus xrt_window_lossy_utf8(const XrtReadonlyWindow *bytes, uint32_t source,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "decoding fills an empty output");
    const unsigned char *data = NULL;
    XrtManagedStatus status = slice_span(bytes, XRT_BACKING_ARRAY_U8, &data);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_string_backing_lossy_create(types, data, bytes->count, empty);
}

XRAY_API XrtManagedStatus xrt_array_slice_bind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtArrayBacking *array, size_t start, size_t count) {
    const XrtReadonlyWindow window = {(const XrtManagedHeader *)array, start, count};
    if (!xrt_backing_array_matches(window.owner, kind)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slice_span(&window, kind, NULL);
    return status == XRT_MANAGED_OK ? array_publish(home, window) : status;
}
XRAY_API XrtManagedStatus xrt_array_slice_range_bind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtArrayBacking *array, int64_t start, int64_t limit) {
    if (start < 0 || limit < start) return XRT_MANAGED_BOUNDS;
    return xrt_array_slice_bind(home, kind, array, (size_t)start, (size_t)(limit - start));
}
XRAY_API XrtManagedStatus xrt_array_slice_reborrow(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtReadonlyArraySlice *parent, size_t start, size_t count) {
    const XrtReadonlyWindow source = array_window(parent);
    if (!xrt_backing_array_matches(source.owner, kind)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = slice_span(&source, kind, NULL);
    XrtReadonlyWindow window = {0};
    if (status == XRT_MANAGED_OK) status = slice_subwindow(&source, start, count, &window);
    return status == XRT_MANAGED_OK ? array_publish(home, window) : status;
}
XRAY_API XrtManagedStatus xrt_array_slice_range_reborrow(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtReadonlyArraySlice *parent, int64_t start, int64_t limit, bool open) {
    const XrtReadonlyWindow source = array_window(parent);
    if (!xrt_backing_array_matches(source.owner, kind)) return XRT_MANAGED_ARGUMENT;
    XrtReadonlyWindow window = {0};
    XrtManagedStatus status = slice_range_reborrow(&source, kind, start, limit, open, &window);
    return status == XRT_MANAGED_OK ? array_publish(home, window) : status;
}
XRAY_API XrtManagedStatus xrt_array_slice_clear(XrtManagedFrame *frame, void *value, size_t first_owner) {
    const XrtInlineValueHome home = {frame, value, first_owner};
    XRT_PROVEN(slice_home_valid(&home), "a view is retired from its own keeper");
    (void)home;
    XrtManagedHeader *held;
    memcpy(&held, (unsigned char *)value + offsetof(XrtArraySliceBundle, hold), sizeof(held));
    if (!held) return XRT_MANAGED_OK;
    memset(value, 0, sizeof(XrtArraySliceBundle));
    xrt_managed_release(held);
    return XRT_MANAGED_OK;
}
XRAY_API XrtManagedStatus xrt_array_slice_length(const XrtReadonlyArraySlice *slice, int64_t *output) {
    const XrtReadonlyWindow window = array_window(slice);
    if (fixed_loan(window.owner)) return XRT_MANAGED_ARGUMENT;
    return xrt_window_length(&window, output);
}
XRAY_API XrtManagedStatus xrt_array_slice_read_bits(const XrtReadonlyArraySlice *slice,
    XrtBackingArrayKind kind, int64_t index, uint64_t *output) {
    const XrtReadonlyWindow window = array_window(slice);
    if (!xrt_backing_array_matches(window.owner, kind)) return XRT_MANAGED_ARGUMENT;
    return xrt_window_read_bits(&window, kind, index, output);
}
XR_FUNCDEF XrtManagedStatus xrt_array_slice_copy_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtReadonlyArraySlice *slice, XrtManagedHeader **empty) {
    const XrtReadonlyWindow window = array_window(slice);
    if (!xrt_backing_array_matches(window.owner, kind)) return XRT_MANAGED_ARGUMENT;
    return xrt_window_copy_create(types, kind, &window, empty);
}
XRAY_API XrtManagedStatus xrt_array_slice_strict_utf8(const XrtReadonlyArraySlice *bytes, uint32_t source,
    XrtManagedHeader **empty) {
    const XrtReadonlyWindow window = array_window(bytes);
    if (!xrt_backing_array_matches(window.owner, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    return xrt_window_strict_utf8(&window, source, empty);
}
