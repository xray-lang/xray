/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_place.h"
#include <string.h>

static bool net_read_into_local(XrtPlace place) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_active());
    return root && place.frame && !place.external && place.nulls == XRT_PLACE_NONNULL &&
        xrt_managed_frame_root(place.frame) == root;
}

XRAY_API XrtManagedStatus xrt_net_read_into_prepare(XrtNetReadInto *into, XrtPlace place, int64_t maximum) {
    if (!into || into->prepared || into->original || into->pending || !net_read_into_local(place))
        return XRT_MANAGED_ARGUMENT;
    const XrtManagedHeader *original = NULL;
    XrtManagedStatus status = xrt_place_borrow(place, &original);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_backing_array_matches(original, XRT_BACKING_ARRAY_U8)) return XRT_MANAGED_ARGUMENT;
    const XrtArrayBacking *array = (const XrtArrayBacking *)original;
    if (maximum <= 0 || !array->capacity) {
        *into = (XrtNetReadInto){.prepared=true};
        return XRT_MANAGED_OK;
    }
    const size_t limit = (uint64_t)maximum < array->capacity ? (size_t)maximum : array->capacity;
    XrtManagedHeader *identity = (XrtManagedHeader *)original;
    const bool unique = xr_signed_rc_unique(&identity->references);
    if (!xrt_managed_retain(identity)) return XRT_MANAGED_REFCOUNT;
    XrtManagedHeader *scratch = NULL;
    /* A shared destination needs a complete replacement even when the
     * selected record is short. Reserve it before consuming socket bytes. */
    status = xrt_net_read_reserve(xrt_value_root_active(), unique ? limit : array->capacity, &scratch);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(identity);
        return status;
    }
    *into = (XrtNetReadInto){.original=identity,.pending=scratch,
        .maximum=(int64_t)limit,.prepared=true};
    return XRT_MANAGED_OK;
}

typedef struct NetReadIntoEdit {
    XrtNetReadInto *into;
    XrtArrayBacking *scratch;
    size_t length;
    bool reused;
} NetReadIntoEdit;

static XrtManagedStatus net_read_into_edit(XrtManagedHeader *owner, void *context) {
    NetReadIntoEdit *edit = context;
    if (owner != edit->into->original) return XRT_MANAGED_ARGUMENT;
    XrtArrayBacking *current = (XrtArrayBacking *)owner;
    /* The caller's slot is live and reserved. Its hold keeps the backing
     * alive when the continuation releases its own identity reference. */
    xrt_managed_drop(edit->into->original);
    edit->into->original = NULL;
    if (!edit->length && !current->length) {
        edit->reused = true;
        return XRT_MANAGED_OK;
    }
    if (xr_signed_rc_unique(&owner->references)) {
        if (edit->length) memcpy(current->elements, edit->scratch->elements, edit->length);
        current->length = edit->length;
        edit->reused = true;
        return XRT_MANAGED_OK;
    }
    return edit->scratch->capacity == current->capacity ? XRT_MANAGED_OK : XRT_MANAGED_REFCOUNT;
}

XR_FUNC XrtManagedStatus xrt_net_read_into_publish(XrtNetReadInto *into, XrtPlace place, size_t temporary,
    XrtNetReadResult *result) {
    if (!into || !into->prepared || !result || !net_read_into_local(place))
        return XRT_MANAGED_ARGUMENT;
    if (result->count < 0 || result->cancellation.kind == XRT_TASK_CANCELLED) return XRT_MANAGED_OK;
    if (into->pending || !into->original || result->array == into->original || result->count > into->maximum ||
        !xrt_backing_array_matches(result->array, XRT_BACKING_ARRAY_U8) ||
        result->array->ops->billing != into->original->ops->billing) return XRT_MANAGED_ARGUMENT;
    XrtArrayBacking *scratch = (XrtArrayBacking *)result->array;
    if (scratch->length || !xr_signed_rc_unique(&scratch->managed.references)) return XRT_MANAGED_ARGUMENT;
    if ((uint64_t)result->count > scratch->capacity) return XRT_MANAGED_BOUNDS;

    NetReadIntoEdit edit = {.into=into,.scratch=scratch,.length=(size_t)result->count};
    XrtPlaceReplacement replacement = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(place, place.frame, temporary, &replacement);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_managed_slot_reserved_apply(&replacement, net_read_into_edit, &edit);
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK, "the read releases the active place");
    if (status != XRT_MANAGED_OK || edit.reused) return status;

    /* The verified continuation owns this Frame and its reserved staging slot.
     * The candidate already exists, so this publication cannot allocate. */
    scratch->length = edit.length;
    status = xrt_managed_slot_adopt(place.frame, temporary, &result->array);
    if (status != XRT_MANAGED_OK) return status;
    XrtPlace staged = {.frame=place.frame,.slot=temporary,.nulls=XRT_PLACE_NONNULL};
    status = xrt_place_move_replace(place, staged, NULL);
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_drop(place.frame, temporary) == XRT_MANAGED_OK, "retire an unpublished read");
    return status;
}

XRAY_API void xrt_net_read_into_drop(XrtNetReadInto *into) {
    if (!into) return;
    xrt_managed_drop(into->original);
    xrt_managed_drop(into->pending);
    *into = (XrtNetReadInto){0};
}

XR_FUNC int64_t xrt_net_read_into_finish(XrtNetReadInto *into, XrtPlace place, size_t temporary,
    XrtNetReadResult *result, XrtManagedStatus status, uint32_t source) {
    const XrtTaskResult cancellation = result->cancellation;
    const int64_t count = result->count;
    if (status == XRT_MANAGED_OK) status = xrt_net_read_into_publish(into, place, temporary, result);
    xrt_net_read_result_drop(result);
    xrt_net_read_into_drop(into);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
    xrt_native_task_check_result(cancellation, source);
    return count;
}
