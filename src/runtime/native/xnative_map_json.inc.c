/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Boxed JSON scalars keep Map rows on the existing key/order layout.
 */
typedef struct MapJsonBoxInput {
    const XrtValuePlan *plan;
    uint64_t bytes[2];
} MapJsonBoxInput;

/* The JSON image fixes the tag at byte zero and the one-word payload at
 * the second word. A cold resolver may need to pin the value first. */
static XrtManagedHeader *map_json_input_owner(const uint64_t bytes[2]) {
    XrtManagedHeader *owner = NULL;
    if (xrt_value_json_owns(((const uint8_t *)bytes)[0])) memcpy(&owner, bytes + 1, sizeof(owner));
    return owner;
}

/* A Map and one of its boxes own the same value plan through distinct
 * producer identities. A box's conditional lane is set only by its binder. */
static bool map_json_box_layout(const XrtValuePlanSpec *value) {
    return value->json_scalar && value->size == sizeof(((MapJsonBoxInput *)0)->bytes) &&
        value->alignment == _Alignof(uint64_t) && value->sum.payload_offset == value->alignment;
}
static bool map_json_box_plan_retain(void *plan) {
    XrtValuePlanSpec value;
    return xrt_value_plan_view(plan, &value) == XRT_MANAGED_OK &&
        map_json_box_layout(&value) && xrt_value_plan_retain(plan);
}
static void map_json_box_plan_drop(void *plan) { xrt_value_plan_drop(plan); }

static bool map_json_is_box(const XrtRuntimeTypeSpec *spec) {
    return spec->capacity_offset == SIZE_MAX &&
        spec->fixed_size == sizeof(XrtManagedHeader) + sizeof(((MapJsonBoxInput *)0)->bytes) &&
        !spec->drop_payload && !spec->thaw_payload && spec->child_count <= 1 &&
        (!spec->child_count || spec->child_offsets[0] == sizeof(XrtManagedHeader) + _Alignof(uint64_t));
}

XR_UNUSED static bool map_json_box_ops_match(const XrtManagedOps *ops, const XrtValuePlan *plan) {
    const XrtRuntimeTypeSpec *spec = ops ?
        xrt_managed_ops_producer_spec(ops, map_json_box_plan_retain, map_json_box_plan_drop) : NULL;
    return spec && map_json_is_box(spec) && spec->code.context == plan;
}
static bool map_json_box_matches(const XrtManagedHeader *owner, const XrtValuePlan *plan) {
    const XrtRuntimeTypeSpec *spec = owner ?
        xrt_managed_producer_spec(owner, map_json_box_plan_retain, map_json_box_plan_drop) : NULL;
    return spec && map_json_is_box(spec) && spec->code.context == plan;
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_box_bind(XrtBillingOwner *billing,
    const XrtValuePlan *plan, XrtManagedOps **output) {
    XrtValuePlanSpec value;
    const XrtManagedStatus viewed = xrt_value_plan_view(plan, &value);
    XRT_PROVEN(viewed == XRT_MANAGED_OK && map_json_box_layout(&value) && !(sizeof(XrtManagedHeader) % value.alignment),
        "a JSON box binding names a JSON value plan of the box layout");
    XrtManagedLease identity = {(void *)plan, map_json_box_plan_retain, map_json_box_plan_drop};
    if (!value.dynamic_owners) return xrt_inline_payload_backing_bind(billing, &value, NULL, identity, output);
    const size_t offset = sizeof(XrtManagedHeader) + value.sum.payload_offset;
    XrtRuntimeTypeSpec spec = {.fixed_size=sizeof(XrtManagedHeader) + value.size,
        .alignment=_Alignof(XrtManagedHeader), .capacity_offset=SIZE_MAX, .code=identity,
        .child_offsets=&offset, .child_count=1};
    XrtRuntimeTypePlan *physical = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_tagged(billing, &spec, xrt_value_json_owned_lane, &physical);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, physical, output);
    xrt_runtime_type_plan_drop(physical);
    return status;
}

static XrtManagedStatus map_json_box_initialize(XrtManagedHeader *pending, void *context) {
    MapJsonBoxInput *input = context;
    return xrt_value_move_empty(input->plan, input->bytes, pending + 1);
}

static void map_json_box_finish(void *context) {
    MapJsonBoxInput *input = context;
    xrt_value_drop(input->plan, input->bytes);
}

static const XrtRuntimeTypeSpec *map_json_box_input(XrtManagedOps *ops, const void *bytes,
    MapJsonBoxInput *input) {
    const XrtRuntimeTypeSpec *spec = ops ?
        xrt_managed_ops_producer_spec(ops, map_json_box_plan_retain, map_json_box_plan_drop) : NULL;
    if (!spec || !map_json_is_box(spec)) return NULL;
    XrtValuePlanSpec value;
    const XrtValuePlan *plan = spec->code.context;
    if (xrt_value_plan_view(plan, &value) != XRT_MANAGED_OK || !bytes || (uintptr_t)bytes % value.alignment ||
        value.size != sizeof(input->bytes) || value.alignment > _Alignof(uint64_t)) return NULL;
    input->plan = plan;
    memcpy(input->bytes, bytes, value.size);
    if (!xrt_value_json_input_valid(plan, input->bytes)) return NULL;
    return spec;
}

/* Take the value owner before a provider can retire its original Root. */
static const XrtRuntimeTypeSpec *map_json_box_prepare(XrtManagedOps *ops, const void *bytes,
    MapJsonBoxInput *input, XrtManagedStatus *status) {
    MapJsonBoxInput borrowed;
    const XrtRuntimeTypeSpec *spec = map_json_box_input(ops, bytes, &borrowed);
    XRT_PROVEN(spec, "a JSON box is built from box Ops and an admitted value of their plan");
    *input = (MapJsonBoxInput){.plan=borrowed.plan};
    *status = xrt_value_copy_empty(borrowed.plan, borrowed.bytes, input->bytes);
    return *status == XRT_MANAGED_OK ? spec : NULL;
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_box_create(XrtManagedOps *ops, const void *bytes,
    XrtManagedHeader **empty) {
    MapJsonBoxInput input;
    XrtManagedStatus status;
    const XrtRuntimeTypeSpec *spec = map_json_box_prepare(ops, bytes, &input, &status);
    if (!spec) return status;
    const XrtManagedSlotConstruction construction = {map_json_box_initialize, map_json_box_finish, &input};
    status = xrt_managed_construct(ops, spec->fixed_size, &construction, empty);
    map_json_box_finish(&input);
    return status;
}

/* The box is made while the unpublished Map or the held binding owns the input. */
static XrtManagedStatus map_json_box_owned(XrtManagedOps *ops, const void *bytes, XrtManagedHeader **empty) {
    MapJsonBoxInput input;
    XrtManagedStatus status;
    const XrtRuntimeTypeSpec *spec = map_json_box_prepare(ops, bytes, &input, &status);
    if (!spec) return status;
    XrtManagedPending pending = {0};
    status = xrt_managed_prepare(ops, spec->fixed_size, &pending);
    if (status == XRT_MANAGED_OK) status = map_json_box_initialize(pending.value, &input);
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    xrt_managed_abort(&pending);
    map_json_box_finish(&input);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_map_json_get(const XrtMapBacking *map, const XrtValuePlan *plan,
    const XrtStringBacking *key, void *output, bool *found) {
    XRT_PROVEN(xrt_map_json_value_matches((const XrtManagedHeader *)map, plan) && map_shape(map) &&
        xrt_backing_string_matches((const XrtManagedHeader *)key) && found,
        "a JSON Map read names a whole Map of its element and a String key");

    const XrtMapBackingRow *match = NULL;
    XrtManagedStatus status = map_find(map, key, NULL, &match);
    if (status == XRT_MANAGED_OK && match) {
        XRT_PROVEN(map_json_box_matches(match->value_owner, plan), "a JSON Map row holds a box of its element");
        if (output) status = xrt_value_copy_empty(plan, match->value_owner + 1, output);
    }
    if (status == XRT_MANAGED_OK) *found = match != NULL;
    return status;
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_at(const XrtMapBacking *map, const XrtValuePlan *plan,
    int64_t ordinal, XrtManagedHeader **key, void *value) {
    XRT_PROVEN(xrt_map_json_value_matches((const XrtManagedHeader *)map, plan) && map_shape(map) &&
        !!key != !!value, "an ordinal JSON Map read names a whole Map of its element and one output");
    if (ordinal < 0 || (uint64_t)ordinal >= map->length) return XRT_MANAGED_BOUNDS;
    size_t index = map_order_entry(map, (size_t)ordinal);
    XRT_PROVEN(index != SIZE_MAX, "every ordinal below the length names a live entry");
    const XrtMapBackingRow *entry = &map->rows[index];
    XRT_PROVEN(entry->key && xrt_backing_string_matches(&entry->key->managed) &&
        map_json_box_matches(entry->value_owner, plan), "a live JSON Map entry holds a String key and a box of its element");
    if (value) return xrt_value_copy_empty(plan, entry->value_owner + 1, value);
    XrtManagedHeader *owner = &entry->key->managed;
    if (!xrt_managed_retain(owner)) return XRT_MANAGED_REFCOUNT;
    *key = owner;
    return XRT_MANAGED_OK;
}

typedef struct MapJsonValues {
    const XrtMapBacking *map;
    const XrtValuePlan *element;
    size_t order;
} MapJsonValues;

static XrtManagedStatus map_json_next_value(void *context, const void **row) {
    MapJsonValues *values = context;
    while (values->order < values->map->order_count) {
        size_t order = values->order++;
        size_t ordinal = values->map->rows[order].order;
        if (!ordinal) continue;
        XRT_PROVEN(ordinal <= values->map->length, "the order column names live entries");
        const XrtMapBackingRow *entry = &values->map->rows[ordinal - 1];
        XRT_PROVEN(entry->key && entry->entry_order == order && map_json_box_matches(entry->value_owner,values->element),
            "the order column names each live entry once and its box holds the element");
        *row = entry->value_owner + 1;
        return XRT_MANAGED_OK;
    }
    return XRT_MANAGED_OK;
}

XR_FUNCDEF XrtManagedStatus xrt_map_json_values_held(
    const XrtMapBacking *map, const XrtBoundInlineArray *array, XrtManagedHeader **empty) {
    XRT_PROVEN(array && xrt_map_json_value_matches((const XrtManagedHeader *)map,array->element) && map_shape(map),
        "a JSON Map values snapshot names a whole Map and an Array of its element");
    MapJsonValues values = {.map=map,.element=array->element};
    const XrtJsonArrayProjection input = {array->ops,array->element,map->length,map_json_next_value,&values};
    return xrt_array_backing_json_project(&input,empty);
}

/* JSON display borrows the original ordered Map or inline Array. Type zero
 * identifies a key node, which points directly to its String backing. */
static int json_display_read(const void *context, XrValueFormatNode node, XrValueFormatView *view) {
    const XrtValueImage *image = context;
    if (!node.type) {
        const XrtStringBacking *key = node.value;
        if (!xrt_backing_string_matches((const XrtManagedHeader *)key)) return 0;
        view->kind = XR_VALUE_FORMAT_BYTES;
        view->bytes = (const unsigned char *)key->bytes;
        view->size = key->length;
        view->quote = '"';
        return 1;
    }
    const XrtValueImageType *type = &image->types[node.type - 1];
    const uint8_t *bytes = node.value;
    const uint8_t tag = bytes[type->sum_tag];
    if (tag >= type->variant_count || !xrt_value_json_input_valid(NULL, bytes)) return 0;
    if (tag == XR_XIR_JSON_ARRAY_ARM || tag == XR_XIR_JSON_OBJECT_ARM) {
        XrtManagedHeader *owner = NULL;
        memcpy(&owner, bytes + type->sum_payload, sizeof(owner));
        const XrtArrayBacking *array = (const XrtArrayBacking *)owner;
        const XrtMapBacking *map = (const XrtMapBacking *)owner;
        view->kind = tag == XR_XIR_JSON_ARRAY_ARM ? XR_VALUE_FORMAT_ARRAY : XR_VALUE_FORMAT_MAP;
        view->unsigned_value = tag == XR_XIR_JSON_ARRAY_ARM ? array->length : map->length;
        return 1;
    }
    XrValueFormatNode payload = {NULL, node.type};
    if (tag != XR_XIR_JSON_NULL_ARM) {
        const XrtValueImageVariant *variant = &image->variants[type->first_variant + tag];
        const XrtValueImageSlot *field = &image->slots[type->first_field + variant->first_field];
        payload = (XrValueFormatNode){bytes + field->offset, field->type};
    }
    return xrt_inline_format_read(image, payload, view);
}

static int json_display_child(const void *context, XrValueFormatNode node, uint32_t index,
    XrValueFormatNode *child) {
    const XrtValueImage *image = context;
    const XrtValueImageType *type = &image->types[node.type - 1];
    const uint8_t *bytes = node.value;
    XrtManagedHeader *owner = NULL;
    memcpy(&owner, bytes + type->sum_payload, sizeof(owner));
    if (bytes[type->sum_tag] == XR_XIR_JSON_ARRAY_ARM) {
        const void *row = NULL;
        const XrtValuePlan *element = xrt_array_backing_inline_element(owner);
        if (xrt_array_backing_inline_at((const XrtArrayBacking *)owner, element, index, &row) != XRT_MANAGED_OK)
            return 0;
        *child = (XrValueFormatNode){row, node.type};
        return 1;
    }
    const XrtMapBacking *map = (const XrtMapBacking *)owner;
    if (!map_shape(map)) return 0;
    size_t position = map_order_entry(map, index / 2u);
    if (position == SIZE_MAX) return 0;
    const XrtMapBackingRow *entry = &map->rows[position];
    if (index % 2u) {
        if (!map_json_box_matches(entry->value_owner, xrt_map_json_value_plan(owner))) return 0;
        *child = (XrValueFormatNode){entry->value_owner + 1, node.type};
    } else {
        *child = (XrValueFormatNode){entry->key, 0};
    }
    return 1;
}

XR_FUNCDEF XrtManagedStatus xrt_string_backing_json_display_held(const XrtBackingTypes *types,
    const XrtValueImage *image, uint32_t type_id, const void *bytes, XrtManagedHeader **empty) {
    XRT_PROVEN(bytes && image && image->types && type_id && type_id <= image->type_count &&
        xrt_value_image_json_scalar_shape(image, type_id - 1), "a JSON display names a JSON value of the image");
    const XrValueFormatReader reader = {image, json_display_read, json_display_child};
    return xrt_string_backing_format_create(types, reader,
        (XrValueFormatNode){bytes, type_id}, empty);
}
