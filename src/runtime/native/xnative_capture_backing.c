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
#include "xnative_status.h"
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
    const XrtRuntimeTypeSpec *physical = xrt_managed_producer_spec(owner, json_environment_plan_retain,
        environment_plan_drop);
    XR_CHECK(physical, "the child selector belongs to the JSON environment producer");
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
    XRT_PROVEN(count && !(sizeof(XrtManagedHeader) % shape->alignment),
        "a JSON environment has owner lanes and a header-compatible alignment");
    /* The merge fills offsets, so it runs outside the proof. */
    bool merged = json_environment_offsets(shape, count, offsets, NULL);
    XRT_PROVEN(merged, "the JSON lanes and fixed owners fill exactly the counted children");
    (void)merged;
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
    XRT_PROVEN(billing && plan && empty && !*empty, "a capture type has a billing owner, plan and empty output");
    XrtValuePlanSpec shape, payload;
    XrtManagedStatus status = xrt_value_plan_view(plan, &shape);
    if (status != XRT_MANAGED_OK) return status;
    payload = shape;
    if (shape.kind == XRT_VALUE_CELL) {
        status = xrt_value_plan_view(shape.element, &payload);
        if (status != XRT_MANAGED_OK) return status;
        XRT_PROVEN(payload.kind == XRT_VALUE_I64 || payload.kind == XRT_VALUE_MAP_STRING_I64,
            "compiled Cells hold an I64 or a Map");
    } else XRT_PROVEN(shape.kind == XRT_VALUE_ENVIRONMENT, "capture types describe an environment or a Cell");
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
static XrtManagedStatus capture_prepare(const XrtCaptureType *type, XrtManagedHeader **empty,
    XrtManagedPending *pending) {
    XRT_PROVEN(empty && !*empty, "a capture is created into an empty output");
    return xrt_managed_prepare(type->ops, type->object_bytes, pending);
}
static XrtManagedStatus capture_finish(XrtManagedPending *pending, XrtManagedStatus status, XrtManagedHeader **empty) {
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(pending, empty);
    if (status != XRT_MANAGED_OK) xrt_managed_abort(pending);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_environment_create(
    const XrtCaptureType *type, const void *captures, XrtManagedHeader **empty) {
    XRT_PROVEN(type && type->shape.kind == XRT_VALUE_ENVIRONMENT &&
        (!type->payload.size || (captures && (uintptr_t)captures % type->payload.alignment == 0)),
        "an environment is created from its own type and aligned captures");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = capture_prepare(type, empty, &pending);
    if (status != XRT_MANAGED_OK) return status;
    status = xrt_value_copy_empty(type->plan, captures, pending.value + 1);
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
            memcpy(&atomic, (const unsigned char *)(pending.value + 1) + capture.offset, sizeof(atomic));
            XRT_PROVEN(xrt_native_atomic_matches(atomic, XRT_VALUE_ATOMIC_I64),
                "an Atomic capture holds a retained i64 cell");
            xrt_native_atomic_i64_publish(atomic);
        }
    }
    return capture_finish(&pending, status, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_environment_borrow(const XrtCaptureType *type,
    const XrtManagedHeader *owner, XrtEnvironmentBorrow *empty) {
    XRT_PROVEN(type && type->shape.kind == XRT_VALUE_ENVIRONMENT && owner && owner->ops == type->ops &&
        empty && !empty->owner && !empty->plan && !empty->payload, "an environment borrow names its own type");
    *empty = (XrtEnvironmentBorrow){owner, type->plan, owner + 1};
    return XRT_MANAGED_OK;
}
XR_UNUSED static bool environment_physical_valid(const XrtRuntimeTypeSpec *physical, const XrtValuePlanSpec *shape,
    bool conditional) {
    size_t alignment = shape->alignment > alignof(XrtManagedHeader) ? shape->alignment : alignof(XrtManagedHeader);
    if (shape->kind != XRT_VALUE_ENVIRONMENT || shape->dynamic_owners != conditional ||
        shape->size > SIZE_MAX - sizeof(XrtManagedHeader) ||
        physical->fixed_size != sizeof(XrtManagedHeader) + shape->size || physical->alignment != alignment ||
        physical->capacity_offset != SIZE_MAX || physical->stride || physical->drop_payload || physical->thaw_payload ||
        physical->tail_child_count || (physical->child_count && !physical->child_offsets)) return false;
    if (conditional) return json_environment_offsets(shape, physical->child_count, NULL, physical->child_offsets);
    if (physical->child_count != shape->owned_count) return false;
    for (size_t i = 0; i < shape->owned_count; ++i)
        if (physical->child_offsets[i] != sizeof(XrtManagedHeader) + shape->owned_offsets[i]) return false;
    return true;
}
/* An escaping function value owns only an environment this factory
 * published, so its producer and physical layout follow from its plan. */
XR_FUNCDEF XrtManagedStatus xrt_environment_borrow_owned(const XrtManagedHeader *owner,
    XrtEnvironmentBorrow *empty) {
    XRT_PROVEN(empty && !empty->owner && !empty->plan && !empty->payload, "an environment borrow fills an empty view");
    const XrtRuntimeTypeSpec *physical = xrt_managed_producer_spec(owner, environment_plan_retain, environment_plan_drop);
    const bool conditional = physical == NULL;
    if (conditional) physical = xrt_managed_producer_spec(owner, json_environment_plan_retain, environment_plan_drop);
    XRT_PROVEN(physical, "function values own environments");
    const XrtValuePlan *plan = physical->code.context;
    XrtValuePlanSpec shape;
    XrtManagedStatus status = xrt_value_plan_view(plan, &shape);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(environment_physical_valid(physical, &shape, conditional), "an environment owner matches its plan");
    *empty = (XrtEnvironmentBorrow){owner, plan, owner + 1};
    return XRT_MANAGED_OK;
}
/* The caller has admitted the complete typed binding, including its immutable
 * backend entry and code lifetime. Storage validation cannot authenticate an
 * opaque foreign entry or infer signature identity from a plan address. */
XR_FUNCDEF bool xrt_function_value_valid(const XrtValuePlanSpec *spec, const void *value) {
    XrtFunction function;
    memcpy(&function, value, sizeof(function));
    if (!function.entry) return false;
    /* A function without captures has no environment of its own. One that
     * reads module state names that state, which outlives its slots. */
    if (!function.owner) return !(spec->signature.flags & XRT_VALUE_C_ABI) || !function.environment;
    XrtEnvironmentBorrow environment = {0};
    if (xrt_environment_borrow_owned(function.owner, &environment) != XRT_MANAGED_OK) return false;
    XrtValuePlanSpec shape, signature;
    return function.environment == (uintptr_t)environment.payload &&
        xrt_value_plan_view(environment.plan, &shape) == XRT_MANAGED_OK &&
        xrt_value_plan_view(shape.entry.signature, &signature) == XRT_MANAGED_OK &&
        signature.kind == XRT_VALUE_FUNCTION;
}
XR_FUNCDEF XrtManagedStatus xrt_environment_capture_borrow(const XrtEnvironmentBorrow *environment,
    size_t index, const XrtValuePlan **empty_type, const void **empty_payload) {
    XRT_PROVEN(environment && environment->owner && environment->plan && environment->payload &&
        empty_type && !*empty_type && empty_payload && !*empty_payload, "a capture borrow has a live view and empty outputs");
    XrtValuePlanSpec shape;
    XrtManagedStatus status = xrt_value_plan_view(environment->plan, &shape);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(shape.kind == XRT_VALUE_ENVIRONMENT, "a capture borrow views an environment");
    if (index >= shape.capture_count) return XRT_MANAGED_BOUNDS;
    *empty_type = shape.captures[index].type;
    *empty_payload = (const unsigned char *)environment->payload + shape.captures[index].offset;
    return XRT_MANAGED_OK;
}
XR_UNUSED static bool cell_type(const XrtCaptureType *type, XrtValueKind kind) {
    return type && type->shape.kind == XRT_VALUE_CELL && type->payload.kind == kind;
}
XR_FUNCDEF XrtManagedStatus xrt_i64_cell_create(
    const XrtCaptureType *type, int64_t initial, XrtManagedHeader **empty) {
    XRT_PROVEN(cell_type(type, XRT_VALUE_I64), "an I64 Cell is created from its own type");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = capture_prepare(type, empty, &pending);
    if (status != XRT_MANAGED_OK) return status;
    ((XrtI64Cell *)pending.value)->value = initial;
    return capture_finish(&pending, XRT_MANAGED_OK, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_create(
    const XrtCaptureType *type, const XrtMapBacking *initial, XrtManagedHeader **empty) {
    XRT_PROVEN(cell_type(type, XRT_VALUE_MAP_STRING_I64) && initial, "a Map Cell is created from its own type and a Map");
    XrtManagedPending pending = {0};
    XrtManagedStatus status = capture_prepare(type, empty, &pending);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *owned = (XrtManagedHeader *)&initial->managed;
    if (!xrt_managed_retain(owned)) return capture_finish(&pending, XRT_MANAGED_REFCOUNT, empty);
    ((XrtMapCell *)pending.value)->value = owned;
    return capture_finish(&pending, XRT_MANAGED_OK, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_i64_cell_read(const XrtI64Cell *cell, int64_t *output) {
    XRT_PROVEN(cell && output, "a Cell read has a Cell and destination");
    XrtManagedSlotLocation domain = {.cell_domain=(XrtManagedHeader *)&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    *output = cell->value;
    xrt_managed_domain_leave(domain);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_borrow(const XrtMapCell *cell, const XrtMapBacking **empty) {
    XRT_PROVEN(cell && empty && !*empty, "a Cell borrow has a Cell and an empty destination");
    XrtManagedSlotLocation domain = {.cell_domain=(XrtManagedHeader *)&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(cell->value, "a Map Cell always holds a Map");
    *empty = (const XrtMapBacking *)cell->value;
    xrt_managed_domain_leave(domain);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_read_copy(const XrtMapCell *cell, XrtManagedHeader **empty) {
    XRT_PROVEN(cell && empty && !*empty, "a Cell copy has a Cell and an empty destination");
    XrtManagedSlotLocation domain = {.cell_domain=(XrtManagedHeader *)&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    XRT_PROVEN(cell->value, "a Map Cell always holds a Map");
    if (!xrt_managed_retain(cell->value)) status = XRT_MANAGED_REFCOUNT;
    else *empty = cell->value;
    xrt_managed_domain_leave(domain);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_i64_cell_write_exclusive(XrtI64Cell *cell, int64_t value) {
    XRT_PROVEN(cell, "a Cell write has a Cell");
    XrtManagedSlotLocation domain = {.cell_domain=&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    cell->value = value;
    xrt_managed_domain_leave(domain);
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_write_exclusive(XrtMapCell *cell, const XrtMapBacking *value) {
    XRT_PROVEN(cell && value, "a Cell write has a Cell and a Map");
    XrtManagedSlotLocation domain = {.cell_domain=&cell->managed};
    XrtManagedStatus status = xrt_managed_domain_enter(domain);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *owned = (XrtManagedHeader *)&value->managed;
    /* Closures are not Sendable, so no other task can share a Map Cell. */
    XRT_PROVEN(cell->value && xr_signed_rc_read(&cell->managed.references) > 0, "a written Map Cell is unshared");
    if (!xrt_managed_retain(owned)) status = XRT_MANAGED_REFCOUNT;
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
    XRT_PROVEN(xrt_managed_domain_held((XrtManagedSlotLocation){.cell_domain=&cell->managed}) && cell->value &&
        action != XRT_PLACE_MOVE_FROM &&
        (action != XRT_PLACE_REPLACE || xr_signed_rc_read(&cell->managed.references) > 0),
        "compiled Cell updates hold the guard and never move from or share the Cell");
    (void)cell; (void)action;
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_external(XrtMapCell *cell, XrtExternalOwner *empty) {
    XRT_PROVEN(cell && empty && !empty->owner && !empty->busy && !empty->preflight && !empty->context &&
        !empty->cell_domain, "a Cell binding fills an empty external owner");
    *empty = (XrtExternalOwner){.owner=&cell->value, .preflight=map_cell_preflight,
        .context=cell, .cell_domain=&cell->managed};
    return XRT_MANAGED_OK;
}
XR_FUNCDEF XrtManagedStatus xrt_map_cell_update_exclusive(XrtMapCell *cell,
    const XrtBackingTypes *types, const XrtMapUpdate *update, bool *removed) {
    XrtExternalOwner binding = {0};
    XrtManagedStatus status = xrt_map_cell_external(cell, &binding);
    return status == XRT_MANAGED_OK ? xrt_map_update_place(
        (XrtPlace){.external=&binding, .nulls=XRT_PLACE_NONNULL}, types, update, removed) : status;
}
