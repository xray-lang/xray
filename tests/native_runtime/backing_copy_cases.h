/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * backing_copy_cases.h - Values that get storage of their own at once
 */
#include "runtime/native/xnative_value_copy.h"

typedef struct CopyRow {
    XrtManagedHeader *label;
    int64_t number;
    XrtManagedHeader *numbers;
} CopyRow;

/* A row of a String, a number and an Array of numbers. */
static XrtValuePlan *copy_row_plan(XrtBillingOwner *billing) {
    XrtValuePlan *text = inline_array_leaf(billing, XRT_VALUE_STRING, sizeof(XrtManagedHeader *),
        _Alignof(XrtManagedHeader *), true);
    XrtValuePlan *number = inline_array_leaf(billing, XRT_VALUE_I64, sizeof(int64_t), _Alignof(int64_t), false);
    XrtValuePlan *numbers = inline_array_leaf(billing, XRT_VALUE_ARRAY_I64, sizeof(XrtManagedHeader *),
        _Alignof(XrtManagedHeader *), true);
    const size_t owners[] = {offsetof(CopyRow, label), offsetof(CopyRow, numbers)};
    const XrtValueSlotSpec fields[] = {{.type=text, .offset=owners[0]},
        {.type=number, .offset=offsetof(CopyRow, number)}, {.type=numbers, .offset=owners[1]}};
    const XrtValuePlanSpec shape = {.kind=XRT_VALUE_TUPLE, .size=sizeof(CopyRow), .alignment=_Alignof(CopyRow),
        .owned_offsets=owners, .owned_count=2, .fields=fields, .field_count=3};
    XrtValuePlan *plan = NULL;
    OK(xrt_value_plan_new(billing, &shape, &plan));
    CHECK(!xrt_value_plan_holds_storage(text) && !xrt_value_plan_holds_storage(number));
    CHECK(xrt_value_plan_holds_storage(numbers) && xrt_value_plan_holds_storage(plan));
    xrt_value_plan_drop(text);
    xrt_value_plan_drop(number);
    xrt_value_plan_drop(numbers);
    return plan;
}
static const CopyRow *copy_rows(const XrtManagedHeader *array) {
    return (const CopyRow *)((const XrtArrayBacking *)array)->elements;
}
static void copy_rows_hold(const XrtManagedHeader *array, const XrtManagedHeader *label) {
    CHECK(((const XrtArrayBacking *)array)->length == 2);
    for (size_t i = 0; i < 2; ++i) {
        const CopyRow *row = &copy_rows(array)[i];
        const XrtArrayBacking *numbers = (const XrtArrayBacking *)row->numbers;
        const int64_t *values = (const int64_t *)numbers->elements;
        CHECK(row->label == label && row->number == (int64_t)i + 7 && numbers->length == 3);
        CHECK(values[0] == 1 && values[1] == 2 && values[2] == 3);
    }
}

/* Two rows name one Array of numbers, and two holders name the Array of rows.
 * The separated value repeats all three and leaves the other holder as it was. */
static void values_get_storage_of_their_own(void) {
    Fixture fixture;
    fixture_init(&fixture, SIZE_MAX);
    XrtValuePlan *element = copy_row_plan(fixture.billing);
    XrtManagedOps *ops = NULL;
    OK(xrt_array_backing_inline_bind(fixture.billing, element, &ops));
    const int64_t numbers[] = {1, 2, 3};
    OK(SLOT_INTO(fixture.frame, 0, xrt_string_backing_create(&fixture.types, "label", 5, 0, &slot_out)));
    OK(SLOT_INTO(fixture.frame, 1, xrt_array_backing_i64_create(&fixture.types, numbers, 3, 3, &slot_out)));
    XrtManagedHeader *label = borrow(&fixture, 0), *shared = borrow(&fixture, 1);
    const CopyRow rows[] = {{label, 7, shared}, {label, 8, shared}};
    OK(SLOT_INTO(fixture.frame, 2, xrt_array_backing_inline_create(ops, rows, 2, 2, &slot_out)));
    XrtManagedHeader *source = borrow(&fixture, 2), *kept = NULL;
    const XrtBillingStats before = xrt_billing_owner_stats(fixture.billing);

    /* Each allocation may fail. What was made so far goes with the value. */
    size_t allowed = 0;
    for (;; ++allowed) {
        XrtManagedHeader *value = source;
        CHECK(xrt_managed_retain(value));
        xrt_billing_owner_fail_after(fixture.billing, allowed);
        const XrtManagedStatus status = xrt_owner_separate(&fixture.types, &value);
        xrt_billing_owner_fail_after(fixture.billing, SIZE_MAX);
        copy_rows_hold(source, label);
        copy_rows_hold(value, label);
        if (status == XRT_MANAGED_OK) {
            kept = value;
            break;
        }
        CHECK(status == XRT_MANAGED_OOM);
        xrt_managed_drop(value);
        same_bill(fixture.billing, before);
    }
    CHECK(allowed == 3 && kept != source && copy_rows(source)[0].numbers == shared && copy_rows(source)[1].numbers == shared);
    XrtManagedHeader *first = copy_rows(kept)[0].numbers, *second = copy_rows(kept)[1].numbers;
    CHECK(first != shared && second != shared && first != second);

    /* What one value alone holds stays where it is. */
    XrtManagedHeader *again = kept;
    const XrtBillingStats made = xrt_billing_owner_stats(fixture.billing);
    OK(xrt_owner_separate(&fixture.types, &again));
    CHECK(again == kept && copy_rows(kept)[0].numbers == first && copy_rows(kept)[1].numbers == second);
    same_bill(fixture.billing, made);

    /* An inline value keeps its words, and only its storage becomes another. */
    CopyRow row = copy_rows(source)[1];
    CHECK(xrt_managed_retain(row.label));
    CHECK(xrt_managed_retain(row.numbers));
    OK(xrt_value_separate(&fixture.types, element, &row));
    CHECK(row.label == label && row.number == 8 && row.numbers != shared);
    xrt_managed_drop(row.label);
    xrt_managed_drop(row.numbers);
    CopyRow vacant = {0};
    OK(xrt_value_separate(&fixture.types, element, &vacant));
    CHECK(!vacant.label && !vacant.numbers);

    /* Text never changes, so two names of it stay one. */
    XrtManagedHeader *text = label;
    CHECK(xrt_managed_retain(text));
    OK(xrt_owner_separate(&fixture.types, &text));
    CHECK(text == label);
    xrt_managed_drop(text);
    xrt_managed_drop(kept);
    same_bill(fixture.billing, before);
    xrt_managed_ops_drop(ops);
    xrt_value_plan_drop(element);
    fixture_done(&fixture);
}
