/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_capture_backing.c - Captures under independent plan/code leases
 *
 * KEY CONCEPT:
 *   Instances retain Ops, never their creator setup. Declared child slots use
 *   the kernel's iterative retirement without a recursive payload destructor.
 */
#include "xnative_capture_backing.h"
#include "xnative_values.h"
#include "base/xchecks.h"
#include <stdalign.h>
#include <string.h>

struct XrtCaptureType {
    XrtBillingOwner *billing;
    XrtManagedOps *ops;
    const XrtValuePlan *plan;
    size_t allocation_bytes, object_bytes;
    XrtValuePlanSpec shape, payload;
};
_Static_assert(sizeof(XrtCaptureType) % alignof(size_t) == 0,
    "cold shifted-offset storage follows the setup with native alignment");

/* Only the environment factory installs this producer pair. The context stays
 * the independent immutable plan, never a creator setup or bound code image. */
static bool environment_plan_retain(void *context) {
    XrtValuePlanSpec shape;
    return xrt_value_plan_view(context, &shape) == XRT_MANAGED_OK &&
        shape.kind == XRT_VALUE_ENVIRONMENT && !shape.dynamic_owners && xrt_value_plan_retain(context);
}
static bool json_environment_plan_retain(void *context) {
    XrtValuePlanSpec shape;
    return xrt_value_plan_view(context, &shape) == XRT_MANAGED_OK &&
        shape.kind == XRT_VALUE_ENVIRONMENT && shape.dynamic_owners && xrt_value_plan_retain(context);
}
static void environment_plan_drop(void *context) { xrt_value_plan_drop(context); }

static XrtValuePlanSpec environment_slot_plan(const XrtValueSlotSpec *capture) {
    XrtValuePlanSpec shape;
    XR_CHECK(xrt_value_plan_view(capture->type, &shape) == XRT_MANAGED_OK,
        "the retained environment has verified capture plans");
    return shape;
}

static bool environment_child_count(const XrtValuePlanSpec *shape, size_t *count) {
    *count = shape->owned_count;
    if (!shape->dynamic_owners) return true;
    for (size_t i = 0; i < shape->capture_count; ++i) {
        XrtValuePlanSpec capture = environment_slot_plan(&shape->captures[i]);
        if (!xrt_value_plan_json_capture(&capture)) continue;
        if (*count == SIZE_MAX) return false;
        ++*count;
    }
    return true;
}

/* Merge the exact JSON lanes with the existing fixed slots in layout order.
 * Given a received backing, prove the identical physical child directory. */
static bool json_environment_offsets(const XrtValuePlanSpec *shape, size_t count,
    size_t *output, const size_t *received) {
    size_t next = 0;
    for (size_t i = 0; i < shape->capture_count; ++i) {
        const XrtValueSlotSpec *capture = &shape->captures[i];
        XrtValuePlanSpec child = environment_slot_plan(capture);
        const bool conditional = xrt_value_plan_json_capture(&child);
        size_t lanes = conditional ? 1 : child.owned_count;
        for (size_t lane = 0; lane < lanes; ++lane) {
            if (next == count) return false;
            size_t offset = sizeof(XrtManagedHeader) + capture->offset +
                (conditional ? child.sum.payload_offset : child.owned_offsets[lane]);
            if (output) output[next] = offset;
            else if (received[next] != offset) return false;
            ++next;
        }
    }
    return next == count;
}

/* A retiring owner's pointer lanes can be used by the iterative kernel.
 * Locate the lane from immutable offsets and read only its independent tag. */
static bool json_environment_child_active(const XrtManagedHeader *owner, size_t offset) {
    const XrtRuntimeTypeSpec *physical = NULL;
    XR_CHECK(xrt_managed_producer_borrow(owner, json_environment_plan_retain, environment_plan_drop,
        &physical) == XRT_MANAGED_OK, "the child selector belongs to the JSON environment producer");
    XrtValuePlanSpec shape;
    XR_CHECK(xrt_value_plan_view(physical->code.context, &shape) == XRT_MANAGED_OK &&
        offset >= sizeof(XrtManagedHeader), "the physical lane belongs to the retained plan");
    size_t lower = 0, upper = shape.capture_count;
    size_t relative = offset - sizeof(XrtManagedHeader);
    while (lower < upper) {
        size_t middle = lower + (upper - lower) / 2;
        if (shape.captures[middle].offset <= relative) lower = middle + 1;
        else upper = middle;
    }
    XR_CHECK(lower, "each physical lane lies in a capture");
    const XrtValueSlotSpec *slot = &shape.captures[lower - 1];
    XrtValuePlanSpec capture = environment_slot_plan(slot);
    if (!xrt_value_plan_json_capture(&capture)) return true;
    XR_CHECK(relative - slot->offset == capture.sum.payload_offset,
        "the JSON lane is the selected capture's payload");
    return xrt_value_json_owned_lane(owner, offset);
}

static XrtManagedStatus json_environment_bind(XrtCaptureType *type, size_t count, size_t *offsets) {
    const XrtValuePlanSpec *shape = &type->shape;
    if (!count || sizeof(XrtManagedHeader) % shape->alignment ||
        !json_environment_offsets(shape, count, offsets, NULL)) return XRT_MANAGED_ARGUMENT;
    XrtRuntimeTypeSpec physical = {.fixed_size=type->object_bytes,
        .alignment=shape->alignment > alignof(XrtManagedHeader) ? shape->alignment : alignof(XrtManagedHeader),
        .capacity_offset=SIZE_MAX, .child_offsets=offsets, .child_count=count,
        .code={(void *)type->plan, json_environment_plan_retain, environment_plan_drop}};
    XrtRuntimeTypePlan *received = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_tagged(type->billing, &physical,
        json_environment_child_active, &received);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(type->billing, received, &type->ops);
    xrt_runtime_type_plan_drop(received);
    return status;
}

XR_FUNCDEF void xrt_capture_type_drop(XrtCaptureType **owned) {
    if (!owned || !*owned) return;
    XrtCaptureType *type = *owned;
    *owned = NULL;
    XrtBillingOwner *billing = type->billing;
    XrtManagedOps *ops = type->ops;
    size_t bytes = type->allocation_bytes;
    xrt_managed_metadata_free(billing, type, bytes);
    xrt_managed_ops_drop(ops);
    xrt_billing_owner_drop(billing);
}
XR_FUNCDEF XrtManagedStatus xrt_capture_type_new(XrtBillingOwner *billing,
    const XrtValuePlan *plan, XrtCaptureType **empty) {
    if (!billing || !plan || !empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtValuePlanSpec shape, payload;
    XrtManagedStatus status = xrt_value_plan_view(plan, &shape);
    if (status != XRT_MANAGED_OK) return status;
    payload = shape;
    if (shape.kind == XRT_VALUE_CELL) {
        status = xrt_value_plan_view(shape.element, &payload);
        if (status != XRT_MANAGED_OK || (payload.kind != XRT_VALUE_I64 && payload.kind != XRT_VALUE_MAP_STRING_I64))
            return XRT_MANAGED_ARGUMENT;
    } else if (shape.kind != XRT_VALUE_ENVIRONMENT) return XRT_MANAGED_ARGUMENT;
    size_t children = payload.owned_count;
    const bool conditional = shape.kind == XRT_VALUE_ENVIRONMENT && shape.dynamic_owners;
    if (payload.size > SIZE_MAX - sizeof(XrtManagedHeader) ||
        (conditional && !environment_child_count(&shape, &children)) ||
        children > (SIZE_MAX - sizeof(XrtCaptureType)) / sizeof(size_t)) return XRT_MANAGED_OVERFLOW;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    size_t bytes = sizeof(XrtCaptureType) + children * sizeof(size_t);
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing, bytes, &memory);
    if (status != XRT_MANAGED_OK) { xrt_billing_owner_drop(billing); return status; }
    XrtCaptureType *type = memory;
    *type = (XrtCaptureType){.billing=billing, .plan=plan, .allocation_bytes=bytes,
        .object_bytes=sizeof(XrtManagedHeader) + payload.size, .shape=shape, .payload=payload};
    size_t *offsets = (size_t *)(type + 1);
    if (conditional) status = json_environment_bind(type, children, offsets);
    else {
        XrtManagedLease lease = shape.kind == XRT_VALUE_ENVIRONMENT ?
            (XrtManagedLease){(void *)plan, environment_plan_retain, environment_plan_drop} :
            xrt_value_plan_lease((XrtValuePlan *)plan);
        status = xrt_inline_payload_backing_bind(billing, &payload, offsets, lease, &type->ops);
    }
    if (status != XRT_MANAGED_OK) { xrt_capture_type_drop(&type); return status; }
    *empty = type;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus capture_finish(XrtManagedFrame *frame, size_t slot, XrtManagedStatus status) {
    if (status == XRT_MANAGED_OK) status = xrt_managed_slot_commit(frame, slot);
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_abort(frame, slot) == XRT_MANAGED_OK, "a capture factory aborts only its own prepared token");
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_environment_create(XrtManagedFrame *frame, size_t slot,
    const XrtCaptureType *type, const void *captures) {
    if (!type || type->shape.kind != XRT_VALUE_ENVIRONMENT ||
        (type->payload.size && (!captures || (uintptr_t)captures % type->payload.alignment))) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *payload = NULL;
    XrtManagedStatus status = xrt_managed_slot_prepare(frame, slot, type->ops, type->object_bytes, &payload);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_value_copy_empty(type->plan, captures, payload + 1);
    if (status == XRT_MANAGED_OK && type->shape.owned_count) {
        /* A closure may outlive this runner. Share the Atomic count before
         * the environment becomes visible to either execution backend. */
        for (size_t p = 0; p < type->shape.capture_count; ++p) {
            const XrtValueSlotSpec capture = type->shape.captures[p];
            XrtValuePlanSpec child;
            XR_CHECK(xrt_value_plan_view(capture.type, &child) == XRT_MANAGED_OK,
                "the environment has verified capture plans");
            if (child.kind != XRT_VALUE_ATOMIC_I64) continue;
            XrtManagedHeader *atomic = NULL;
            memcpy(&atomic, (const unsigned char *)(payload + 1) + capture.offset, sizeof(atomic));
            if (!xrt_native_atomic_matches(atomic, XRT_VALUE_ATOMIC_I64)) {
                status = XRT_MANAGED_ARGUMENT;
                break;
            }
            xrt_native_atomic_i64_publish(atomic);
        }
    }
    return capture_finish(frame, slot, status);
}
XR_FUNCDEF XrtManagedStatus xrt_environment_borrow(const XrtCaptureType *type,
    const XrtManagedHeader *owner, XrtEnvironmentBorrow *empty) {
    if (!type || type->shape.kind != XRT_VALUE_ENVIRONMENT || !owner || owner->ops != type->ops ||
        !empty || empty->owner || empty->plan || empty->payload) return XRT_MANAGED_ARGUMENT;
    *empty = (XrtEnvironmentBorrow){owner, type->plan, owner + 1};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_environment_borrow_owned(const XrtManagedHeader *owner,
    XrtEnvironmentBorrow *empty) {
    if (!empty || empty->owner || empty->plan || empty->payload) return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypeSpec *physical = NULL;
    XrtManagedStatus status = xrt_managed_producer_borrow(owner,
        environment_plan_retain, environment_plan_drop, &physical);
    bool conditional = status != XRT_MANAGED_OK;
    if (conditional) status = xrt_managed_producer_borrow(owner,
        json_environment_plan_retain, environment_plan_drop, &physical);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlan *plan = physical->code.context;
    XrtValuePlanSpec shape;
    status = xrt_value_plan_view(plan, &shape);
    if (status != XRT_MANAGED_OK || shape.kind != XRT_VALUE_ENVIRONMENT || shape.dynamic_owners != conditional ||
        shape.size > SIZE_MAX - sizeof(XrtManagedHeader)) return XRT_MANAGED_ARGUMENT;
    size_t alignment = shape.alignment > alignof(XrtManagedHeader) ? shape.alignment : alignof(XrtManagedHeader);
    if (physical->fixed_size != sizeof(XrtManagedHeader) + shape.size || physical->alignment != alignment ||
        physical->capacity_offset != SIZE_MAX || physical->stride || physical->drop_payload || physical->thaw_payload ||
        physical->tail_child_count ||
        (physical->child_count && !physical->child_offsets)) return XRT_MANAGED_ARGUMENT;
    if (conditional) {
        if (!json_environment_offsets(&shape, physical->child_count, NULL, physical->child_offsets))
            return XRT_MANAGED_ARGUMENT;
    } else {
        if (physical->child_count != shape.owned_count) return XRT_MANAGED_ARGUMENT;
        for (size_t i = 0; i < shape.owned_count; ++i)
            if (physical->child_offsets[i] != sizeof(XrtManagedHeader) + shape.owned_offsets[i])
                return XRT_MANAGED_ARGUMENT;
    }
    *empty = (XrtEnvironmentBorrow){owner, plan, owner + 1};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_environment_capture_borrow(const XrtEnvironmentBorrow *environment,
    size_t index, const XrtValuePlan **empty_type, const void **empty_payload) {
    if (!environment || !environment->owner || !environment->plan || !environment->payload ||
        !empty_type || *empty_type || !empty_payload || *empty_payload) return XRT_MANAGED_ARGUMENT;
    XrtValuePlanSpec shape;
    XrtManagedStatus status = xrt_value_plan_view(environment->plan, &shape);
    if (status != XRT_MANAGED_OK || shape.kind != XRT_VALUE_ENVIRONMENT) return XRT_MANAGED_ARGUMENT;
    if (index >= shape.capture_count) return XRT_MANAGED_BOUNDS;
    *empty_type = shape.captures[index].type;
    *empty_payload = (const unsigned char *)environment->payload + shape.captures[index].offset;
    return XRT_MANAGED_OK;
}
static bool cell_type(const XrtCaptureType *type, XrtValueKind kind) {
    return type && type->shape.kind == XRT_VALUE_CELL && type->payload.kind == kind;
}
typedef struct XrtProtectedI64 {
    XrtManagedHeader managed;
    _Atomic(uint32_t) claims;
    int64_t value;
} XrtProtectedI64;

static bool protected_i64_plan_retain(void *context) {
    XrtValuePlanSpec shape;
    return xrt_value_plan_view(context, &shape) == XRT_MANAGED_OK &&
        shape.kind == XRT_VALUE_I64 && xrt_value_plan_retain(context);
}
static void protected_i64_plan_drop(void *context) { xrt_value_plan_drop(context); }

XR_FUNCDEF XrtManagedStatus xrt_protected_i64_bind(XrtBillingOwner *billing, XrtValuePlan *integer,
    XrtManagedOps **empty) {
    if (!billing || !integer || !empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtValuePlanSpec shape;
    if (xrt_value_plan_view(integer, &shape) != XRT_MANAGED_OK || shape.kind != XRT_VALUE_I64)
        return XRT_MANAGED_ARGUMENT;
    const XrtRuntimeTypeSpec physical = {.fixed_size=sizeof(XrtProtectedI64), .alignment=alignof(XrtProtectedI64),
        .capacity_offset=SIZE_MAX, .code={integer, protected_i64_plan_retain, protected_i64_plan_drop}};
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new(billing, &physical, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}
static bool protected_i64_storage(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    return xrt_managed_ops_producer_borrow(ops, protected_i64_plan_retain, protected_i64_plan_drop, &spec) ==
        XRT_MANAGED_OK && spec->fixed_size == sizeof(XrtProtectedI64) && spec->alignment == alignof(XrtProtectedI64) &&
        spec->capacity_offset == SIZE_MAX && !spec->stride && !spec->child_count &&
        !spec->tail_child_count && !spec->drop_payload && !spec->thaw_payload;
}
XR_FUNCDEF XrtManagedStatus xrt_protected_i64_create(XrtManagedFrame *frame, size_t slot,
    XrtManagedOps *ops, int64_t initial) {
    if (!protected_i64_storage(ops)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *owner = NULL;
    XrtManagedStatus status = xrt_managed_slot_prepare(frame, slot, ops, sizeof(XrtProtectedI64), &owner);
    if (status != XRT_MANAGED_OK) return status;
    XrtProtectedI64 *cell = (XrtProtectedI64 *)owner;
    atomic_init(&cell->claims, 0);
    cell->value = initial;
    return capture_finish(frame, slot, XRT_MANAGED_OK);
}
static XrtManagedStatus protected_i64_claim(XrtManagedHeader *owner, bool write) {
    if (!owner || !protected_i64_storage(owner->ops)) return XRT_MANAGED_ARGUMENT;
    if (!xrt_managed_retain(owner)) return XRT_MANAGED_REFCOUNT;
    XrtProtectedI64 *cell = (XrtProtectedI64 *)owner;
    uint32_t count = atomic_load_explicit(&cell->claims, memory_order_relaxed);
    while (write ? count == 0 : count < UINT32_MAX - 1u) {
        uint32_t next = write ? UINT32_MAX : count + 1u;
        if (atomic_compare_exchange_weak_explicit(&cell->claims, &count, next,
            memory_order_acquire, memory_order_relaxed)) return XRT_MANAGED_OK;
    }
    xrt_managed_drop(owner);
    return !write && count == UINT32_MAX - 1u ? XRT_MANAGED_OVERFLOW : XRT_MANAGED_ARGUMENT;
}
XR_FUNCDEF XrtManagedStatus xrt_protected_i64_begin_read(XrtManagedHeader *owner, XrtProtectedI64Read *empty) {
    if (!empty || empty->owner || empty->value) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = protected_i64_claim(owner, false);
    if (status == XRT_MANAGED_OK) *empty = (XrtProtectedI64Read){owner, &((XrtProtectedI64 *)owner)->value};
    return status;
}
XR_FUNCDEF void xrt_protected_i64_end_read(XrtProtectedI64Read *read) {
    XR_CHECK(read && read->owner && read->value, "the caller owns a protected read claim");
    XrtProtectedI64 *cell = (XrtProtectedI64 *)read->owner;
    uint32_t previous = atomic_fetch_sub_explicit(&cell->claims, 1u, memory_order_release);
    XR_CHECK(previous && previous != UINT32_MAX, "each live protected reader ends exactly once");
    *read = (XrtProtectedI64Read){0};
    xrt_managed_drop(&cell->managed);
}
XR_FUNCDEF XrtManagedStatus xrt_protected_i64_begin_write(XrtManagedHeader *owner, XrtProtectedI64Write *empty) {
    if (!empty || empty->owner || empty->value) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = protected_i64_claim(owner, true);
    if (status == XRT_MANAGED_OK) *empty = (XrtProtectedI64Write){owner, &((XrtProtectedI64 *)owner)->value};
    return status;
}
XR_FUNCDEF void xrt_protected_i64_end_write(XrtProtectedI64Write *write) {
    XR_CHECK(write && write->owner && write->value, "the caller owns a protected write claim");
    XrtProtectedI64 *cell = (XrtProtectedI64 *)write->owner;
    XR_CHECK(atomic_load_explicit(&cell->claims, memory_order_relaxed) == UINT32_MAX, "exclusive protected writer");
    atomic_store_explicit(&cell->claims, 0, memory_order_release);
    *write = (XrtProtectedI64Write){0};
    xrt_managed_drop(&cell->managed);
}

XR_FUNCDEF XrtManagedStatus xrt_i64_cell_create(XrtManagedFrame *frame, size_t slot,
    const XrtCaptureType *type, int64_t initial) {
    if (!cell_type(type, XRT_VALUE_I64)) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *payload = NULL;
    XrtManagedStatus status = xrt_managed_slot_prepare(frame, slot, type->ops, type->object_bytes, &payload);
    if (status != XRT_MANAGED_OK) return status;
    ((XrtI64Cell *)payload)->value = initial;
    return capture_finish(frame, slot, XRT_MANAGED_OK);
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_create(XrtManagedFrame *frame, size_t slot,
    const XrtCaptureType *type, const XrtMapBacking *initial) {
    if (!cell_type(type, XRT_VALUE_MAP_STRING_I64) || !initial) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader *payload = NULL;
    XrtManagedStatus status = xrt_managed_slot_prepare(frame, slot, type->ops, type->object_bytes, &payload);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *owned = (XrtManagedHeader *)&initial->managed;
    if (!xrt_managed_retain(owned)) return capture_finish(frame, slot, XRT_MANAGED_REFCOUNT);
    ((XrtMapCell *)payload)->value = owned;
    return capture_finish(frame, slot, XRT_MANAGED_OK);
}
XR_FUNCDEF XrtManagedStatus xrt_i64_cell_read(const XrtI64Cell *cell, int64_t *output) {
    if (!cell || !output) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation domain = {.cell_domain=(XrtManagedHeader *)&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    *output = cell->value;
    xrt_managed_domain_leave(domain);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_borrow(const XrtMapCell *cell, const XrtMapBacking **empty) {
    if (!cell || !empty || *empty) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation domain = {.cell_domain=(XrtManagedHeader *)&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    if (!cell->value) status = XRT_MANAGED_ARGUMENT;
    else *empty = (const XrtMapBacking *)cell->value;
    xrt_managed_domain_leave(domain);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_read_copy(XrtManagedFrame *frame, size_t slot, const XrtMapCell *cell) {
    XrtExternalOwner binding = {0};
    XrtManagedStatus status = xrt_map_cell_external((XrtMapCell *)cell, &binding);
    return status == XRT_MANAGED_OK ? xrt_place_copy_replace(
        (XrtPlace){.frame=frame, .slot=slot, .nulls=XRT_PLACE_NONNULL},
        (XrtPlace){.external=&binding, .nulls=XRT_PLACE_NONNULL}, NULL) : status;
}
XR_FUNCDEF XrtManagedStatus xrt_i64_cell_write_exclusive(XrtI64Cell *cell, int64_t value) {
    if (!cell) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation domain = {.cell_domain=&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    cell->value = value;
    xrt_managed_domain_leave(domain);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_write_exclusive(XrtMapCell *cell, const XrtMapBacking *value) {
    if (!cell || !value) return XRT_MANAGED_ARGUMENT;
    XrtManagedSlotLocation domain = {.cell_domain=&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *owned = (XrtManagedHeader *)&value->managed;
    if (!cell->value || xr_signed_rc_read(&cell->managed.references) <= 0) status = XRT_MANAGED_ARGUMENT;
    else if (!xrt_managed_retain(owned)) status = XRT_MANAGED_REFCOUNT;
    else {
        XrtManagedHeader *old = cell->value;
        cell->value = owned;
        xrt_managed_drop(old);
    }
    xrt_managed_domain_leave(domain);
    return status;
}
static XrtManagedStatus map_cell_preflight(void *context, XrtPlaceAction action) {
    XrtMapCell *cell = context;
    if (!xrt_managed_domain_held((XrtManagedSlotLocation){.cell_domain=&cell->managed}) || !cell->value ||
        action == XRT_PLACE_MOVE_FROM ||
        (action == XRT_PLACE_REPLACE && xr_signed_rc_read(&cell->managed.references) <= 0))
        return XRT_MANAGED_ARGUMENT;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_external(XrtMapCell *cell, XrtExternalOwner *empty) {
    if (!cell || !empty || empty->owner || empty->busy || empty->preflight || empty->context || empty->cell_domain)
        return XRT_MANAGED_ARGUMENT;
    *empty = (XrtExternalOwner){.owner=&cell->value, .preflight=map_cell_preflight,
        .context=cell, .cell_domain=&cell->managed};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_update_exclusive(XrtMapCell *cell, XrtManagedFrame *frame,
    size_t workspace, const XrtBackingTypes *types, const XrtMapUpdate *update, bool *removed) {
    XrtExternalOwner binding = {0};
    XrtManagedStatus status = xrt_map_cell_external(cell, &binding);
    return status == XRT_MANAGED_OK ? xrt_map_update_place(
        (XrtPlace){.external=&binding, .nulls=XRT_PLACE_NONNULL}, frame, workspace, types, update, removed) : status;
}
