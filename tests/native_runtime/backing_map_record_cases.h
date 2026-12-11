/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Ordered record maps own their exact value plans and String fields.
 */
typedef struct MapRecordRow {
    XrtManagedHeader *label;
    int64_t score;
} MapRecordRow;

static XrtValuePlan *map_record_row_plan(XrtBillingOwner *billing, const char *field) {
    XrtValuePlan *text = inline_array_leaf(billing, XRT_VALUE_STRING, sizeof(XrtManagedHeader *),
        _Alignof(XrtManagedHeader *), true);
    XrtValuePlan *number = inline_array_leaf(billing, XRT_VALUE_I64, sizeof(int64_t), _Alignof(int64_t), false);
    static const size_t owned = offsetof(MapRecordRow, label);
    const XrtValueSlotSpec fields[] = {
        {.type=text, .offset=owned, .name=field, .name_length=strlen(field)},
        {.type=number, .offset=offsetof(MapRecordRow, score), .name="score", .name_length=5}
    };
    const XrtValuePlanSpec shape = {.kind=XRT_VALUE_RECORD, .size=sizeof(MapRecordRow),
        .alignment=_Alignof(MapRecordRow), .owned_offsets=&owned, .owned_count=1,
        .fields=fields, .field_count=2};
    XrtValuePlan *plan = NULL;
    OK(xrt_value_plan_new(billing, &shape, &plan));
    xrt_value_plan_drop(text);
    xrt_value_plan_drop(number);
    return plan;
}

static void record_map_read(const XrtMapBacking *map, const XrtValuePlan *plan,
    const XrtStringBacking *key, const char *label, int64_t score) {
    MapRecordRow row = {0};
    bool found = false;
    OK(xrt_map_record_get(map, plan, key, &row, &found));
    CHECK(found && row.score == score && row.label);
    const XrtStringBacking *text = (const XrtStringBacking *)row.label;
    CHECK(text->length == strlen(label) && !memcmp(text->bytes, label, text->length));
    xrt_value_drop(plan, &row);
}

static void record_map_order_and_replacement(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtValuePlan *plan = map_record_row_plan(fixture.billing, "label");
    XrtValuePlan *sibling = map_record_row_plan(fixture.billing, "other");
    XrtManagedOps *map_ops = NULL, *boxes = NULL, *sibling_boxes = NULL;
    OK(xrt_map_record_value_ops(fixture.billing, plan, &map_ops));
    OK(xrt_map_record_box_bind(fixture.billing, plan, &boxes));
    OK(xrt_map_record_box_bind(fixture.billing, sibling, &sibling_boxes));
    XrtStringBacking *first = map_key(&fixture, 0, "z", 1);
    XrtStringBacking *second = map_key(&fixture, 1, "a", 1);
    XrtStringBacking *third = map_key(&fixture, 2, "m", 1);
    XrtStringBacking *old = map_key(&fixture, 3, "old", 3);
    XrtStringBacking *next = map_key(&fixture, 4, "next", 4);
    MapRecordRow row = {&old->managed, 9007199254740993LL}, scratch = {0};
    OK(SLOT_INTO(fixture.frame, 5, xrt_map_record_box_create(boxes, &row, &scratch, &slot_out)));
    CHECK(!scratch.label && !scratch.score);
    row = (MapRecordRow){&next->managed, -7};
    OK(SLOT_INTO(fixture.frame, 6, xrt_map_record_box_create(boxes, &row, &scratch, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 7, xrt_map_record_box_create(sibling_boxes, &row, &scratch, &slot_out)));
    XrtMapRecordInput entries[] = {{first, borrow(&fixture, 5)}, {second, borrow(&fixture, 6)}};
    OK(SLOT_INTO(fixture.frame, 8, xrt_map_record_create(map_ops, entries, 2, &slot_out)));
    const XrtMapBacking *snapshot = (const XrtMapBacking *)borrow(&fixture, 8);
    CHECK(xrt_map_record_value_plan(&snapshot->managed) == plan);
    CHECK(!xrt_map_string_value_matches(&snapshot->managed) && !xrt_map_json_value_plan(&snapshot->managed));
    bool found = true;
    OK(xrt_map_record_get(snapshot, plan, third, &scratch, &found));
    CHECK(!found && !scratch.label);
    BAD(xrt_map_record_get(snapshot, sibling, first, &scratch, &found));
    CHECK(!found && !scratch.label);
    const XrtMapRecordInput wrong = {second, borrow(&fixture, 7)};
    BAD(SLOT_INTO(fixture.frame, 8, xrt_map_record_create(map_ops, &wrong, 1, &slot_out)));
    CHECK(borrow(&fixture, 8) == &snapshot->managed);
    OK(xrt_backing_slot_copy(fixture.frame, 9, (XrtManagedHeader *)&snapshot->managed));
    const XrtPlace place = {.frame=fixture.frame, .slot=8, .nulls=XRT_PLACE_NONNULL};
    const XrtMapRecordInput edit = {first, entries[1].box};
    const XrtMapRecordInput append = {third, entries[0].box};
    XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);
    int32_t first_refs = xr_signed_rc_read(&entries[0].box->references);
    int32_t second_refs = xr_signed_rc_read(&entries[1].box->references);
    atomic_store(&entries[1].box->references, INT32_MAX);
    CHECK(xrt_map_record_set_place(place, map_ops, &append) == XRT_MANAGED_REFCOUNT);
    atomic_store(&entries[1].box->references, second_refs);
    CHECK(xr_signed_rc_read(&entries[0].box->references) == first_refs);
    CHECK(borrow(&fixture, 8) == &snapshot->managed);
    same_bill(fixture.billing, before);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_map_record_set_place(place, map_ops, &edit) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
    same_bill(fixture.billing, before);
    CHECK(borrow(&fixture, 8) == &snapshot->managed);
    OK(xrt_map_record_set_place(place, map_ops, &edit));
    const XrtMapBacking *changed = (const XrtMapBacking *)borrow(&fixture, 8);
    CHECK(changed != snapshot);
    record_map_read(snapshot, plan, first, "old", 9007199254740993LL);
    record_map_read(changed, plan, first, "next", -7);

    OK(xrt_map_record_set_place(place, map_ops, &append));
    CHECK(borrow(&fixture, 8) == &changed->managed && changed->length == 3);
    OK(SLOT_INTO(fixture.frame, 11, xrt_map_backing_snapshot_held(&fixture.types, changed, true, &slot_out)));
    const XrtArrayBacking *keys = (const XrtArrayBacking *)borrow(&fixture, 11);
    const XrtStringBacking *key = NULL;
    const XrtStringBacking *expected[] = {first, second, third};
    for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); ++i) {
        key = NULL;
        OK(xrt_array_backing_string_at(keys, i, &key));
        CHECK(key == expected[i]);
    }

    const XrtMapLiteralOrigin origins[] = {{1, 1, 2}, {0, 1, 8}, {0, 1, 15}};
    XrtMapLiteral literal = {.items=origins, .count=3};
    const MapRecordRow previous_row = {&old->managed, 9007199254740993LL};
    const XrtMapRecordValueInput overlay[] = {
        {.source.spread=changed}, {.source.key=first, .row=&previous_row}, {.source.key=first, .row=&row}
    };
    const XrtBoundRecordMap binding = {plan, map_ops, boxes};
    XrtMapLiteralDuplicate duplicate = {0};
    CHECK(SLOT_INTO(fixture.frame, 12, xrt_map_record_literal_values_create(&binding, &literal,
        overlay, &duplicate, &slot_out)) == XRT_MANAGED_DUPLICATE_KEY);
    CHECK(duplicate.first == 1 && duplicate.second == 2 && !borrow(&fixture, 12));
    literal.count = 2;
    OK(SLOT_INTO(fixture.frame, 12, xrt_map_record_literal_values_create(&binding, &literal, overlay, &duplicate, &slot_out)));
    const XrtMapBacking *overlaid = (const XrtMapBacking *)borrow(&fixture, 12);
    CHECK(overlaid->length == 3 && overlaid->rows[0].key == first && overlaid->rows[1].key == second);
    record_map_read(overlaid, plan, first, "old", 9007199254740993LL);
    record_map_read(changed, plan, first, "next", -7);

    xrt_managed_ops_drop(sibling_boxes);
    xrt_managed_ops_drop(boxes);
    xrt_managed_ops_drop(map_ops);
    xrt_value_plan_drop(sibling);
    xrt_value_plan_drop(plan);
    fixture_done(&fixture);
}

static void record_map_box_snapshots_before_allocator(void) {
    Fixture source, target;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&target, SIZE_MAX);
    XrtValuePlan *plan = map_record_row_plan(target.billing, "label");
    XrtManagedOps *boxes = NULL;
    OK(xrt_map_record_box_bind(target.billing, plan, &boxes));
    const MapRecordRow input = {&map_key(&source, 0, "owned", 5)->managed, 1};
    MapRecordRow scratch = {0};
    xrt_billing_owner_fail_after(target.billing, 0);
    CHECK(SLOT_INTO(target.frame, 0, xrt_map_record_box_create(boxes, &input, &scratch, &slot_out)) == XRT_MANAGED_OOM);
    CHECK(!scratch.label && xr_signed_rc_read(&input.label->references) == 1);
    xrt_billing_owner_fail_after(target.billing, SIZE_MAX);
    JsonArrayAllocation watch = {source.root, target.root, 0};
    target.audit.observer = &watch;
    target.audit.observe = json_array_allocation;
    OK(SLOT_INTO(target.frame, 0, xrt_map_record_box_create(boxes, &input, &scratch, &slot_out)));
    target.audit.observe = NULL;
    CHECK(watch.callbacks == 1 && !scratch.label && xr_signed_rc_read(&input.label->references) == 1);
    xrt_managed_ops_drop(boxes);
    xrt_value_plan_drop(plan);
    fixture_retire(&source);
    CHECK(!atomic_load(&source.audit.finalized));
    fixture_done(&target);
    CHECK(atomic_load(&source.audit.finalized) == 1 && !atomic_load(&source.audit.bytes));
}

static void record_map_literal_holds_foreign_inputs(void) {
    Fixture source, target;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&target, SIZE_MAX);
    XrtValuePlan *plan = map_record_row_plan(target.billing, "label");
    XrtBoundRecordMap binding = {.element=plan};
    OK(xrt_map_record_value_ops(target.billing, plan, &binding.ops));
    OK(xrt_map_record_box_bind(target.billing, plan, &binding.boxes));
    const XrtMapLiteralOrigin origins[] = {{0, 1, 1}};
    const XrtMapLiteral literal = {.items=origins, .count=1};
    XrtStringBacking *key = map_key(&source, 0, "key", 3);
    const MapRecordRow row = {&map_key(&source, 1, "value", 5)->managed, 17};
    const XrtMapRecordValueInput entry = {.source.key=key, .row=&row};
    XrtMapLiteralDuplicate duplicate = {0};
    OK(SLOT_INTO(target.frame, 0, xrt_map_record_create(binding.ops, NULL, 0, &slot_out)));
    XrtManagedHeader *old = borrow(&target, 0);
    XrtBillingStats before = xrt_billing_owner_stats(target.billing);
    xrt_billing_owner_fail_after(target.billing, 1);
    CHECK(SLOT_INTO(target.frame, 0, xrt_map_record_literal_values_create(&binding, &literal,
        &entry, &duplicate, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(target.billing, SIZE_MAX);
    CHECK(borrow(&target, 0) == old && xr_signed_rc_read(&row.label->references) == 1);
    same_bill(target.billing, before);
    JsonArrayAllocation watch = {source.root, target.root, 0};
    target.audit.observer = &watch;
    target.audit.observe = json_array_allocation;
    OK(SLOT_INTO(target.frame, 0, xrt_map_record_literal_values_create(&binding, &literal, &entry, &duplicate, &slot_out)));
    target.audit.observe = NULL;
    CHECK(watch.callbacks == 2 && xr_signed_rc_read(&row.label->references) == 1);
    record_map_read((const XrtMapBacking *)borrow(&target, 0), plan, key, "value", 17);
    xrt_managed_ops_drop(binding.boxes);
    xrt_managed_ops_drop(binding.ops);
    xrt_value_plan_drop(plan);
    fixture_retire(&source);
    CHECK(!atomic_load(&source.audit.finalized));
    fixture_done(&target);
    CHECK(atomic_load(&source.audit.finalized) == 1 && !atomic_load(&source.audit.bytes));
}

static void record_map_raw_set_owns_values(void) {
    Fixture source, target;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&target, SIZE_MAX);
    XrtValuePlan *plan = map_record_row_plan(target.billing, "label");
    XrtBoundRecordMap binding = {.element=plan};
    OK(xrt_map_record_value_ops(target.billing, plan, &binding.ops));
    OK(xrt_map_record_box_bind(target.billing, plan, &binding.boxes));
    XrtStringBacking *key = map_key(&source, 0, "key", 3);
    const MapRecordRow first = {&map_key(&target, 0, "first", 5)->managed, 1};
    const MapRecordRow second = {&map_key(&source, 1, "next", 4)->managed, 2};
    OK(SLOT_INTO(target.frame, 1, xrt_map_record_create(binding.ops, NULL, 0, &slot_out)));
    XrtPlace place = {.frame=target.frame, .slot=1, .nulls=XRT_PLACE_NONNULL};
    OK(xrt_map_record_set_value(place, &binding, key, &first));
    XrtManagedHeader *original = borrow(&target, 1);
    OK(xrt_backing_slot_copy(target.frame, 3, original));
    XrtBillingStats before = xrt_billing_owner_stats(target.billing);
    xrt_billing_owner_fail_after(target.billing, 1);
    CHECK(xrt_map_record_set_value(place, &binding, key, &second) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(target.billing, SIZE_MAX);
    CHECK(borrow(&target, 1) == original && xr_signed_rc_read(&second.label->references) == 1);
    CHECK(!borrow(&target, 2));
    same_bill(target.billing, before);
    JsonArrayAllocation watch = {source.root, target.root, 0};
    target.audit.observer = &watch;
    target.audit.observe = json_array_allocation;
    OK(xrt_map_record_set_value(place, &binding, key, &second));
    target.audit.observe = NULL;
    CHECK(watch.callbacks == 2 && borrow(&target, 1) != original && !borrow(&target, 2));
    record_map_read((const XrtMapBacking *)borrow(&target, 1), plan, key, "next", 2);
    record_map_read((const XrtMapBacking *)borrow(&target, 3), plan, key, "first", 1);
    xrt_managed_ops_drop(binding.boxes);
    xrt_managed_ops_drop(binding.ops);
    xrt_value_plan_drop(plan);
    fixture_retire(&source);
    CHECK(!atomic_load(&source.audit.finalized));
    fixture_done(&target);
    CHECK(atomic_load(&source.audit.finalized) == 1 && !atomic_load(&source.audit.bytes));
}
