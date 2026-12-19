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
    XRT_PROVEN(xrt_map_json_value_matches(owner,edit->binding->element) && map_shape(edit->source),
        "a JSON Map edit names a whole Map of its element");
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
    XRT_PROVEN(false, "a JSON Map update is a set, remove or clear");
    XR_UNREACHABLE();
}
static XrtManagedStatus map_json_update_append(XrtMapBacking *map, const XrtStringBacking *key,
    XrtManagedHeader *value, const XrtValuePlan *plan) {
    XRT_PROVEN(map_json_box_matches(value,plan), "a JSON Map row holds a box of its element");
    MapProbe probe;
    XrtManagedStatus status = map_probe(map,key,&probe);
    return status == XRT_MANAGED_OK ? map_owned_publish(map,key,value,probe) : status;
}
static XrtManagedStatus map_json_update_copy(const MapJsonEdit *edit,
    MapDestination *destination, XrtManagedHeader *box) {
    XrtMapBacking *map = NULL;
    XrtManagedStatus status = map_prepare_ops(destination,edit->binding->ops,edit->plan.capacity,&map);
    if (status != XRT_MANAGED_OK) return status;
    if (edit->operation != XRT_MAP_UPDATE_CLEAR) {
        for (size_t ordinal = 0; ordinal < edit->source->length && status == XRT_MANAGED_OK; ++ordinal) {
            size_t entry = map_order_entry(edit->source,ordinal);
            XRT_PROVEN(entry != SIZE_MAX, "every ordinal below the length names a live entry");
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

XR_FUNCDEF XrtManagedStatus xrt_map_json_update_place(XrtPlace place,
    const XrtMapJsonUpdate *update, bool *removed) {
    XRT_PROVEN(update && update->resolve && removed, "a JSON Map update names its resolver and removed flag");
    const XrtMapJsonUpdate input = *update;
    XRT_PROVEN(input.operation == XRT_MAP_UPDATE_SET || input.operation == XRT_MAP_UPDATE_REMOVE ||
        input.operation == XRT_MAP_UPDATE_CLEAR, "a JSON Map update is a set, remove or clear");
    XrtManagedHeader *key = (XrtManagedHeader *)input.key;
    XRT_PROVEN(input.operation == XRT_MAP_UPDATE_CLEAR || xrt_backing_string_matches(key),
        "a keyed JSON Map update names a String key");
    /* Resolving a cold image may run the allocator before the box is made. */
    uint64_t scalar[2];
    XrtManagedHeader *value_owner = NULL;
    if (input.operation == XRT_MAP_UPDATE_SET) {
        XRT_PROVEN(input.scalar && !((uintptr_t)input.scalar % _Alignof(uint64_t)), "a JSON Map set names an aligned value");
        memcpy(scalar, input.scalar, sizeof(scalar));
        XRT_PROVEN(xrt_value_json_input_valid(NULL, scalar), "compiled code passes admitted JSON values");
        value_owner = map_json_input_owner(scalar);
    }
    XrtPlaceUpdate held = {0};
    XrtManagedStatus status = xrt_place_update_begin(place,&held);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *held_key = NULL;
    XrtManagedHeader *held_value = NULL;
    /* A callback can retire a different Root that currently owns this key. */
    if (input.operation != XRT_MAP_UPDATE_CLEAR) {
        if (xrt_managed_retain(key)) held_key = key;
        else status = XRT_MANAGED_REFCOUNT;
    }
    if (status == XRT_MANAGED_OK && value_owner) {
        if (xrt_managed_retain(value_owner)) held_value = value_owner;
        else status = XRT_MANAGED_REFCOUNT;
    }
    XrtBoundJsonMap binding = {0};
    if (status == XRT_MANAGED_OK) status = input.resolve(input.context, &binding);
    XRT_PROVEN(status != XRT_MANAGED_OK || map_json_binding_valid(&binding),
        "a resolved JSON Map binding names Ops and boxes of its element");
    MapJsonEdit edit = {.binding=&binding,.operation=input.operation,.key=input.key};
    if (status == XRT_MANAGED_OK) status = map_json_edit_plan(xrt_place_update_owner(&held),&edit);
    XrtManagedHeader *box = NULL;
    if (status == XRT_MANAGED_OK && !edit.plan.noop && input.operation == XRT_MAP_UPDATE_SET)
        status = map_json_box_owned(binding.boxes, scalar, &box);
    if (status == XRT_MANAGED_OK && !edit.plan.noop) {
        if (edit.plan.capacity <= edit.source->capacity && xr_signed_rc_unique(&edit.source->managed.references))
            status = map_json_update_unique(&edit,box);
        else {
            XrtManagedHeader *made = NULL;
            MapDestination destination = {.empty=&made};
            status = map_json_update_copy(&edit,&destination,box);
            if (status == XRT_MANAGED_OK) xrt_place_update_publish(&held,made);
        }
    }
    xrt_managed_drop(box);
    xrt_managed_drop(held_value);
    xrt_managed_drop(held_key);
    xrt_place_update_end(&held);
    if (status == XRT_MANAGED_OK) *removed = input.operation == XRT_MAP_UPDATE_REMOVE && !edit.plan.noop;
    return status;
}
