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

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_copy(const XrtClassFieldAccess *access,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a field copy publishes into a true-empty output");
    XrtExternalOwner field;
    XrtManagedStatus status = xrt_class_array_binding(access,&field,NULL);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedSlotLocation guard = {.busy=field.busy};
    status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    status = field.preflight(field.context,XRT_PLACE_COPY_FROM);
    XRT_PROVEN(status != XRT_MANAGED_OK || *field.owner, "a constructed Array field holds an Array");
    if (status == XRT_MANAGED_OK) {
        if (xrt_managed_retain(*field.owner)) *empty = *field.owner;
        else status = XRT_MANAGED_REFCOUNT;
    }
    xrt_managed_domain_leave(guard);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_replace(const XrtClassFieldAccess *access,
    const XrtManagedHeader *incoming) {
    XrtExternalOwner field;
    XrtBackingArrayKind kind;
    XrtManagedStatus status = xrt_class_array_binding(access,&field,&kind);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(xrt_backing_array_matches(incoming,kind), "a replacement Array has the field's family");
    XrtManagedSlotLocation guard = {.busy=field.busy};
    status = xrt_managed_domain_enter(guard);
    if (status != XRT_MANAGED_OK) return status;
    status = field.preflight(field.context,XRT_PLACE_REPLACE);
    if (status == XRT_MANAGED_OK && *field.owner != incoming) {
        if (!xrt_managed_retain((XrtManagedHeader *)incoming)) status = XRT_MANAGED_REFCOUNT;
        else {
            XrtManagedHeader *old = *field.owner;
            *field.owner = (XrtManagedHeader *)incoming;
            xrt_managed_drop(old);
        }
    }
    xrt_managed_domain_leave(guard);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, int64_t item) {
    XrtExternalOwner field;
    XrtBackingArrayKind kind;
    XrtManagedStatus status = xrt_class_array_binding(access,&field,&kind);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN((kind == XRT_BACKING_ARRAY_I64 || kind == XRT_BACKING_ARRAY_U8) &&
        (kind != XRT_BACKING_ARRAY_U8 || (item >= 0 && item <= UINT8_MAX)),
        "an integer push carries a value of the field's element type");
    XrtArrayUpdate update = {.operation=XRT_ARRAY_UPDATE_PUSH,.item={.kind=kind}};
    if (kind == XRT_BACKING_ARRAY_U8) {
        update.item.value.u8 = (uint8_t)item;
    } else update.item.value.i64 = item;
    return xrt_array_update_place((XrtPlace){.external=&field,.nulls=XRT_PLACE_NONNULL},
        kind, types, &update);
}

XR_FUNCDEF XrtManagedStatus xrt_class_array_field_push_string(const XrtClassFieldAccess *access,
    const XrtBackingTypes *types, const XrtStringBacking *item) {
    XrtExternalOwner field;
    XrtBackingArrayKind kind;
    XrtManagedStatus status = xrt_class_array_binding(access, &field, &kind);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(kind == XRT_BACKING_ARRAY_STRING && xrt_backing_string_matches((const XrtManagedHeader *)item),
        "a String push carries a String into a String Array field");
    const XrtArrayUpdate update = {
        .operation=XRT_ARRAY_UPDATE_PUSH, .item={.kind=kind,.value.string=(XrtStringBacking *)item}
    };
    return xrt_array_update_place((XrtPlace){.external=&field,.nulls=XRT_PLACE_NONNULL},
        kind, types, &update);
}
