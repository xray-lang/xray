/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xuxinglei@gmail.com>
 * Licensed under the MIT License
 */
#include "xnative_place.h"
#include <string.h>

/* The slot belongs to the reading activation or to a caller parked under it. */
static bool net_read_into_local(XrtPlace place) {
    XrtManagedRoot *root = xrt_native_values_existing_root(xrt_value_root_active());
    if (!root || !place.frame || place.external || place.nulls != XRT_PLACE_NONNULL) return false;
    XrtManagedRoot *owner = xrt_managed_frame_root(place.frame);
    return !owner || owner == root;
}

XRAY_API XrtManagedStatus xrt_net_read_into_prepare(XrtNetReadInto *into, XrtPlace place, int64_t maximum) {
    XRT_PROVEN(into && !into->prepared && !into->original && !into->pending,
        "a readInto reservation starts empty");
    if (!net_read_into_local(place)) return XRT_MANAGED_ARGUMENT;
    const XrtManagedHeader *original = NULL;
    XrtManagedStatus status = xrt_place_borrow(place, &original);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_backing_array_matches(original, XRT_BACKING_ARRAY_U8), "readInto borrows a byte array");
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

XR_FUNC XrtManagedStatus xrt_net_read_into_publish(XrtNetReadInto *into, XrtPlace place,
    XrtNetReadResult *result) {
    XRT_PROVEN(into && into->prepared && result, "readInto publishes only a prepared result");
    if (!net_read_into_local(place)) return XRT_MANAGED_ARGUMENT;
    if (result->count < 0 || result->cancellation.kind == XRT_TASK_CANCELLED) return XRT_MANAGED_OK;
    if (into->pending || !into->original || result->array == into->original || result->count > into->maximum ||
        !xrt_backing_array_matches(result->array, XRT_BACKING_ARRAY_U8) ||
        result->array->ops->billing != into->original->ops->billing) return XRT_MANAGED_ARGUMENT;
    XrtArrayBacking *scratch = (XrtArrayBacking *)result->array;
    if (scratch->length || !xr_signed_rc_unique(&scratch->managed.references)) return XRT_MANAGED_ARGUMENT;
    if ((uint64_t)result->count > scratch->capacity) return XRT_MANAGED_BOUNDS;

    /* The update holds the binding while the edit runs against its borrowed
     * owner. The scratch Array already exists, so publishing it as the
     * replacement cannot allocate. */
    NetReadIntoEdit edit = {.into=into,.scratch=scratch,.length=(size_t)result->count};
    XrtPlaceUpdate update = {0};
    XrtManagedStatus status = xrt_place_update_begin(place, &update);
    if (status != XRT_MANAGED_OK) return status;
    status = net_read_into_edit(xrt_place_update_owner(&update), &edit);
    if (status == XRT_MANAGED_OK && !edit.reused) {
        scratch->length = edit.length;
        xrt_place_update_publish(&update, result->array);
        result->array = NULL;
    }
    xrt_place_update_end(&update);
    return status;
}

XRAY_API void xrt_net_read_into_drop(XrtNetReadInto *into) {
    if (!into) return;
    xrt_managed_drop(into->original);
    xrt_managed_drop(into->pending);
    *into = (XrtNetReadInto){0};
}

XR_FUNC int64_t xrt_net_read_into_finish(XrtNetReadInto *into, XrtPlace place,
    XrtNetReadResult *result, XrtManagedStatus status, uint32_t source) {
    const XrtTaskResult cancellation = result->cancellation;
    const int64_t count = result->count;
    if (status == XRT_MANAGED_OK) status = xrt_net_read_into_publish(into, place, result);
    xrt_net_read_result_drop(result);
    xrt_net_read_into_drop(into);
    if (status != XRT_MANAGED_OK) xrt_fatal_managed(xrt_exec_current(), status, source);
    else (void)xrt_native_task_result_status(cancellation, source);
    return count;
}
