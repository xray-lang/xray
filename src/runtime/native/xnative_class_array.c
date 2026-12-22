/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_class_array.c - Array transactions on live Class fields
 *
 * KEY CONCEPT:
 *   Every alias shares its instance's field guard and stable backing slot.
 *   Allocation and retirement finish before leaving the guard.
 */
#include "xnative_class_array.h"
#include "xnative_array_ops.h"
#include "xnative_string_backing.h"
#include "xnative_status.h"
#include <string.h>

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_copy(const XrtClassFieldAccess *access,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a field copy publishes into a true-empty output");
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    const XrtExternalOwner *field = &binding.field;
    XrtManagedSlotLocation guard = {.busy=field->busy};
    status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    status = field->preflight(field->context,XRT_PLACE_COPY_FROM);
    XRT_PROVEN(status != XRT_MANAGED_OK || *field->owner, "a constructed Array field holds an Array");
    if (status == XRT_MANAGED_OK) {
        if (xrt_managed_retain(*field->owner)) *empty = *field->owner;
        else status = XRT_MANAGED_REFCOUNT;
    }
    xrt_managed_domain_leave(guard);
    return status;
}
/* A replacement holds rows of the field's exact element: record rows by
 * plan, class rows by each row's exact class. */
XR_UNUSED static bool class_array_replacement_matches(const XrtClassArrayBinding *binding,
    const XrtManagedHeader *incoming) {
    if (!binding->element) return xrt_backing_array_matches(incoming, binding->kind);
    XrtValuePlanSpec shape;
    if (xrt_value_plan_view(binding->element, &shape) != XRT_MANAGED_OK) return false;
    return shape.kind == XRT_VALUE_RECORD ? xrt_array_backing_inline_matches(incoming, binding->element) :
        xrt_array_backing_inline_exact_class_rows(incoming, binding->element);
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_replace(const XrtClassFieldAccess *access,
    const XrtManagedHeader *incoming) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(class_array_replacement_matches(&binding, incoming), "a replacement Array has the field's element");
    const XrtExternalOwner *field = &binding.field;
    XrtManagedSlotLocation guard = {.busy=field->busy};
    status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    status = field->preflight(field->context, XRT_PLACE_REPLACE);
    if (status == XRT_MANAGED_OK && *field->owner != incoming) {
        if (!xrt_managed_retain((XrtManagedHeader *)incoming)) status = XRT_MANAGED_REFCOUNT;
        else {
            XrtManagedHeader *old = *field->owner;
            *field->owner = (XrtManagedHeader *)incoming;
            xrt_managed_drop(old);
        }
    }
    xrt_managed_domain_leave(guard);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, int64_t item) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind kind = binding.kind;
    XRT_PROVEN((kind == XRT_BACKING_ARRAY_I64 || kind == XRT_BACKING_ARRAY_U8) &&
        (kind != XRT_BACKING_ARRAY_U8 || (item >= 0 && item <= UINT8_MAX)),
        "an integer push carries a value of the field's element type");
    XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_PUSH,.item={.kind=kind}};
    if (kind == XRT_BACKING_ARRAY_U8) {
        update.item.value.u8 = (uint8_t)item;
    } else update.item.value.i64 = item;
    return xrt_array_update_place((XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL},
        kind, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_shift_i64(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, XrtArrayI64Shift *result) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(binding.kind == XRT_BACKING_ARRAY_I64 && !binding.element, "a shift names an Array<i64> field");
    const XrtPlace place = {.external=&binding.field, .nulls=XRT_PLACE_NONNULL};
    return xrt_array_shift_i64_place(place, types, result);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_repeat_bytes(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, int64_t distance, int64_t count) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind kind = binding.kind;
    XRT_PROVEN(kind == XRT_BACKING_ARRAY_U8, "a byte repeat names an Array<u8> field");
    const XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_REPEAT_BYTES, .index=distance,
        .item={.kind=kind, .value.i64=count}};
    return xrt_array_update_place((XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL},
        kind, types, &update);
}

static XrtManagedStatus class_array_field_update(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, const XrtArrayUpdate *update) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind kind = binding.kind;
    XRT_PROVEN(!binding.element && kind == update->item.kind && (kind != XRT_BACKING_ARRAY_STRING ||
        xrt_backing_string_matches((const XrtManagedHeader *)update->item.value.string)),
        "an element update carries a value of the field's element type");
    return xrt_array_update_place((XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL},
        kind, types, update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_append_bytes(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, const XrtManagedHeader *bytes) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_APPEND_BYTES, .item={.kind=XRT_BACKING_ARRAY_U8,.value.bytes=bytes}
    };
    return class_array_field_update(access, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_string(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, const XrtStringBacking *item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_PUSH, .item={.kind=XRT_BACKING_ARRAY_STRING,.value.string=(XrtStringBacking *)item}
    };
    return class_array_field_update(access, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_row(const XrtClassFieldAccess *access,
    XrtBoundInlineArray array, const void *row) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(row && binding.element && binding.element == array.element, "a row push names the field's element");
    XrtValuePlanSpec element;
    status = xrt_value_plan_view(binding.element, &element);
    if (status != XRT_MANAGED_OK) return status;
    XrtPlace place = {.external=&binding.field,.nulls=XRT_PLACE_NONNULL};
    if (element.kind == XRT_VALUE_CLASS) {
        /* A guarded field retains the exact class edge admitted by the acyclic layout. */
        XrtManagedHeader *item;
        memcpy(&item, row, sizeof(item));
        XRT_PROVEN(xrt_class_backing_matches(item, binding.element), "a class row holds the field's class");
        return xrt_array_backing_inline_class_append(place, array.ops, binding.element, item);
    }
    return xrt_array_backing_inline_aggregate_append(place, array.ops, binding.element, row);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_record(const XrtClassFieldAccess *access,
    XrtBoundInlineArray array, int64_t index, const void *row) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(row && binding.element && binding.element == array.element, "a record update names the field's element");
#if defined(XR_XIR_PARANOID) && XR_XIR_PARANOID
    XrtValuePlanSpec element;
    XR_CHECK(xrt_value_plan_view(binding.element, &element) == XRT_MANAGED_OK && element.kind == XRT_VALUE_RECORD,
        "a record update requires a record element");
#endif
    XrtPlace place = {.external=&binding.field,.nulls=XRT_PLACE_NONNULL};
    return xrt_array_backing_inline_aggregate_set(place, array.ops, binding.element, index, row);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_i64(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, int64_t index, int64_t item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_SET, .index=index, .item={.kind=XRT_BACKING_ARRAY_I64,.value.i64=item}
    };
    return class_array_field_update(access, types, &update);
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_f64(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, int64_t index, double item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_SET, .index=index, .item={.kind=XRT_BACKING_ARRAY_F64,.value.f64=item}
    };
    return class_array_field_update(access, types, &update);
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_f64(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, double item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_PUSH, .item={.kind=XRT_BACKING_ARRAY_F64,.value.f64=item}
    };
    return class_array_field_update(access, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_string(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, int64_t index, const XrtStringBacking *item) {
    const XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_SET, .index=index,
        .item={.kind=XRT_BACKING_ARRAY_STRING,.value.string=(XrtStringBacking *)item}};
    return class_array_field_update(access, types, &update);
}
