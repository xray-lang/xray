/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Arrays of JSON values keep the owners of their rows across a failed edit
 * and after the Root that made them is gone.
 */
typedef struct JsonScalar {
    uint8_t tag;
    union { uint8_t boolean; int64_t integer; double decimal; XrtManagedHeader *string; } payload;
} JsonScalar;

static XrtValuePlan *json_scalar_plan(XrtBillingOwner *billing, bool json, bool string_arm) {
    XrtValuePlan *boolean = inline_array_leaf(billing, XRT_VALUE_BOOL, 1, 1, false);
    XrtValuePlan *integer = inline_array_leaf(billing, XRT_VALUE_I64, sizeof(int64_t), _Alignof(int64_t), false);
    XrtValuePlan *decimal = inline_array_leaf(billing, XRT_VALUE_F64, sizeof(double), _Alignof(double), false);
    XrtValuePlan *string = string_arm ? inline_array_leaf(billing, XRT_VALUE_STRING,
        sizeof(XrtManagedHeader *), _Alignof(XrtManagedHeader *), true) : NULL;
    const size_t offset = offsetof(JsonScalar, payload);
    const XrtValueSlotSpec fields[] = {
        {.type=boolean, .offset=offset}, {.type=integer, .offset=offset},
        {.type=decimal, .offset=offset}, {.type=string, .offset=offset}
    };
    const XrtValueSumVariantSpec variants[] = {{0, 0}, {0, 1}, {1, 1}, {2, 1}, {3, 1}};
    const XrtValuePlanSpec shape = {
        .kind=XRT_VALUE_SUM, .size=sizeof(JsonScalar), .alignment=_Alignof(JsonScalar),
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
        OK(xrt_managed_frame_unwind(watch->source, NULL));
    }
}

static void json_array_string_inputs_stay_live(void) {
    Fixture source, destination;
    fixture_init(&source, SIZE_MAX);
    fixture_init(&destination, SIZE_MAX);
    XrtValuePlan *element = json_scalar_plan(destination.billing, true, true);
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(destination.billing, element, &ops));
    OK(SLOT_INTO(destination.frame, 0, xrt_array_backing_inline_create(ops, NULL, 0, 0, &slot_out)));
    XrtManagedHeader *prior = borrow(&destination, 0);
    XrtManagedHeader *text = &map_key(&source, 0, "snow", 4)->managed;
    JsonScalar rows[] = {
        {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=text},
        {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=prior}
    };
    XrtBillingStats before = xrt_billing_owner_stats(destination.billing);
    rows[1] = (JsonScalar){.tag=XR_XIR_JSON_BOOL_ARM, .payload.boolean=1};
    xrt_billing_owner_fail_after(destination.billing, 0);
    CHECK(SLOT_INTO(destination.frame, 0, xrt_array_backing_inline_create(ops, rows, 2, 3, &slot_out)) == XRT_MANAGED_OOM);
    xrt_billing_owner_fail_after(destination.billing, SIZE_MAX);
    CHECK(xr_signed_rc_read(&text->references) == 1 && borrow(&destination, 0) == prior);
    same_bill(destination.billing, before);

    JsonArrayAllocation watch = {source.root, destination.root, 0};
    destination.audit.observer = &watch;
    destination.audit.observe = json_array_allocation;
    OK(SLOT_INTO(destination.frame, 0, xrt_array_backing_inline_create(ops, rows, 2, 3, &slot_out)));
    destination.audit.observe = NULL;
    CHECK(watch.callbacks == 1 && xr_signed_rc_read(&text->references) == 1);
    const XrtArrayBacking *array = (const XrtArrayBacking *)borrow(&destination, 0);
    const void *row = NULL;
    OK(xrt_array_backing_inline_at(array, element, 0, &row));
    const JsonScalar *value = row;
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
    JsonScalar original = {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=before};
    JsonScalar updated = {.tag=XR_XIR_JSON_STRING_ARM, .payload.string=after};
    OK(SLOT_INTO(fixture.frame, 0, xrt_array_backing_inline_create(ops, &original, 1, 1, &slot_out)));
    XrtManagedHeader *snapshot = borrow(&fixture, 0);
    CHECK(xrt_managed_retain(snapshot));
    XrtPlace place = {.frame=fixture.frame, .slot=0, .nulls=XRT_PLACE_NONNULL};
    XrtJsonArrayInputs input = {0};
    OK(xrt_array_json_inputs_pin(&updated, 1, &input));
    XrtBillingStats baseline = xrt_billing_owner_stats(fixture.billing);
    CHECK(xrt_array_backing_json_edit_pinned(place, ops, &input, true, -1) == XRT_MANAGED_BOUNDS);
    xrt_billing_owner_fail_after(fixture.billing, 0);
    CHECK(xrt_array_backing_json_edit_pinned(place, ops, &input, true, 0) == XRT_MANAGED_OOM);
    CHECK(borrow(&fixture, 0) == snapshot && xr_signed_rc_read(&after->references) == 2);
    same_bill(fixture.billing, baseline);
    xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);

    OK(xrt_array_backing_json_edit_pinned(place, ops, &input, true, 0));
    XrtManagedHeader *current = borrow(&fixture, 0);
    const void *row = NULL;
    CHECK(current != snapshot);
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)snapshot, element, 0, &row));
    CHECK(((const JsonScalar *)row)->payload.string == before);
    row = NULL;
    OK(xrt_array_backing_inline_at((const XrtArrayBacking *)current, element, 0, &row));
    CHECK(((const JsonScalar *)row)->payload.string == after);
    xrt_array_json_inputs_drop(&input);
    xrt_managed_drop(snapshot);

    const JsonScalar null = {.tag=XR_XIR_JSON_NULL_ARM};
    OK(xrt_array_json_inputs_pin(&null, 1, &input));
    OK(xrt_array_backing_json_edit_pinned(place, ops, &input, true, 0));
    CHECK(borrow(&fixture, 0) == current && xr_signed_rc_read(&after->references) == 1);
    xrt_array_json_inputs_drop(&input);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(element);
    fixture_done(&fixture);
}
