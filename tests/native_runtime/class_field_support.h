/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * class_field_support.h - Test scaffolding that edits one field of an instance
 *
 * KEY CONCEPT:
 *   Generated code edits an owner field outside the instance. The owner moves
 *   from the field to a Frame slot, is edited there without another holder,
 *   and is written back whether or not the edit succeeded.
 */
#ifndef XRAY_TEST_CLASS_FIELD_SUPPORT_H
#define XRAY_TEST_CLASS_FIELD_SUPPORT_H
#include "slot_store.h"
#include "runtime/native/xnative_place.h"
#include "runtime/native/xnative_value_plan.h"
#include "base/xdefs.h"

typedef struct ClassField {
    XrtManagedHeader *instance;
    const XrtValuePlan *plan;
    size_t index;
} ClassField;

static inline const void *field_read(const ClassField *field) {
    return xrt_class_field_borrow(field->instance, field->plan, field->index);
}
static inline XrtManagedHeader *field_owner(const ClassField *field) {
    return *(XrtManagedHeader *const *)field_read(field);
}
static inline XrtManagedStatus field_write(const ClassField *field, const void *value) {
    return xrt_class_field_write(field->instance, field->plan, field->index, value);
}
static inline XrtPlace field_take_out(const ClassField *field, XrtManagedFrame *frame, size_t slot) {
    XrtManagedHeader *taken = NULL;
    xrt_class_field_take(field->instance, field->plan, field->index, &taken);
    if (!taken) abort();
    slot_keep(frame, slot, taken);
    return (XrtPlace){.frame=frame, .slot=slot, .nulls=XRT_PLACE_NONNULL};
}
static inline void field_put_back(const ClassField *field, XrtPlace edited) {
    XrtManagedHeader *owner = NULL;
    if (xrt_managed_slot_borrow(edited.frame, edited.slot, &owner) != XRT_MANAGED_OK ||
        field_write(field, &owner) != XRT_MANAGED_OK ||
        xrt_managed_slot_drop(edited.frame, edited.slot) != XRT_MANAGED_OK) abort();
}
#endif
