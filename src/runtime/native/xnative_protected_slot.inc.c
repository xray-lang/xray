/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * The receiver binds the opaque Sync class plan to the scalar backing.
 * Read and write claims pin that backing for the full lifetime of the loan.
 */
typedef struct XrtProtectedI64 {
    XrtManagedHeader managed;
    _Atomic(uint32_t) claims;
    int64_t value;
} XrtProtectedI64;

static XrtManagedStatus protected_i64_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    const XrtRuntimeTypeSpec physical = {.fixed_size=sizeof(XrtProtectedI64), .alignment=alignof(XrtProtectedI64),
        .capacity_offset=SIZE_MAX, .code=identity};
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(billing, &physical, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}
static bool protected_i64_storage(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = NULL;
    if (xrt_managed_ops_producer_borrow(ops, class_plan_retain, class_plan_drop, &spec) != XRT_MANAGED_OK)
        return false;
    const XrtValuePlan *plan = spec->code.context;
    return plan && plan->view.class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE &&
        spec->fixed_size == sizeof(XrtProtectedI64) && spec->alignment == alignof(XrtProtectedI64) &&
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
    status = xrt_managed_slot_commit(frame, slot);
    if (status != XRT_MANAGED_OK)
        XR_CHECK(xrt_managed_slot_abort(frame, slot) == XRT_MANAGED_OK, "the factory owns its pending slot");
    return status;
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
