/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Ordered record Map rows retain immutable boxes described by exact plans.
 */
static bool map_record_box_plan_retain(void *plan) {
    XrtValuePlanSpec row;
    return xrt_value_plan_fixed_record(plan, &row) && xrt_value_plan_retain(plan);
}
static void map_record_box_plan_drop(void *plan) { xrt_value_plan_drop(plan); }

static bool map_record_box_shape(const XrtRuntimeTypeSpec *spec, const XrtValuePlan *plan) {
    XrtValuePlanSpec row;
    return spec->code.context == plan && xrt_value_plan_fixed_record(plan, &row) &&
        spec->fixed_size == sizeof(XrtManagedHeader) + row.size &&
        spec->capacity_offset == SIZE_MAX && spec->child_count == row.owned_count;
}
XR_UNUSED static bool map_record_box_matches(const XrtManagedHeader *box, const XrtValuePlan *plan) {
    const XrtRuntimeTypeSpec *spec = box ?
        xrt_managed_producer_spec(box, map_record_box_plan_retain, map_record_box_plan_drop) : NULL;
    return spec && map_record_box_shape(spec, plan);
}
static const XrtRuntimeTypeSpec *map_record_box_ops(const XrtManagedOps *ops, const XrtValuePlan *plan) {
    const XrtRuntimeTypeSpec *spec = ops ?
        xrt_managed_ops_producer_spec(ops, map_record_box_plan_retain, map_record_box_plan_drop) : NULL;
    return spec && map_record_box_shape(spec, plan) ? spec : NULL;
}
/* The literal constructor already pins the complete record before preparing
 * its private box. The unpublished Map owns the resulting box only on success. */
static XrtManagedStatus map_record_box_copy(XrtManagedOps *ops, const XrtValuePlan *plan,
    const void *row, XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *spec = map_record_box_ops(ops, plan);
    XRT_PROVEN(spec, "record boxes are built from the box Ops of their plan");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(ops, spec->fixed_size, &pending);
    if (status == XRT_MANAGED_OK) status = xrt_value_copy_empty(plan, row, pending.value + 1);
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    xrt_managed_abort(&pending);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_record_box_bind(XrtBillingOwner *billing,
    const XrtValuePlan *plan, XrtManagedOps **output) {
    XrtValuePlanSpec row;
    const bool fixed = xrt_value_plan_fixed_record(plan, &row);
    XRT_PROVEN(billing && output && !*output && fixed, "a record box binding names a fixed record and an empty output");
    if (!xrt_value_plan_retain((XrtValuePlan *)plan)) return XRT_MANAGED_REFCOUNT;
    size_t local[8], *offsets = local;
    void *allocated = NULL;
    size_t bytes = 0;
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (row.owned_count > sizeof(local) / sizeof(*local)) {
        if (row.owned_count > SIZE_MAX / sizeof(*offsets)) status = XRT_MANAGED_OVERFLOW;
        else {
            bytes = row.owned_count * sizeof(*offsets);
            status = xrt_managed_metadata_allocate(billing, bytes, &allocated);
            offsets = allocated;
        }
    }
    if (status == XRT_MANAGED_OK) {
        XrtManagedLease lease = {(void *)plan, map_record_box_plan_retain, map_record_box_plan_drop};
        status = xrt_inline_payload_backing_bind(billing, &row, offsets, lease, output);
    }
    if (allocated) xrt_managed_metadata_free(billing, allocated, bytes);
    xrt_value_plan_drop((XrtValuePlan *)plan);
    return status;
}

typedef struct MapRecordBoxConstruction {
    const XrtValuePlan *plan;
    void *scratch;
} MapRecordBoxConstruction;

static XrtManagedStatus map_record_box_initialize(XrtManagedHeader *pending, void *context) {
    MapRecordBoxConstruction *input = context;
    return xrt_value_move_empty(input->plan, input->scratch, pending + 1);
}
static void map_record_box_finish(void *context) {
    MapRecordBoxConstruction *input = context;
    if (input->scratch) xrt_value_drop(input->plan, input->scratch);
    input->scratch = NULL;
}
XR_FUNCDEF XrtManagedStatus xrt_map_record_box_create(
    XrtManagedOps *ops, const void *row, void *scratch, XrtManagedHeader **empty) {
    const XrtRuntimeTypeSpec *spec = ops ?
        xrt_managed_ops_producer_spec(ops, map_record_box_plan_retain, map_record_box_plan_drop) : NULL;
    XRT_PROVEN(spec, "record boxes are built from record box Ops");
    const XrtValuePlan *plan = spec->code.context;
    XRT_PROVEN(map_record_box_shape(spec, plan), "record box Ops bind a fixed record of their plan");
    XrtManagedStatus status = xrt_value_copy_empty(plan, row, scratch);
    if (status != XRT_MANAGED_OK) return status;
    MapRecordBoxConstruction input = {plan, scratch};
    const XrtManagedSlotConstruction construction = {map_record_box_initialize, map_record_box_finish, &input};
    status = xrt_managed_construct(ops, spec->fixed_size, &construction, empty);
    map_record_box_finish(&input);
    return status;
}

typedef struct MapRecordConstruction {
    const XrtMapRecordInput *entries;
    size_t pinned;
} MapRecordConstruction;

static XrtManagedStatus map_record_insert(XrtMapBacking *map, const XrtStringBacking *key,
    XrtManagedHeader *box) {
    MapProbe probe;
    XrtManagedStatus status = map_probe(map, key, &probe);
    return status == XRT_MANAGED_OK ? map_owned_publish(map, key, box, probe) : status;
}
static XrtManagedStatus map_record_initialize(XrtManagedHeader *pending, void *context) {
    const MapRecordConstruction *input = context;
    for (size_t i = 0; i < input->pinned; ++i) {
        const XrtMapRecordInput *entry = &input->entries[i];
        XrtManagedStatus status = map_record_insert((XrtMapBacking *)pending, entry->key, entry->box);
        if (status != XRT_MANAGED_OK) return status;
    }
    return XRT_MANAGED_OK;
}
static void map_record_finish(void *context) {
    MapRecordConstruction *input = context;
    while (input->pinned) {
        const XrtMapRecordInput *entry = &input->entries[--input->pinned];
        xrt_managed_drop(entry->box);
        xrt_managed_drop(&entry->key->managed);
    }
}

XR_FUNCDEF XrtManagedStatus xrt_map_record_create(
    XrtManagedOps *ops, const XrtMapRecordInput *entries, size_t count, XrtManagedHeader **empty) {
    const XrtValuePlan *plan = xrt_map_record_ops_plan(ops);
    XRT_PROVEN(plan && (!count || entries), "a record Map construction names record Map Ops and its entries");
    size_t capacity = 0;
    XrtManagedStatus status = map_capacity(0, count, &capacity);
    if (status != XRT_MANAGED_OK) return status;
    MapRecordConstruction input = {entries, 0};
    for (; input.pinned < count; ++input.pinned) {
        const XrtMapRecordInput *entry = &entries[input.pinned];
        XrtManagedHeader *key = (XrtManagedHeader *)entry->key;
        XRT_PROVEN(xrt_backing_string_matches(key) && map_record_box_matches(entry->box, plan),
            "record Map entries pair a String key with a box of the element");
        if (!xrt_managed_retain(key)) { status = XRT_MANAGED_REFCOUNT; break; }
        if (!xrt_managed_retain(entry->box)) {
            xrt_managed_drop(key);
            status = XRT_MANAGED_REFCOUNT;
            break;
        }
    }
    if (status == XRT_MANAGED_OK) {
        const XrtManagedSlotConstruction construction = {map_record_initialize, map_record_finish, &input};
        status = xrt_managed_construct(ops,
            sizeof(XrtMapBacking) + capacity * sizeof(XrtMapBackingRow), &construction, empty);
    }
    map_record_finish(&input);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_record_at(const XrtMapBacking *map, const XrtValuePlan *plan,
    const XrtStringBacking *key, const void **empty) {
    XRT_PROVEN(plan && xrt_map_record_value_plan((const XrtManagedHeader *)map) == plan && map_shape(map) &&
        xrt_backing_string_matches((const XrtManagedHeader *)key) && empty && !*empty,
        "a record Map read names a whole Map of its element, a String key and an empty output");
    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    if (status == XRT_MANAGED_OK && match) {
        XRT_PROVEN(map_record_box_matches(match->value_owner, plan), "a record Map row holds a box of its element");
        *empty = match->value_owner + 1;
    }
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_map_record_get(const XrtMapBacking *map, const XrtValuePlan *plan,
    const XrtStringBacking *key, void *output, bool *found) {
    XRT_PROVEN(found, "a record Map read names its found flag");
    const void *row = NULL;
    XrtManagedStatus status = xrt_map_record_at(map, plan, key, &row);
    if (status == XRT_MANAGED_OK && row && output) status = xrt_value_copy_empty(plan, row, output);
    if (status == XRT_MANAGED_OK) *found = row != NULL;
    return status;
}

typedef struct MapRecordEdit {
    const XrtValuePlan *plan;
    XrtMapRecordInput entry;
    XrtMapBacking *source;
    MapEdit edit;
} MapRecordEdit;

static XrtManagedStatus map_record_edit_plan(XrtManagedHeader *owner, void *context) {
    MapRecordEdit *pending = context;
    XRT_PROVEN(xrt_map_record_value_plan(owner) == pending->plan && map_shape((const XrtMapBacking *)owner),
        "a record Map edit names a whole Map of its element");
    pending->source = (XrtMapBacking *)owner;
    return map_edit_shape(pending->source, XRT_MAP_UPDATE_SET, pending->entry.key, &pending->edit);
}
static XrtManagedStatus map_record_edit_copy(const MapRecordEdit *pending,
    MapDestination *destination, XrtManagedOps *ops) {
    XrtMapBacking *map = NULL;
    XrtManagedStatus status = map_prepare_ops(destination, ops, pending->edit.capacity, &map);
    if (status != XRT_MANAGED_OK) return status;
    for (size_t i = 0; i < pending->source->length && status == XRT_MANAGED_OK; ++i) {
        size_t index = map_order_entry(pending->source, i);
        XRT_PROVEN(index != SIZE_MAX, "every ordinal below the length names a live entry");
        const XrtMapBackingRow *row = &pending->source->rows[index];
        XrtManagedHeader *box = index + 1 == pending->edit.probe.entry_id ? pending->entry.box : row->value_owner;
        XRT_PROVEN(map_record_box_matches(box, pending->plan), "a record Map row holds a box of its element");
        status = map_record_insert(map, row->key, box);
    }
    if (status == XRT_MANAGED_OK && !pending->edit.probe.entry_id)
        status = map_record_insert(map, pending->entry.key, pending->entry.box);
    return map_finish(destination, status);
}

static XrtManagedStatus map_record_set(XrtPlace place,
    XrtManagedOps *ops, MapRecordEdit pending, XrtManagedOps *boxes, const void *row) {
    XrtManagedHeader *key = &pending.entry.key->managed;
    XrtPlaceUpdate held = {0};
    XrtManagedStatus status = xrt_place_update_begin(place, &held);
    if (status != XRT_MANAGED_OK) return status;
    bool held_key = xrt_managed_retain(key);
    if (!held_key) status = XRT_MANAGED_REFCOUNT;
    if (status == XRT_MANAGED_OK)
        status = map_record_edit_plan(xrt_place_update_owner(&held), &pending);
    XrtManagedHeader *held_box = NULL;
    size_t pins = 0;
    if (status == XRT_MANAGED_OK && boxes) {
        status = xrt_value_pin_owners(pending.plan, row, &pins);
        if (status == XRT_MANAGED_OK) status = map_record_box_copy(boxes, pending.plan, row, &held_box);
    } else if (status == XRT_MANAGED_OK) {
        if (xrt_managed_retain(pending.entry.box)) held_box = pending.entry.box;
        else status = XRT_MANAGED_REFCOUNT;
    }
    if (status == XRT_MANAGED_OK) {
        pending.entry.box = held_box;
        if (pending.edit.capacity <= pending.source->capacity &&
            xr_signed_rc_unique(&pending.source->managed.references))
            status = map_owned_publish(pending.source, pending.entry.key, held_box, pending.edit.probe);
        else {
            XrtManagedHeader *made = NULL;
            MapDestination destination = {.empty=&made};
            status = map_record_edit_copy(&pending, &destination, ops);
            if (status == XRT_MANAGED_OK) xrt_place_update_publish(&held, made);
        }
    }
    xrt_managed_drop(held_box);
    xrt_value_unpin_prefix(pending.plan, row, &pins);
    XR_CHECK(!pins, "record Map SET retires every pinned row owner");
    if (held_key) xrt_managed_drop(key);
    xrt_place_update_end(&held);
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_record_set_place(XrtPlace place,
    XrtManagedOps *ops, const XrtMapRecordInput *entry) {
    const XrtValuePlan *plan = xrt_map_record_ops_plan(ops);
    XRT_PROVEN(plan && entry && xrt_backing_string_matches((const XrtManagedHeader *)entry->key) &&
        map_record_box_matches(entry->box, plan), "a record Map set names a String key and a box of the element");
    return map_record_set(place, ops, (MapRecordEdit){.plan=plan,.entry=*entry}, NULL, NULL);
}

XR_FUNCDEF XrtManagedStatus xrt_map_record_set_value(XrtPlace place,
    const XrtBoundRecordMap *binding, const XrtStringBacking *key, const void *row) {
    XRT_PROVEN(binding && binding->element && xrt_map_record_ops_plan(binding->ops) == binding->element &&
        map_record_box_ops(binding->boxes, binding->element) && row &&
        xrt_backing_string_matches((const XrtManagedHeader *)key) &&
        place.frame && !place.external && place.nulls == XRT_PLACE_NONNULL,
        "a record Map value set names its bound element, a String key, a row and a frame place");
    const MapRecordEdit edit = {.plan=binding->element, .entry.key=(XrtStringBacking *)key};
    return map_record_set(place, binding->ops, edit, binding->boxes, row);
}
