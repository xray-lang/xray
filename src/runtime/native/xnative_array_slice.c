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

/* What an owner lends: `length` elements from `data` on, `stride` bytes apart. */
typedef struct WindowSource {
    const unsigned char *data;
    size_t stride, length;
} WindowSource;

static XrtManagedStatus window_source(const XrtManagedHeader *owner, XrtBackingArrayKind kind,
    bool writable, WindowSource *output) {
    const XrtFixedLoan *fixed = fixed_loan(owner);
    if (fixed) {
        /* A record has no element kind of its own, so ranges of records pass
         * the kind that no Array has. */
        const bool matches = fixed->kind == XRT_VALUE_RECORD ? kind == XRT_BACKING_ARRAY_COUNT :
            xrt_backing_array_element_kind(kind) == fixed->kind;
        if (writable || !matches) return XRT_MANAGED_ARGUMENT;
        *output = (WindowSource){fixed->data, fixed->stride, fixed->count};
        return XRT_MANAGED_OK;
    }
    if (!array_window_kind(kind)) return XRT_MANAGED_ARGUMENT;
    output->stride = xrt_backing_array_stride(kind);
    if (xrt_window_loan(owner))
        return kind == XRT_BACKING_ARRAY_U8 ?
            xrt_buffer_loan_bytes(owner, writable, &output->data, &output->length) : XRT_MANAGED_ARGUMENT;
    if (!writable && kind == XRT_BACKING_ARRAY_U8 && xrt_backing_string_matches(owner)) {
        const XrtStringBacking *string = (const XrtStringBacking *)owner;
        output->data = (const unsigned char *)string->bytes;
        output->length = string->length;
    } else {
        if (!xrt_backing_array_matches(owner, kind)) return XRT_MANAGED_ARGUMENT;
        const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
        XRT_PROVEN(array->length <= array->capacity &&
            array->capacity <= (SIZE_MAX - sizeof(*array)) / output->stride, "a published Array keeps its extent");
        output->data = array->elements;
        output->length = array->length;
    }
    XRT_PROVEN(output->length <= INT64_MAX, "an allocated extent fits int64_t");
    return XRT_MANAGED_OK;
}
/* A window is a part of what its owner lends. */
static XrtManagedStatus window_check(const XrtReadonlyWindow *window, XrtBackingArrayKind kind, bool writable,
    size_t *stride) {
    if (!window || !window->owner) return XRT_MANAGED_ARGUMENT;
    WindowSource source = {0};
    XrtManagedStatus status = window_source(window->owner, kind, writable, &source);
    if (status != XRT_MANAGED_OK) return status;
    if ((uintptr_t)window->data < (uintptr_t)source.data) return XRT_MANAGED_BOUNDS;
    const uintptr_t offset = (uintptr_t)window->data - (uintptr_t)source.data;
    if (offset % source.stride) return XRT_MANAGED_ARGUMENT;
    const size_t start = offset / source.stride;
    if (start > source.length || window->count > source.length - start) return XRT_MANAGED_BOUNDS;
    if (stride) *stride = source.stride;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF bool xrt_window_admitted(const XrtReadonlyWindow *window, XrtBackingArrayKind kind, bool writable) {
    return window_check(window, kind, writable, NULL) == XRT_MANAGED_OK;
}
/* An empty Buffer has no address to advance. */
static const unsigned char *window_advance(const unsigned char *data, size_t start, size_t stride) {
    return start ? data + start * stride : data;
}

XRAY_API XrtInlineValueSpec xrt_window_bundle_spec(void) {
    static const size_t owned[] = {offsetof(XrtReadonlyWindowBundle, hold)};
    return (XrtInlineValueSpec){sizeof(XrtReadonlyWindowBundle), _Alignof(XrtReadonlyWindowBundle), owned, 1};
}
/* The home lies in its frame's payload and its hold is that frame's slot. */
static bool slice_home_valid(const XrtInlineValueHome *home) {
    void *payload = NULL;
    size_t extent = 0;
    XrtManagedSlotLocation slot = {0};
    if (!home || !home->frame || !home->frame->root || home->first_owner >= home->frame->slot_count ||
        !home->value || (uintptr_t)home->value % _Alignof(XrtReadonlyWindowBundle) ||
        xrt_managed_frame_payload(home->frame, &payload, &extent) != XRT_MANAGED_OK ||
        xrt_managed_slot_location(home->frame, home->first_owner, &slot) != XRT_MANAGED_OK) return false;
    uintptr_t begin = (uintptr_t)payload, address = (uintptr_t)home->value;
    return address >= begin && extent >= sizeof(XrtReadonlyWindowBundle) &&
        address - begin <= extent - sizeof(XrtReadonlyWindowBundle) &&
        (const unsigned char *)slot.owner == (const unsigned char *)home->value + offsetof(XrtReadonlyWindowBundle, hold);
}
/* Every bundle is three words and the owner it holds. A loop binds and clears
 * one view in each round, so this writes the one known shape directly. */
static XrtManagedStatus slice_publish(const XrtInlineValueHome *home, const void *bundle) {
    XRT_PROVEN(bundle && slice_home_valid(home), "a view is published into its own keeper");
    unsigned char *place = home->value;
    XrtManagedHeader *held, *old;
    memcpy(&held, (const unsigned char *)bundle + offsetof(XrtReadonlyWindowBundle, hold), sizeof(held));
    if (!xrt_managed_retain(held)) return XRT_MANAGED_REFCOUNT;
    memcpy(&old, place + offsetof(XrtReadonlyWindowBundle, hold), sizeof(old));
    memcpy(place, bundle, sizeof(XrtReadonlyWindowBundle));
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
        loan->data = (const unsigned char *)data + (size_t)start * spec.size;
        loan->count = (uint16_t)(limit - start);
        window->kind = XRT_LOAN_FIXED;
        status = xrt_managed_commit(&pending, &owner);
    }
    if (status == XRT_MANAGED_OK)
        status = window_publish(home, (XrtReadonlyWindow){owner, loan->data, loan->count});
    xrt_managed_abort(&pending);
    xrt_managed_drop(owner);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_window_read_record(const XrtReadonlyWindow *slice,
    const XrtValuePlan *element, int64_t index, const void **out) {
    const XrtFixedLoan *loan = slice ? fixed_loan(slice->owner) : NULL;
    if (!loan || !out || loan->kind != XRT_VALUE_RECORD || loan->element != element) return XRT_MANAGED_ARGUMENT;
    const XrtManagedStatus status = window_check(slice, XRT_BACKING_ARRAY_COUNT, false, NULL);
    if (status != XRT_MANAGED_OK) return status;
    if (index < 0 || (uint64_t)index >= slice->count) return XRT_MANAGED_BOUNDS;
    *out = slice->data + (size_t)index * loan->stride;
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedStatus xrt_string_bytes_bind(const XrtInlineValueHome *home, const XrtManagedHeader *owner) {
    if (!xrt_backing_string_matches(owner)) return XRT_MANAGED_ARGUMENT;
    const XrtStringBacking *string = (const XrtStringBacking *)owner;
    XRT_PROVEN(string->length <= INT64_MAX, "an allocated extent fits int64_t");
    return window_publish(home, (XrtReadonlyWindow){owner, (const unsigned char *)string->bytes, string->length});
}
XRAY_API XrtManagedStatus xrt_window_range_bind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtManagedHeader *owner, int64_t start, int64_t limit) {
    if (start < 0 || limit < start) return XRT_MANAGED_BOUNDS;
    if (!array_window_kind(kind) || !xrt_backing_array_matches(owner, kind)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
    if ((uint64_t)limit > array->length) return XRT_MANAGED_BOUNDS;
    return window_publish(home, (XrtReadonlyWindow){owner,
        array->elements + (size_t)start * xrt_backing_array_stride(kind), (size_t)(limit - start)});
}
XRAY_API XrtManagedStatus xrt_window_rebind(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtReadonlyWindow *source) {
    XrtManagedStatus status = window_check(source, kind, false, NULL);
    return status == XRT_MANAGED_OK ? window_publish(home, *source) : status;
}
XRAY_API XrtManagedStatus xrt_window_range_reborrow(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtReadonlyWindow *parent, int64_t start, int64_t limit, bool open) {
    size_t stride = 0;
    XrtManagedStatus status = window_check(parent, kind, false, &stride);
    if (status != XRT_MANAGED_OK) return status;
    if (open) limit = (int64_t)parent->count;
    if (start < 0 || limit < start || (uint64_t)limit > parent->count) return XRT_MANAGED_BOUNDS;
    return window_publish(home, (XrtReadonlyWindow){parent->owner,
        window_advance(parent->data, (size_t)start, stride), (size_t)(limit - start)});
}
XRAY_API XrtManagedStatus xrt_window_clear(XrtManagedFrame *frame, void *value, size_t first_owner) {
    const XrtInlineValueHome home = {frame, value, first_owner};
    XRT_PROVEN(slice_home_valid(&home), "a view is retired from its own keeper");
    (void)home;
    XrtManagedHeader *held;
    memcpy(&held, (unsigned char *)value + offsetof(XrtReadonlyWindowBundle, hold), sizeof(held));
    if (!held) return XRT_MANAGED_OK;
    memset(value, 0, sizeof(XrtReadonlyWindowBundle));
    xrt_managed_release(held);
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
    if ((uint64_t)limit > ((const XrtArrayBacking *)owner)->length) return XRT_MANAGED_BOUNDS;
    const XrtArrayUpdate detach = {XRT_ARRAY_UPDATE_UNSHARE, 0, {kind, {0}}};
    status = xrt_array_update_place(binding, kind, types, &detach);
    if (status == XRT_MANAGED_OK) status = xrt_place_borrow(binding, &owner);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_backing_array_matches(owner, kind), "an unshared Array keeps its element kind");
    /* Unsharing may have moved the elements, so their address is taken now. */
    XrtArrayBacking *array = (XrtArrayBacking *)owner;
    const XrtMutableWindowBundle bundle = {
        .value={&array->managed, array->elements + (size_t)start * xrt_backing_array_stride(kind),
            (size_t)(limit - start)},
        .hold=&array->managed};
    return slice_publish(home, &bundle);
}
XRAY_API XrtManagedStatus xrt_mutable_window_transfer(const XrtInlineValueHome *home,
    XrtBackingArrayKind kind, const XrtMutableWindow *source) {
    if (!source) return XRT_MANAGED_ARGUMENT;
    const XrtReadonlyWindow window = {source->owner, source->data, source->count};
    XrtManagedStatus status = window_check(&window, kind, true, NULL);
    if (status != XRT_MANAGED_OK) return status;
    const XrtMutableWindowBundle bundle = {.value=*source, .hold=source->owner};
    return slice_publish(home, &bundle);
}
XR_FUNCDEF XrtManagedStatus xrt_window_copy_create(
    const XrtBackingTypes *types, XrtBackingArrayKind kind, const XrtReadonlyWindow *slice, XrtManagedHeader **empty) {
    if (!array_window_kind(kind)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = window_check(slice, kind, false, NULL);
    if (status != XRT_MANAGED_OK) return status;
    const unsigned char *data = slice->data;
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
    XrtManagedStatus status = window_check(slice, kind, false, NULL);
    if (status == XRT_MANAGED_OK)
        status = xrt_native_values_backings(xrt_value_root_current(source_id), &types);
    return status == XRT_MANAGED_OK ? xrt_window_copy_create(types, kind, slice, empty) : status;
}
XRAY_API XrtManagedStatus xrt_window_strict_utf8(const XrtReadonlyWindow *bytes, uint32_t source,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "decoding fills an empty output");
    XrtManagedStatus status = window_check(bytes, XRT_BACKING_ARRAY_U8, false, NULL);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;
    /* Validation precedes allocation, so invalid input leaves *empty NULL. */
    status = xrt_string_backing_create(types, (const char *)bytes->data, bytes->count, 0, empty);
    return status == XRT_MANAGED_BAD_UTF8 ? XRT_MANAGED_OK : status;
}

XRAY_API XrtManagedStatus xrt_window_lossy_utf8(const XrtReadonlyWindow *bytes, uint32_t source,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "decoding fills an empty output");
    XrtManagedStatus status = window_check(bytes, XRT_BACKING_ARRAY_U8, false, NULL);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_string_backing_lossy_create(types, bytes->data, bytes->count, empty);
}
