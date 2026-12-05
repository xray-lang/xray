/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * A JSON Map uses the same actual-binding and insertion-order transactions.
 */
typedef struct MapJsonEdit {
    const XrtBoundJsonMap *binding;
    XrtMapUpdateKind operation;
    const XrtStringBacking *key;
    XrtMapBacking *source;
    MapEdit plan;
} MapJsonEdit;

static XrtManagedStatus map_json_edit_plan(XrtManagedHeader *owner, void *context) {
    MapJsonEdit *edit = context;
    edit->source = (XrtMapBacking *)owner;
    if (!xrt_map_json_value_matches(owner,edit->binding->element) || !map_shape(edit->source))
        return XRT_MANAGED_ARGUMENT;
    return map_edit_shape(edit->source,edit->operation,edit->key,&edit->plan);
}

static XrtManagedStatus map_json_update_unique(const MapJsonEdit *edit, XrtManagedHeader *box) {
    XrtMapBacking *map = edit->source;
    MapProbe probe = edit->plan.probe;
    switch (edit->operation) {
    case XRT_MAP_UPDATE_SET:
        return map_owned_publish(map,edit->key,box,probe);
    case XRT_MAP_UPDATE_REMOVE: {
        MapDelete deletion;
        XrtManagedStatus status = map_delete_preflight(map,probe.entry_id,probe.bucket,&deletion);
        if (status != XRT_MANAGED_OK) return status;
        XrtManagedHeader *retired = NULL;
        XrtStringBacking *key = map_delete_publish(map,probe.entry_id,probe.bucket,deletion,&retired);
        xrt_managed_drop(retired);
        xrt_managed_drop(&key->managed);
        return XRT_MANAGED_OK;
    }
    case XRT_MAP_UPDATE_CLEAR:
        map_clear_publish(map,true);
        return XRT_MANAGED_OK;
    }
    return XRT_MANAGED_ARGUMENT;
}
static XrtManagedStatus map_json_update_append(XrtMapBacking *map, const XrtStringBacking *key,
    XrtManagedHeader *value, const XrtValuePlan *plan) {
    if (!map_json_box_matches(value,plan)) return XRT_MANAGED_ARGUMENT;
    MapProbe probe;
    XrtManagedStatus status = map_probe(map,key,&probe);
    return status == XRT_MANAGED_OK ? map_owned_publish(map,key,value,probe) : status;
}
static XrtManagedStatus map_json_update_copy(const MapJsonEdit *edit,
    const MapDestination *destination, XrtManagedHeader *box) {
    XrtMapBacking *map = NULL;
    XrtManagedStatus status = map_prepare_ops(destination,edit->binding->ops,edit->plan.capacity,&map);
    if (status != XRT_MANAGED_OK) return status;
    if (edit->operation != XRT_MAP_UPDATE_CLEAR) {
        for (size_t ordinal = 0; ordinal < edit->source->length && status == XRT_MANAGED_OK; ++ordinal) {
            size_t entry = map_order_entry(edit->source,ordinal);
            if (entry == SIZE_MAX) { status = XRT_MANAGED_ARGUMENT; break; }
            bool match = entry + 1 == edit->plan.probe.entry_id;
            if (match && edit->operation == XRT_MAP_UPDATE_REMOVE) continue;
            const XrtMapBackingRow *row = &edit->source->rows[entry];
            status = map_json_update_append(map,row->key,match ? box : row->value_owner,edit->binding->element);
        }
        if (status == XRT_MANAGED_OK && edit->operation == XRT_MAP_UPDATE_SET && !edit->plan.probe.entry_id)
            status = map_json_update_append(map,edit->key,box,edit->binding->element);
    }
    return map_finish(destination,status);
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_update_place(XrtPlace place, XrtManagedFrame *frame,
    size_t workspace, const XrtBoundJsonMap *binding, XrtMapUpdateKind operation,
    const XrtStringBacking *key, const void *scalar, bool *removed) {
    if (!map_json_binding_valid(binding) || !removed ||
        (operation != XRT_MAP_UPDATE_CLEAR && !xrt_backing_string_matches((const XrtManagedHeader *)key)) ||
        (operation == XRT_MAP_UPDATE_SET && !scalar)) return XRT_MANAGED_ARGUMENT;
    XrtPlaceReplacement replacement = {0};
    XrtManagedStatus status = xrt_place_replacement_begin(place,frame,workspace,&replacement);
    if (status != XRT_MANAGED_OK) return status;
    MapJsonEdit edit = {.binding=binding,.operation=operation,.key=key};
    status = xrt_managed_slot_reserved_apply(&replacement,map_json_edit_plan,&edit);
    XrtManagedHeader *held_key = NULL, *box = NULL;
    if (status == XRT_MANAGED_OK && !edit.plan.noop && operation == XRT_MAP_UPDATE_SET) {
        /* The allocator may drain a different Root owning the incoming key. */
        held_key = (XrtManagedHeader *)key;
        if (!xrt_managed_retain(held_key)) { held_key = NULL; status = XRT_MANAGED_REFCOUNT; }
        if (status == XRT_MANAGED_OK) status = map_json_box_owned(binding->boxes,scalar,&box);
    }
    if (status == XRT_MANAGED_OK && !edit.plan.noop) {
        if (edit.plan.capacity <= edit.source->capacity && xr_signed_rc_unique(&edit.source->managed.references))
            status = map_json_update_unique(&edit,box);
        else {
            MapDestination destination = {frame,workspace,NULL,&replacement};
            status = map_json_update_copy(&edit,&destination,box);
            if (status == XRT_MANAGED_OK) status = xrt_place_replacement_publish(&replacement);
        }
    }
    xrt_managed_drop(box);
    xrt_managed_drop(held_key);
    XR_CHECK(xrt_place_replacement_end(&replacement) == XRT_MANAGED_OK,
        "the JSON Map update releases its binding and workspace after cleanup");
    if (status == XRT_MANAGED_OK) *removed = operation == XRT_MAP_UPDATE_REMOVE && !edit.plan.noop;
    return status;
}
