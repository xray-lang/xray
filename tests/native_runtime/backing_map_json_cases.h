/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * JSON scalar boxes and their exact receiver plans survive the producing Root.
 */
typedef struct MapJsonScalar {
    uint8_t tag;
    union { uint8_t boolean; int64_t integer; double decimal; XrtManagedHeader *string; } payload;
} MapJsonScalar;

static XrtValuePlan *json_scalar_plan(XrtBillingOwner *billing, bool json, bool string_arm) {
    XrtValuePlan *boolean = inline_array_leaf(billing, XRT_VALUE_BOOL, 1, 1, false);
    XrtValuePlan *integer = inline_array_leaf(billing, XRT_VALUE_I64, sizeof(int64_t), _Alignof(int64_t), false);
    XrtValuePlan *decimal = inline_array_leaf(billing, XRT_VALUE_F64, sizeof(double), _Alignof(double), false);
    XrtValuePlan *string = string_arm ? inline_array_leaf(billing, XRT_VALUE_STRING,
        sizeof(XrtManagedHeader *), _Alignof(XrtManagedHeader *), true) : NULL;
    const size_t offset = offsetof(MapJsonScalar, payload);
    const XrtValueSlotSpec fields[] = {
        {.type=boolean, .offset=offset}, {.type=integer, .offset=offset},
        {.type=decimal, .offset=offset}, {.type=string, .offset=offset}
    };
    const XrtValueSumVariantSpec variants[] = {{0, 0}, {0, 1}, {1, 1}, {2, 1}, {3, 1}};
    const XrtValuePlanSpec shape = {
        .kind=XRT_VALUE_SUM, .size=sizeof(MapJsonScalar), .alignment=_Alignof(MapJsonScalar),
        .fields=fields, .field_count=string_arm ? 4 : 3,
        .sum={0, 1, offset, variants, string_arm ? 5 : 4}, .json_scalar=json, .dynamic_owners=string_arm
    };
    XrtValuePlan *plan = NULL;
    OK(xrt_value_plan_new(billing, &shape, &plan));
    xrt_value_plan_drop(string);
    xrt_value_plan_drop(decimal);
    xrt_value_plan_drop(integer);
    xrt_value_plan_drop(boolean);
    return plan;
}

static XrtValuePlan *json_map_scalar_plan(XrtBillingOwner *billing, bool json) {
    return json_scalar_plan(billing, json, false);
}

typedef struct JsonArrayAllocation {
    XrtManagedRoot *source;
    XrtManagedRoot *destination;
    size_t callbacks;
} JsonArrayAllocation;

static void json_array_allocation(void *context, void *memory, bool allocating) {
    (void)memory;
    if (allocating) {
        JsonArrayAllocation *watch = context;
        ++watch->callbacks;
        BAD(xrt_managed_root_drain(watch->destination));
        OK(xrt_managed_root_drain(watch->source));
    }
}

static void json_array_string_inputs_stay_live(void) {
    Fixture source, destination;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&destination, SIZE_MAX);
    XrtValuePlan *element = json_scalar_plan(destination.billing, true, true);
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(destination.billing, element, &ops));
    OK(xrt_array_backing_inline_create(destination.frame, 0, ops, NULL, 0, 0));
    XrtManagedHeader *prior = borrow(&destination, 0);
    XrtManagedHeader *text = &map_key(&source, 0, "snow", 4)->managed;
    MapJsonScalar rows[] = {
        {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=text},
        {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=prior}
    };
    XrtBillingStats before = xrt_billing_owner_stats(destination.billing);
    BAD(xrt_array_backing_inline_create(destination.frame, 0, ops, rows, 2, 3));
    rows[1].payload.string = NULL;
    BAD(xrt_array_backing_inline_create(destination.frame, 0, ops, rows, 2, 3));
    rows[1] = (MapJsonScalar){.tag=XR_XIR_JSON_BOOL_ARM, .payload.boolean=2};
    BAD(xrt_array_backing_inline_create(destination.frame, 0, ops, rows, 2, 3));
    rows[1].payload.boolean = 1;
    xrt_billing_owner_fail_after(destination.billing, 0);
    CHECK(xrt_array_backing_inline_create(destination.frame, 0, ops, rows, 2, 3) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(destination.billing, SIZE_MAX);
    CHECK(xr_signed_rc_read(&text->references) == 1 && borrow(&destination, 0) == prior);
    same_bill(destination.billing, before);

    JsonArrayAllocation watch = {source.root, destination.root, 0};
    destination.audit.observer = &watch;
    destination.audit.observe = json_array_allocation;
    OK(xrt_array_backing_inline_create(destination.frame, 0, ops, rows, 2, 3));
    destination.audit.observe = NULL;
    CHECK(watch.callbacks == 1 && xr_signed_rc_read(&text->references) == 1);
    const XrtArrayBacking *array = (const XrtArrayBacking *)borrow(&destination, 0);
    const void *row = NULL;
    OK(xrt_array_backing_inline_at(array, element, 0, &row));
    const MapJsonScalar *value = row;
    CHECK(value->tag == XR_XIR_JSON_STRING_ARM && value->payload.string == text &&
        !memcmp(((const XrtStringBacking *)text)->bytes, "snow", 4));
    row = NULL;
    OK(xrt_array_backing_inline_at(array, element, 1, &row));
    value = row;
    CHECK(value->tag == XR_XIR_JSON_BOOL_ARM && value->payload.boolean == 1);
    OK(xrt_managed_publish(destination.billing, (XrtManagedHeader *)&array->managed));

    fixture_retire(&source);
    CHECK(!atomic_load(&source.audit.finalized));
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(element);
    fixture_done(&destination);
    CHECK(atomic_load(&source.audit.finalized) == 1);
}

static void json_array_set_keeps_snapshot_on_failure(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtValuePlan *element = json_scalar_plan(fixture.billing, true, true);
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(fixture.billing, element, &ops));
    XrtManagedHeader *before = &map_key(&fixture, 2, "before", 6)->managed;
    XrtManagedHeader *after = &map_key(&fixture, 3, "after", 5)->managed;
    MapJsonScalar original = {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=before};
    MapJsonScalar updated = {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=after};
    OK(xrt_array_backing_inline_create(fixture.frame, 0, ops, &original, 1, 1));
    XrtManagedHeader *snapshot = borrow(&fixture, 0);
    CHECK(xrt_managed_retain(snapshot));
    XrtPlace place = {.frame=fixture.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    XrtJsonArrayInputs input = {0};
    OK(xrt_array_json_inputs_pin(&updated, 1, &input));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(xrt_array_backing_json_edit_pinned(place, 1, ops, &input, true, -1) == XRT_MANAGED_BOUNDS);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_array_backing_json_edit_pinned(place, 1, ops, &input, true, 0) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 0) == snapshot && xr_signed_rc_read(&after->references) == 2);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);

    OK(xrt_array_backing_json_edit_pinned(place, 1, ops, &input, true, 0));
    XrtManagedHeader *current = borrow(&fixture, 0);
    const void *row = NULL;
    CHECK(current != snapshot);
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)snapshot, element, 0, &row));
    CHECK(((const MapJsonScalar *)row)->payload.string == before);
    row = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)current, element, 0, &row));
    CHECK(((const MapJsonScalar *)row)->payload.string == after);
    xrt_array_json_inputs_drop(&input);
    xrt_managed_drop(snapshot);

    const MapJsonScalar null = {.tag=XR_XIR_JSON_NULL_ARM};
    OK(xrt_array_json_inputs_pin(&null, 1, &input));
    OK(xrt_array_backing_json_edit_pinned(place, 1, ops, &input, true, 0));
    CHECK(borrow(&fixture, 0) == current && xr_signed_rc_read(&after->references) == 1);
    xrt_array_json_inputs_drop(&input);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(element);
    fixture_done(&fixture);
}

typedef struct MapJsonRecord {
    XrtManagedHeader *first;
    XrtManagedHeader *second;
} MapJsonRecord;

static void json_map_record_owners(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtValuePlan *scalar = json_map_scalar_plan(fixture.billing, true);
    XrtValuePlan *foreign = json_map_scalar_plan(fixture.billing, true);
    XrtManagedOps *maps = NULL, *foreign_maps = NULL;
    OK(xrt_map_json_value_ops(fixture.billing, scalar, &maps));
    OK(xrt_map_json_value_ops(fixture.billing, foreign, &foreign_maps));
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(xrt_map_json_literal_create(fixture.frame, 0, maps, &empty, NULL, &duplicate));
    OK(xrt_map_json_literal_create(fixture.frame, 1, maps, &empty, NULL, &duplicate));
    OK(xrt_map_json_literal_create(fixture.frame, 2, foreign_maps, &empty, NULL, &duplicate));
    OK(xrt_map_backing_create(fixture.frame, 3, &fixture.types, NULL, NULL, 0));

    const size_t leaf = 0;
    const XrtValuePlanSpec map = {.kind=XRT_VALUE_MAP_STRING_JSON_SCALAR,
        .size=sizeof(XrtManagedHeader *), .alignment=_Alignof(XrtManagedHeader *),
        .owned_offsets=&leaf, .owned_count=1, .element=scalar};
    XrtValuePlan *map_plan = NULL, *record_plan = NULL;
    OK(xrt_value_plan_new(fixture.billing, &map, &map_plan));
    const size_t offsets[] = {offsetof(MapJsonRecord, first), offsetof(MapJsonRecord, second)};
    const XrtValueSlotSpec fields[] = {
        {map_plan, offsets[0], "first", 5, 0}, {map_plan, offsets[1], "second", 6, 0}
    };
    const XrtValuePlanSpec record = {.kind=XRT_VALUE_RECORD, .size=sizeof(MapJsonRecord),
        .alignment=_Alignof(MapJsonRecord), .owned_offsets=offsets, .owned_count=2,
        .fields=fields, .field_count=2};
    OK(xrt_value_plan_new(fixture.billing, &record, &record_plan));
    const MapJsonRecord input = {borrow(&fixture, 0), borrow(&fixture, 1)};
    MapJsonRecord copied = {0};
    const int32_t first_refs = atomic_load(&input.first->references);
    const int32_t second_refs = atomic_load(&input.second->references);
    BAD(xrt_value_copy_empty(record_plan, &(MapJsonRecord){input.first, borrow(&fixture, 2)}, &copied));
    BAD(xrt_value_copy_empty(record_plan, &(MapJsonRecord){input.first, borrow(&fixture, 3)}, &copied));
    BAD(xrt_value_copy_empty(record_plan, &(MapJsonRecord){input.first, NULL}, &copied));
    CHECK(atomic_load(&input.first->references) == first_refs && !copied.first && !copied.second);

    atomic_store(&input.second->references, INT32_MAX);
    CHECK(xrt_value_copy_empty(record_plan, &input, &copied) == XRT_MANAGED_REFCOUNT);
    CHECK(atomic_load(&input.first->references) == first_refs && !copied.first && !copied.second);
    atomic_store(&input.second->references, second_refs);
    OK(xrt_value_copy_empty(record_plan, &input, &copied));
    xrt_managed_ops_drop(maps);
    xrt_managed_ops_drop(foreign_maps);
    xrt_value_plan_drop(foreign);
    xrt_value_plan_drop(scalar);
    xrt_value_plan_drop(map_plan);
    fixture_retire(&fixture);
    CHECK(xrt_map_json_value_matches(copied.first, scalar) && xrt_map_json_value_matches(copied.second, scalar));
    xrt_value_drop(record_plan, &copied);
    xrt_value_plan_drop(record_plan);
    CHECK(atomic_load(&fixture.audit.finalized) == 1 && !atomic_load(&fixture.audit.bytes));
}

static void corrupt_json_box_input(void *context, void *memory, bool allocating) {
    (void)memory;
    if (allocating) {
        MapJsonScalar *input = context;
        input->tag = XR_XIR_JSON_F64_ARM + 1;
    }
}

typedef struct JsonProjectionFailure {
    XrtManagedRoot *root;
    const MapJsonScalar *first;
    unsigned calls;
} JsonProjectionFailure;

static XrtManagedStatus fail_json_projection(void *context, const void **row) {
    JsonProjectionFailure *failure = context;
    BAD(xrt_managed_root_drain(failure->root));
    if (++failure->calls != 1) return XRT_MANAGED_OOM;
    *row = failure->first;
    return XRT_MANAGED_OK;
}

static void json_map_literals_and_lifetimes(void) {
    Fixture source, destination;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&destination, SIZE_MAX);
    XrtValuePlan *plan = json_map_scalar_plan(source.billing, true);
    XrtValuePlan *other = json_map_scalar_plan(source.billing, true);
    XrtValuePlan *unmarked = json_map_scalar_plan(source.billing, false);

    XrtManagedOps *boxes = NULL, *other_boxes = NULL, *maps = NULL;
    BAD(xrt_map_json_box_bind(source.billing, unmarked, &boxes));
    BAD(xrt_map_json_value_ops(destination.billing, unmarked, &maps));
    xrt_value_plan_drop(unmarked);
    OK(xrt_map_json_box_bind(source.billing, plan, &boxes));
    OK(xrt_map_json_box_bind(source.billing, other, &other_boxes));
    XrtBillingStats before_ops = xrt_billing_owner_stats(destination.billing);
    for (size_t allowed = 0; allowed < 2; ++allowed) {
        xrt_billing_owner_fail_after(destination.billing, allowed);
        CHECK(xrt_map_json_value_ops(destination.billing, plan, &maps) == XRT_MANAGED_OOM && !maps);
        same_bill(destination.billing, before_ops);
    }
    xrt_billing_owner_fail_after(destination.billing, SIZE_MAX);
    OK(xrt_map_json_value_ops(destination.billing, plan, &maps));

    XrtStringBacking *port = map_key(&source, 0, "port", 4);
    XrtStringBacking *same_port = map_key(&source, 1, "port", 4);
    XrtStringBacking *limit = map_key(&source, 2, "limit", 5);
    XrtStringBacking *ratio = map_key(&source, 3, "ratio", 5);
    XrtStringBacking *ready = map_key(&source, 4, "ready", 5);
    XrtStringBacking *missing = map_key(&source, 5, "missing", 7);
    const MapJsonScalar integer = {.tag=XR_XIR_JSON_I64_ARM, .payload.integer=INT64_MIN};
    const MapJsonScalar null = {.tag=XR_XIR_JSON_NULL_ARM};
    const MapJsonScalar decimal = {.tag=XR_XIR_JSON_F64_ARM, .payload.decimal=-0.0};
    const MapJsonScalar boolean = {.tag=XR_XIR_JSON_BOOL_ARM, .payload.boolean=1};
    const MapJsonScalar invalid_tag = {.tag=XR_XIR_JSON_F64_ARM + 1};
    const MapJsonScalar invalid_bool = {.tag=XR_XIR_JSON_BOOL_ARM, .payload.boolean=2};

    XrtBillingStats before_boxes = xrt_billing_owner_stats(source.billing);
    BAD(xrt_map_json_box_create(source.frame, 6, boxes, &invalid_tag));
    BAD(xrt_map_json_box_create(source.frame, 6, boxes, &invalid_bool));
    BAD(xrt_map_json_box_create(source.frame, 6, maps, &integer));
    xrt_billing_owner_fail_after(source.billing, 0);
    CHECK(xrt_map_json_box_create(source.frame, 6, boxes, &integer) == XRT_MANAGED_OOM);
    same_bill(source.billing, before_boxes);
    xrt_billing_owner_fail_after(source.billing, SIZE_MAX);

    MapJsonScalar observed = integer;
    source.audit.observer = &observed;
    source.audit.observe = corrupt_json_box_input;
    OK(xrt_map_json_box_create(source.frame, 6, boxes, &observed));
    source.audit.observe = NULL;
    CHECK(observed.tag == XR_XIR_JSON_F64_ARM + 1);
    OK(xrt_map_json_box_create(source.frame, 7, boxes, &null));
    OK(xrt_map_json_box_create(source.frame, 8, boxes, &decimal));
    OK(xrt_map_json_box_create(source.frame, 9, boxes, &boolean));
    OK(xrt_map_json_box_create(source.frame, 10, other_boxes, &integer));
    XrtManagedHeader *integer_box = borrow(&source, 6);
    XrtManagedHeader *null_box = borrow(&source, 7);
    CHECK(!xrt_array_backing_inline_matches(integer_box, plan));
    BAD(xrt_array_backing_inline_create(source.frame, 11, boxes, NULL, 0, 0));
    BAD(xrt_array_backing_inline_create(source.frame, 11, maps, NULL, 0, 0));
    const XrtMapLiteralOrigin origins[] = {{0,1,1}, {0,1,7}, {0,1,13}, {0,1,18}};
    const XrtMapLiteral literal = {.items=origins, .count=4};
    const XrtMapLiteral raw_literal = {.items=origins,.count=2};
    XrtMapJsonValueInput raw[] = {{.source.key=port}, {.source.key=limit}};
    memcpy(raw[0].value,&integer,sizeof(raw[0].value));
    memcpy(raw[1].value,&null,sizeof(raw[1].value));
    XrtMapLiteralDuplicate raw_duplicate = {93,95};
    XrtBoundJsonMap raw_binding = {plan,maps,other_boxes};
    BAD(xrt_map_json_literal_values_retain(&raw_literal,raw,&raw_binding));
    BAD(xrt_map_json_literal_values_create(destination.frame,2,&raw_binding,&raw_literal,raw,&raw_duplicate));
    raw_binding = (XrtBoundJsonMap){NULL,destination.types.map,boxes};
    BAD(xrt_map_json_literal_values_create(destination.frame,2,&raw_binding,&raw_literal,raw,&raw_duplicate));

    /* Use one billing provider so the failure counter covers the pending
     * Map and each box, then compare both providers after rollback. */
    XrtManagedOps *destination_boxes = NULL;
    OK(xrt_map_json_box_bind(destination.billing,plan,&destination_boxes));
    raw_binding = (XrtBoundJsonMap){plan,maps,destination_boxes};
    XrtBillingStats raw_baseline = xrt_billing_owner_stats(destination.billing);
    XrtBillingStats source_baseline = xrt_billing_owner_stats(source.billing);
    for (size_t allowed = 0; allowed < 3; ++allowed) {
        xrt_billing_owner_fail_after(destination.billing,allowed);
        CHECK(xrt_map_json_literal_values_create(destination.frame,2,&raw_binding,&raw_literal,raw,&raw_duplicate) ==
            XRT_MANAGED_OOM);
        same_bill(destination.billing,raw_baseline);
        same_bill(source.billing,source_baseline);
    }
    xrt_billing_owner_fail_after(destination.billing,SIZE_MAX);
    CHECK(raw_duplicate.first == 93 && raw_duplicate.second == 95);
    OK(xrt_map_json_literal_values_create(destination.frame,2,&raw_binding,&raw_literal,raw,&raw_duplicate));
    MapJsonScalar raw_value = {0};
    bool raw_found = false;
    const XrtMapBacking *raw_map = (const XrtMapBacking *)borrow(&destination,2);
    OK(xrt_map_json_get(raw_map,plan,port,&raw_value,&raw_found));
    CHECK(raw_found && raw_value.tag == XR_XIR_JSON_I64_ARM && raw_value.payload.integer == INT64_MIN);
    OK(xrt_map_json_get(raw_map,plan,limit,&raw_value,&raw_found));
    CHECK(raw_found && raw_value.tag == XR_XIR_JSON_NULL_ARM);
    OK(xrt_managed_slot_drop(destination.frame,2));
    same_bill(destination.billing,raw_baseline);
    same_bill(source.billing,source_baseline);
    xrt_managed_ops_drop(destination_boxes);
    XrtMapJsonLiteralInput entries[] = {
        {.source.key=port, .value=integer_box},
        {.source.key=limit, .value=null_box},
        {.source.key=ratio, .value=borrow(&source, 8)},
        {.source.key=ready, .value=borrow(&source, 9)}
    };
    XrtBillingStats before = xrt_billing_owner_stats(destination.billing);
    XrtMapLiteralDuplicate duplicate = {97, 98};
    entries[1].value = borrow(&source, 10);
    BAD(xrt_map_json_literal_create(destination.frame, 0, maps, &literal, entries, &duplicate));
    entries[1].value = &port->managed;
    BAD(xrt_map_json_literal_create(destination.frame, 0, maps, &literal, entries, &duplicate));
    entries[1].value = null_box;
    xrt_billing_owner_fail_after(destination.billing, 0);
    CHECK(xrt_map_json_literal_create(destination.frame, 0, maps, &literal, entries, &duplicate) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(destination.billing, SIZE_MAX);
    for (int32_t reserved = INT32_MAX; reserved >= INT32_MAX - 1; --reserved) {
        atomic_store(&null_box->references, reserved);
        CHECK(xrt_map_json_literal_create(destination.frame, 0, maps, &literal, entries, &duplicate) ==
            XRT_MANAGED_REFCOUNT);
        CHECK(xr_signed_rc_read(&null_box->references) == reserved);
        CHECK(xr_signed_rc_read(&limit->managed.references) == 1);
        same_bill(destination.billing, before);
    }
    atomic_store(&null_box->references, 1);
    CHECK(duplicate.first == 97 && duplicate.second == 98);
    same_bill(destination.billing, before);
    CHECK(xr_signed_rc_read(&port->managed.references) == 1);
    CHECK(xr_signed_rc_read(&integer_box->references) == 1);

    OK(xrt_map_json_literal_create(destination.frame, 0, maps, &literal, entries, &duplicate));
    const XrtMapBacking *first = (const XrtMapBacking *)borrow(&destination, 0);
    CHECK(first->length == 4 && first->rows[0].key == port);
    CHECK(xrt_map_json_value_matches(&first->managed, plan) && !xrt_map_json_value_matches(&first->managed, other));
    CHECK(!xrt_map_json_value_matches(integer_box, plan));
    CHECK(!xrt_array_backing_inline_matches(&first->managed, plan));

    const XrtMapLiteralOrigin covered[] = {{0,2,1}, {1,2,7}, {0,2,13}};
    const XrtMapLiteral spread = {.items=covered, .count=3};
    const XrtMapJsonLiteralInput updated[] = {
        {.source.key=port, .value=integer_box}, {.source.spread=first}, {.source.key=same_port, .value=null_box}
    };
    XrtBillingStats before_duplicate = xrt_billing_owner_stats(destination.billing);
    CHECK(xrt_map_json_literal_create(destination.frame, 1, maps, &spread, updated, &duplicate) == XRT_MANAGED_DUPLICATE_KEY);
    CHECK(duplicate.first == 0 && duplicate.second == 2);
    same_bill(destination.billing, before_duplicate);
    const XrtMapLiteral overwrite = {.items=covered + 1, .count=2};
    OK(xrt_map_json_literal_create(destination.frame, 1, maps, &overwrite, updated + 1, &duplicate));
    const XrtMapBacking *second = (const XrtMapBacking *)borrow(&destination, 1);
    CHECK(second->length == 4 && second->rows[0].key == port && second->rows[1].key == limit);
    int64_t wrong_value = 47;
    bool found = false;
    BAD(xrt_map_backing_get(first, port, &wrong_value, &found));
    BAD(xrt_map_string_get(destination.frame, 2, first, port, &found));
    XrtMapUpdate edit = {.operation=XRT_MAP_UPDATE_SET, .key=port, .value=77};
    bool applied = false, removed = false;
    BAD(xrt_map_backing_try_update((XrtMapBacking *)first, &edit, &applied, &removed));
    CHECK(!applied && !removed && wrong_value == 47 && !found);
    const XrtMapLiteralInput foreign_spread[] = {{.source.spread=first}};
    const XrtMapLiteral one_spread = {.items=covered + 1, .count=1};
    BAD(xrt_map_backing_literal_create(destination.frame, 2, &destination.types, &one_spread, foreign_spread, &duplicate));

    MapJsonScalar value = {0};
    BAD(xrt_map_json_get(first, other, port, &value, &found));
    CHECK(!found);
    XrtBoundInlineArray projected = {.element=plan};
    OK(xrt_array_backing_inline_bind(destination.billing,plan,&projected.ops));
    XrtManagedHeader *map_pin = (XrtManagedHeader *)&first->managed;
    CHECK(xrt_managed_retain(map_pin));
    const XrtBoundInlineArray wrong_array = {.element=other,.ops=projected.ops};
    BAD(xrt_map_json_values_held(destination.frame,4,first,&wrong_array));
    BAD(xrt_map_backing_snapshot_held(destination.frame,3,&destination.types,(const XrtMapBacking *)integer_box,true));
    XrtBillingStats before_snapshot = xrt_billing_owner_stats(destination.billing);
    JsonProjectionFailure failure = {destination.root,&integer,0};
    const XrtJsonArrayProjection failing = {projected.ops,plan,2,fail_json_projection,&failure};
    CHECK(xrt_array_backing_json_project(destination.frame,4,&failing) == XRT_MANAGED_OOM);
    CHECK(failure.calls == 2);
    same_bill(destination.billing,before_snapshot);
    xrt_billing_owner_fail_after(destination.billing,0);
    CHECK(xrt_map_json_values_held(destination.frame,4,first,&projected) == XRT_MANAGED_OOM);
    same_bill(destination.billing,before_snapshot);
    xrt_billing_owner_fail_after(destination.billing,SIZE_MAX);
    int32_t port_refs = xr_signed_rc_read(&port->managed.references);
    int32_t limit_refs = xr_signed_rc_read(&limit->managed.references);
    atomic_store(&limit->managed.references,INT32_MAX);
    CHECK(xrt_map_backing_snapshot_held(destination.frame,3,&destination.types,first,true) == XRT_MANAGED_REFCOUNT);
    CHECK(xr_signed_rc_read(&port->managed.references) == port_refs);
    atomic_store(&limit->managed.references,limit_refs);
    same_bill(destination.billing,before_snapshot);
    OK(xrt_map_backing_snapshot_held(destination.frame,3,&destination.types,first,true));
    OK(xrt_map_json_values_held(destination.frame,4,first,&projected));
    xrt_managed_ops_drop(projected.ops);
    xrt_managed_drop(map_pin);

    OK(xrt_backing_slot_copy(destination.frame, 2, &missing->managed));
    xrt_managed_ops_drop(other_boxes);
    xrt_managed_ops_drop(boxes);
    xrt_managed_ops_drop(maps);
    xrt_value_plan_drop(other);
    xrt_value_plan_drop(plan);
    fixture_retire(&source);
    CHECK(!atomic_load(&source.audit.finalized));
    OK(xrt_map_json_get(first, plan, port, &value, &found));
    CHECK(found && value.tag == XR_XIR_JSON_I64_ARM && value.payload.integer == INT64_MIN);
    OK(xrt_map_json_get(second, plan, port, &value, &found));
    CHECK(found && value.tag == XR_XIR_JSON_NULL_ARM);
    OK(xrt_map_json_get(second, plan, missing, &value, &found));
    CHECK(!found && value.tag == XR_XIR_JSON_NULL_ARM);
    OK(xrt_map_json_get(second, plan, ratio, &value, &found));
    uint64_t sign_bit = 0;
    memcpy(&sign_bit, &value.payload.decimal, sizeof(sign_bit));
    CHECK(found && value.tag == XR_XIR_JSON_F64_ARM && sign_bit == UINT64_C(0x8000000000000000));
    OK(xrt_map_json_get(second, plan, ready, &value, &found));
    CHECK(found && value.tag == XR_XIR_JSON_BOOL_ARM && value.payload.boolean == 1);
    OK(xrt_managed_slot_drop(destination.frame,0));
    OK(xrt_managed_slot_drop(destination.frame,1));
    const XrtStringBacking *snapshot_key = NULL;
    OK(xrt_array_backing_string_at((const XrtArrayBacking *)borrow(&destination,3),0,&snapshot_key));
    CHECK(snapshot_key == port);
    const void *snapshot_value = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)borrow(&destination,4),plan,0,&snapshot_value));
    memcpy(&value,snapshot_value,sizeof(value));
    CHECK(value.tag == XR_XIR_JSON_I64_ARM && value.payload.integer == INT64_MIN);
    fixture_done(&destination);
    CHECK(atomic_load(&source.audit.finalized) == 1 && !atomic_load(&source.audit.bytes));
}

typedef struct JsonMapWriteWatcher {
    XrtManagedRoot *receiver, *producer;
    unsigned callbacks;
} JsonMapWriteWatcher;

static void json_map_write_allocate(void *context, void *memory, bool allocating) {
    (void)memory;
    JsonMapWriteWatcher *watch = context;
    if (!allocating) return;
    ++watch->callbacks;
    BAD(xrt_managed_root_drain(watch->receiver));
    OK(xrt_managed_root_drain(watch->producer));
}

static XrtManagedStatus json_map_ready(void *context, XrtBoundJsonMap *output) {
    *output = *(const XrtBoundJsonMap *)context;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus json_map_write(XrtPlace place, XrtBoundJsonMap *binding, XrtMapUpdateKind operation,
    const XrtStringBacking *key, const void *scalar, bool *removed) {
    const XrtMapJsonUpdate update = {json_map_ready, binding, operation, key, scalar};
    return xrt_map_json_update_place(place, place.frame, 1, &update, removed);
}

typedef struct JsonMapColdWrite {
    Fixture *receiver, *producer;
    const XrtBoundJsonMap *ready;
    MapJsonScalar *scalar;
    XrtManagedOps *boxes;
    unsigned calls;
} JsonMapColdWrite;

static XrtManagedStatus json_map_cold(void *context, XrtBoundJsonMap *output) {
    JsonMapColdWrite *cold = context;
    ++cold->calls;
    BAD(xrt_managed_root_drain(cold->receiver->root));
    if (cold->producer) OK(xrt_managed_root_drain(cold->producer->root));
    cold->scalar->tag = XR_XIR_JSON_BOOL_ARM;
    cold->scalar->payload.boolean = 0;
    XrtManagedStatus status = xrt_map_json_box_bind(cold->receiver->billing, cold->ready->element, &cold->boxes);
    if (status == XRT_MANAGED_OK)
        *output = (XrtBoundJsonMap){cold->ready->element, cold->ready->ops, cold->boxes};
    return status;
}

static void json_map_cold_write(void) {
    Fixture receiver, producer;
    fixture_init(&receiver, SIZE_MAX);
    fixture_init(&producer, SIZE_MAX);
    XrtValuePlan *plan = json_map_scalar_plan(receiver.billing, true);
    XrtBoundJsonMap ready = {.element=plan};
    OK(xrt_map_json_value_ops(receiver.billing, plan, &ready.ops));
    OK(xrt_map_json_box_bind(receiver.billing, plan, &ready.boxes));
    XrtMapLiteralDuplicate duplicate = {0};
    OK(xrt_map_json_literal_values_create(receiver.frame, 0, &ready, &(const XrtMapLiteral){0}, NULL, &duplicate));
    XrtPlace place = {.frame=receiver.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    XrtManagedHeader *original = borrow(&receiver, 0);
    MapJsonScalar scalar = {.tag=XR_XIR_JSON_I64_ARM,.payload.integer=INT64_MIN};
    const XrtStringBacking *key = map_key(&producer, 0, "cold", 4);
    JsonMapColdWrite cold = {.receiver=&receiver,.ready=&ready,.scalar=&scalar};
    const XrtMapJsonUpdate update = {json_map_cold, &cold, XRT_MAP_UPDATE_SET, key, &scalar};
    const XrtBillingStats baseline = xrt_billing_owner_stats(receiver.billing);
    bool removed = true;
    xrt_billing_owner_fail_after(receiver.billing, 0);
    CHECK(xrt_map_json_update_place(place, receiver.frame, 1, &update, &removed) == XRT_MANAGED_OOM);
    CHECK(cold.calls == 1 && !cold.boxes && removed && borrow(&receiver, 0) == original);
    CHECK(xr_signed_rc_read(&key->managed.references) == 1);
    same_bill(receiver.billing, baseline);
    xrt_billing_owner_fail_after(receiver.billing, SIZE_MAX);

    cold.producer = &producer;
    scalar = (MapJsonScalar){.tag=XR_XIR_JSON_I64_ARM,.payload.integer=INT64_MIN};
    OK(xrt_map_json_update_place(place, receiver.frame, 1, &update, &removed));
    CHECK(cold.calls == 2 && !removed && scalar.tag == XR_XIR_JSON_BOOL_ARM);
    fixture_retire(&producer);
    CHECK(!atomic_load(&producer.audit.finalized));
    const XrtMapBacking *map = (const XrtMapBacking *)borrow(&receiver, 0);
    MapJsonScalar value = {0};
    bool found = false;
    OK(xrt_map_json_get(map, plan, key, &value, &found));
    CHECK(found && value.tag == XR_XIR_JSON_I64_ARM && value.payload.integer == INT64_MIN);

    xrt_managed_ops_drop(cold.boxes);
    xrt_managed_ops_drop(ready.boxes);
    xrt_managed_ops_drop(ready.ops);
    xrt_value_plan_drop(plan);
    fixture_done(&receiver);
    CHECK(atomic_load(&producer.audit.finalized) == 1 && !atomic_load(&producer.audit.bytes));
}

static void json_map_binding_writes(void) {
    Fixture fixture;
    fixture_init(&fixture,SIZE_MAX);
    XrtValuePlan *plan = json_map_scalar_plan(fixture.billing,true);
    XrtBoundJsonMap binding = {.element=plan};
    OK(xrt_map_json_value_ops(fixture.billing,plan,&binding.ops));
    OK(xrt_map_json_box_bind(fixture.billing,plan,&binding.boxes));

    const XrtStringBacking *key = map_key(&fixture,3,"key",3);
    const XrtStringBacking *same = map_key(&fixture,4,"key",3);
    const XrtStringBacking *other = map_key(&fixture,5,"other",5);
    const MapJsonScalar number = {.tag=XR_XIR_JSON_I64_ARM,.payload.integer=42};
    const MapJsonScalar null = {.tag=XR_XIR_JSON_NULL_ARM};
    const XrtMapLiteral empty = {0};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(xrt_map_json_literal_values_create(fixture.frame,0,&binding,&empty,NULL,&duplicate));
    XrtPlace place = {.frame=fixture.frame,.slot=0,.nulls=XRT_PLACE_NONNULL};
    bool removed = true;
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,key,&number,&removed));
    CHECK(!removed);
    XrtManagedHeader *original = borrow(&fixture,0);
    OK(xrt_backing_slot_copy(fixture.frame,2,original));

    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    for (size_t failure = 0; failure < 2; ++failure) {
        xrt_billing_owner_fail_after(fixture.billing,failure);
        removed = true;
        CHECK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,same,&null,&removed)
            == XRT_MANAGED_OOM);
        CHECK(removed && borrow(&fixture,0) == original && borrow(&fixture,2) == original);
        same_bill(fixture.billing,before);
    }
    xrt_billing_owner_fail_after(fixture.billing,SIZE_MAX);
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,same,&null,&removed));
    const XrtMapBacking *changed = (const XrtMapBacking *)borrow(&fixture,0);
    CHECK(!removed && &changed->managed != original && changed->rows[0].key == key);
    MapJsonScalar value = {0};
    bool found = false;
    OK(xrt_map_json_get((const XrtMapBacking *)original,plan,key,&value,&found));
    CHECK(found && value.tag == XR_XIR_JSON_I64_ARM && value.payload.integer == 42);
    OK(xrt_map_json_get(changed,plan,same,&value,&found));
    CHECK(found && value.tag == XR_XIR_JSON_NULL_ARM);
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,other,&number,&removed));
    CHECK(changed->length == 2);

    OK(xrt_backing_slot_copy(fixture.frame,6,&changed->managed));
    XrtManagedHeader *saturated = changed->rows[1].value_owner;
    int32_t actual_refs = xr_signed_rc_read(&saturated->references);
    atomic_store(&saturated->references,INT32_MAX);
    before = xrt_billing_owner_stats(fixture.billing);
    removed = true;
    CHECK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,same,&number,&removed)
        == XRT_MANAGED_REFCOUNT);
    CHECK(removed && borrow(&fixture,0) == &changed->managed && borrow(&fixture,6) == &changed->managed);
    same_bill(fixture.billing,before);
    atomic_store(&saturated->references,actual_refs);
    OK(xrt_managed_slot_drop(fixture.frame,6));

    xrt_billing_owner_fail_after(fixture.billing,0);
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_REMOVE,key,NULL,&removed));
    CHECK(removed && changed->length == 1 && changed->rows[0].key == other);
    OK(xrt_map_json_get(changed,plan,other,&value,&found));
    CHECK(found && value.tag == XR_XIR_JSON_I64_ARM && value.payload.integer == 42);
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_REMOVE,key,NULL,&removed));
    CHECK(!removed);
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_CLEAR,NULL,NULL,&removed));
    CHECK(!removed && !changed->length);
    CHECK(((const XrtMapBacking *)borrow(&fixture,2))->length == 1);
    xrt_billing_owner_fail_after(fixture.billing,SIZE_MAX);

    Fixture producer;
    fixture_init(&producer,SIZE_MAX);
    const XrtStringBacking *foreign = map_key(&producer,0,"foreign",7);
    JsonMapWriteWatcher watch = {fixture.root,producer.root,0};
    fixture.audit.observe = json_map_write_allocate;
    fixture.audit.observer = &watch;
    OK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,foreign,&number,&removed));
    fixture.audit.observe = NULL;
    CHECK(watch.callbacks == 1);
    fixture_retire(&producer);
    CHECK(!atomic_load(&producer.audit.finalized));
    changed = (const XrtMapBacking *)borrow(&fixture,0);
    OK(xrt_map_json_get(changed,plan,foreign,&value,&found));
    CHECK(found && value.payload.integer == 42);

    size_t compact_capacity = changed->capacity;
    for (uint8_t n = 0; n < 4; ++n) {
        char text[] = {(char)('a' + n),0};
        const XrtStringBacking *additional = map_key(&fixture,7 + n,text,1);
        OK(json_map_write(place,&binding,XRT_MAP_UPDATE_SET,additional,&null,&removed));
    }
    changed = (const XrtMapBacking *)borrow(&fixture,0);
    CHECK(changed->length == 5 && changed->capacity > compact_capacity && changed->rows[0].key == foreign);
    for (uint8_t n = 0; n < 4; ++n)
        CHECK(changed->rows[n + 1].key->bytes[0] == ('a' + n));

    xrt_managed_ops_drop(binding.boxes);
    xrt_managed_ops_drop(binding.ops);
    xrt_value_plan_drop(plan);
    fixture_done(&fixture);
    CHECK(atomic_load(&producer.audit.finalized)==1 && !atomic_load(&producer.audit.bytes));
}
