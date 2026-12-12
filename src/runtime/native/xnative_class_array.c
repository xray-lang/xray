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
#include <string.h>

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_copy(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t destination) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    return xrt_place_copy_replace((XrtPlace){.frame=frame,.slot=destination,.nulls=XRT_PLACE_NONNULL},
        (XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL}, NULL);
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_replace(const XrtClassFieldAccess *access,
    const XrtManagedHeader *incoming) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    bool matches;
    if (binding.element) {
        XrtValuePlanSpec shape;
        if (xrt_value_plan_view(binding.element, &shape) != XRT_MANAGED_OK) return XRT_MANAGED_ARGUMENT;
        matches = shape.kind == XRT_VALUE_RECORD ? xrt_array_backing_inline_matches(incoming, binding.element) :
            xrt_array_backing_inline_exact_class_rows(incoming, binding.element);
    } else matches = xrt_backing_array_matches(incoming, binding.kind);
    if (!matches) return XRT_MANAGED_ARGUMENT;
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
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, int64_t item) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind kind = binding.kind;
    if (kind != XRT_BACKING_ARRAY_I64 && kind != XRT_BACKING_ARRAY_U8) return XRT_MANAGED_ARGUMENT;
    XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_PUSH,.item={.kind=kind}};
    if (kind == XRT_BACKING_ARRAY_U8) {
        if (item < 0 || item > UINT8_MAX) return XRT_MANAGED_ARGUMENT;
        update.item.value.u8 = (uint8_t)item;
    } else update.item.value.i64 = item;
    return xrt_array_update_place((XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL},
        kind, frame, workspace, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_shift_i64(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, XrtArrayI64Shift *result,
    uint32_t source) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (binding.kind != XRT_BACKING_ARRAY_I64 || binding.element) return XRT_MANAGED_ARGUMENT;
    const XrtPlace place = {.external=&binding.field, .nulls=XRT_PLACE_NONNULL};
    return xrt_array_shift_i64_place(place, frame, workspace, types, result, source);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_repeat_bytes(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, int64_t distance, int64_t count) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind kind = binding.kind;
    if (kind != XRT_BACKING_ARRAY_U8) return XRT_MANAGED_ARGUMENT;
    const XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_REPEAT_BYTES, .index=distance,
        .item={.kind=kind, .value.i64=count}};
    return xrt_array_update_place((XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL},
        kind, frame, workspace, types, &update);
}

static XrtManagedStatus class_array_field_update(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, const XrtArrayUpdate *update) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtBackingArrayKind kind = binding.kind;
    if (binding.element || kind != update->item.kind || (kind == XRT_BACKING_ARRAY_STRING &&
        !xrt_backing_string_matches((const XrtManagedHeader *)update->item.value.string)))
        return XRT_MANAGED_ARGUMENT;
    return xrt_array_update_place((XrtPlace){.external=&binding.field,.nulls=XRT_PLACE_NONNULL},
        kind, frame, workspace, types, update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_string(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, const XrtStringBacking *item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_PUSH, .item={.kind=XRT_BACKING_ARRAY_STRING,.value.string=(XrtStringBacking *)item}
    };
    return class_array_field_update(access, frame, workspace, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_row(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, XrtBoundInlineArray array, const void *row) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (!row || !binding.element || binding.element != array.element) return XRT_MANAGED_ARGUMENT;
    XrtValuePlanSpec element;
    status = xrt_value_plan_view(binding.element, &element);
    if (status != XRT_MANAGED_OK) return status;
    XrtPlace place = {.external=&binding.field,.nulls=XRT_PLACE_NONNULL};
    if (element.kind == XRT_VALUE_CLASS) {
        /* A guarded field retains the exact class edge admitted by the acyclic layout. */
        XrtManagedHeader *item;
        memcpy(&item, row, sizeof(item));
        if (!xrt_class_backing_matches(item, binding.element)) return XRT_MANAGED_ARGUMENT;
        return xrt_array_backing_inline_class_append(place, frame, workspace, array.ops, binding.element,
            item);
    }
    return xrt_array_backing_inline_aggregate_append(place, frame, workspace, array.ops, binding.element, row);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_record(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, XrtBoundInlineArray array, int64_t index, const void *row) {
    XrtClassArrayBinding binding;
    XrtManagedStatus status = xrt_class_array_binding(access, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (!binding.element || binding.element != array.element) return XRT_MANAGED_ARGUMENT;
    XrtValuePlanSpec element;
    status = xrt_value_plan_view(binding.element, &element);
    if (status != XRT_MANAGED_OK) return status;
    if (element.kind != XRT_VALUE_RECORD) return XRT_MANAGED_ARGUMENT;
    XrtPlace place = {.external=&binding.field,.nulls=XRT_PLACE_NONNULL};
    return xrt_array_backing_inline_aggregate_set(place, frame, workspace, array.ops, binding.element, index, row);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_i64(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, int64_t index, int64_t item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_SET, .index=index, .item={.kind=XRT_BACKING_ARRAY_I64,.value.i64=item}
    };
    return class_array_field_update(access, frame, workspace, types, &update);
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_f64(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, int64_t index, double item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_SET, .index=index, .item={.kind=XRT_BACKING_ARRAY_F64,.value.f64=item}
    };
    return class_array_field_update(access, frame, workspace, types, &update);
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_f64(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, double item) {
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_PUSH, .item={.kind=XRT_BACKING_ARRAY_F64,.value.f64=item}
    };
    return class_array_field_update(access, frame, workspace, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_set_string(const XrtClassFieldAccess *access,
    XrtManagedFrame *frame, size_t workspace, const XrtBackingTypes *types, int64_t index, const XrtStringBacking *item) {
    const XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_SET, .index=index,
        .item={.kind=XRT_BACKING_ARRAY_STRING,.value.string=(XrtStringBacking *)item}};
    return class_array_field_update(access, frame, workspace, types, &update);
}
