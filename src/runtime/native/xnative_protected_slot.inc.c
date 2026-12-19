/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * The receiver binds the opaque Sync class plan to the typed backing.
 * Read and write claims pin that backing for the full lifetime of the loan.
 */
typedef struct XrtProtectedSlot {
    XrtManagedHeader managed;
    _Atomic(uint32_t) claims;
    XrtValueKind kind;
    union { int64_t scalar; XrtManagedHeader *owner; } payload;
} XrtProtectedSlot;

static bool protected_owner_kind(XrtValueKind kind) {
    return kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64;
}
static void protected_slot_drop(XrtManagedHeader *header, void *unused) {
    (void)unused;
    XrtProtectedSlot *slot = (XrtProtectedSlot *)header;
    if (protected_owner_kind(slot->kind)) xrt_managed_drop(slot->payload.owner);
}
static XrtManagedStatus protected_slot_thaw(XrtManagedHeader *header, void *unused) {
    (void)unused;
    XrtProtectedSlot *slot = (XrtProtectedSlot *)header;
    return protected_owner_kind(slot->kind) ? xrt_managed_thaw_shared(&slot->payload.owner) : XRT_MANAGED_OK;
}

static XrtManagedStatus protected_slot_bind(XrtBillingOwner *billing, XrtManagedLease identity,
    XrtManagedOps **empty) {
    const XrtRuntimeTypeSpec physical = {.fixed_size=sizeof(XrtProtectedSlot), .alignment=alignof(XrtProtectedSlot),
        .capacity_offset=SIZE_MAX, .drop_payload=protected_slot_drop, .thaw_payload=protected_slot_thaw, .code=identity};
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(billing, &physical, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(billing, plan, empty);
    xrt_runtime_type_plan_drop(plan);
    return status;
}
static bool protected_slot_storage(const XrtManagedOps *ops) {
    const XrtRuntimeTypeSpec *spec = xrt_managed_ops_producer_spec(ops, class_plan_retain, class_plan_drop);
    if (!spec) return false;
    const XrtValuePlan *plan = spec->code.context;
    return plan && plan->view.class_storage == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE &&
        spec->fixed_size == sizeof(XrtProtectedSlot) && spec->alignment == alignof(XrtProtectedSlot) &&
        spec->capacity_offset == SIZE_MAX && !spec->stride && !spec->child_count &&
        !spec->tail_child_count && spec->drop_payload == protected_slot_drop && spec->thaw_payload == protected_slot_thaw;
}
static XrtManagedStatus protected_slot_create(XrtManagedOps *ops, XrtValueKind kind, int64_t initial,
    XrtManagedHeader *payload, XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a protected slot constructor has an empty destination");
    /* The opaque storage plan is shared by multiple payload kinds. Check
     * the actual binding before treating its storage as a protected cell. */
    if (!protected_slot_storage(ops)) return XRT_MANAGED_ARGUMENT;
    if (payload && !xrt_managed_retain(payload)) return XRT_MANAGED_REFCOUNT;
    /* The cell is built in a pending allocation and placed only when complete;
     * an abort retires the payload it already owns. */
    XrtManagedPending pending = {0};
    XrtManagedStatus status = xrt_managed_prepare(ops, sizeof(XrtProtectedSlot), &pending);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(payload);
        return status;
    }
    XrtProtectedSlot *cell = (XrtProtectedSlot *)pending.value;
    atomic_init(&cell->claims, 0);
    cell->kind = kind;
    if (payload) {
        cell->payload.owner = payload;
        /* Synchronized backing is opaque to graph publication. Publish each
         * owned payload before another Task can observe it through the slot. */
        status = xrt_managed_publish(ops->billing, payload);
    } else cell->payload.scalar = initial;
    if (status == XRT_MANAGED_OK) status = xrt_managed_commit(&pending, empty);
    if (status != XRT_MANAGED_OK) xrt_managed_abort(&pending);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_protected_i64_create(XrtManagedOps *ops, int64_t initial, XrtManagedHeader **empty) {
    return protected_slot_create(ops, XRT_VALUE_I64, initial, NULL, empty);
}
XR_FUNCDEF XrtManagedStatus xrt_protected_owner_create(XrtManagedOps *ops, XrtValueKind kind,
    XrtManagedHeader *initial, XrtManagedHeader **empty) {
    bool matches = kind == XRT_VALUE_STRING ? xrt_backing_string_matches(initial) :
        kind == XRT_VALUE_ARRAY_I64 && xrt_backing_array_matches(initial, XRT_BACKING_ARRAY_I64);
    if (!matches) return XRT_MANAGED_ARGUMENT;
    return protected_slot_create(ops, kind, 0, initial, empty);
}
static XrtManagedStatus protected_slot_claim(XrtManagedHeader *owner, XrtValueKind kind, bool write) {
    if (!owner || !protected_slot_storage(owner->ops) || ((XrtProtectedSlot *)owner)->kind != kind)
        return XRT_MANAGED_ARGUMENT;
    if (!xrt_managed_retain(owner)) return XRT_MANAGED_REFCOUNT;
    XrtProtectedSlot *cell = (XrtProtectedSlot *)owner;
    uint32_t count = atomic_load_explicit(&cell->claims, memory_order_relaxed);
    while (write ? count == 0 : count < UINT32_MAX - 1u) {
        uint32_t next = write ? UINT32_MAX : count + 1u;
        if (atomic_compare_exchange_weak_explicit(&cell->claims, &count, next,
            memory_order_acquire, memory_order_relaxed)) return XRT_MANAGED_OK;
    }
    xrt_managed_drop(owner);
    return !write && count == UINT32_MAX - 1u ? XRT_MANAGED_OVERFLOW : XRT_MANAGED_ARGUMENT;
}
static void protected_slot_end_read(XrtProtectedSlot *cell) {
    uint32_t previous = atomic_fetch_sub_explicit(&cell->claims, 1u, memory_order_release);
    XR_CHECK(previous && previous != UINT32_MAX, "each live protected reader ends exactly once");
    xrt_managed_drop(&cell->managed);
}
XR_FUNCDEF XrtManagedStatus xrt_protected_owner_snapshot(XrtManagedHeader *owner, XrtValueKind kind,
    XrtManagedHeader **empty) {
    XRT_PROVEN(empty && !*empty, "a protected snapshot has an empty destination");
    if (!protected_owner_kind(kind)) return XRT_MANAGED_ARGUMENT;
    XrtManagedStatus status = protected_slot_claim(owner, kind, false);
    if (status != XRT_MANAGED_OK) return status;
    XrtProtectedSlot *cell = (XrtProtectedSlot *)owner;
    XrtManagedHeader *value = cell->payload.owner;
    if (xrt_managed_retain(value)) *empty = value;
    else status = XRT_MANAGED_REFCOUNT;
    protected_slot_end_read(cell);
    return status;
}
XR_FUNCDEF XrtManagedStatus xrt_protected_i64_begin_read(XrtManagedHeader *owner, XrtProtectedI64Read *empty) {
    XRT_PROVEN(empty && !empty->owner && !empty->value, "a protected read starts with an empty claim");
    XrtManagedStatus status = protected_slot_claim(owner, XRT_VALUE_I64, false);
    if (status == XRT_MANAGED_OK) *empty = (XrtProtectedI64Read){owner, &((XrtProtectedSlot *)owner)->payload.scalar};
    return status;
}
XR_FUNCDEF void xrt_protected_i64_end_read(XrtProtectedI64Read *read) {
    XR_CHECK(read && read->owner && read->value, "the caller owns a protected read claim");
    XrtProtectedSlot *cell = (XrtProtectedSlot *)read->owner;
    *read = (XrtProtectedI64Read){0};
    protected_slot_end_read(cell);
}
XR_FUNCDEF XrtManagedStatus xrt_protected_i64_begin_write(XrtManagedHeader *owner, XrtProtectedI64Write *empty) {
    XRT_PROVEN(empty && !empty->owner && !empty->value, "a protected write starts with an empty claim");
    XrtManagedStatus status = protected_slot_claim(owner, XRT_VALUE_I64, true);
    if (status == XRT_MANAGED_OK) *empty = (XrtProtectedI64Write){owner, &((XrtProtectedSlot *)owner)->payload.scalar};
    return status;
}
XR_FUNCDEF void xrt_protected_i64_end_write(XrtProtectedI64Write *write) {
    XR_CHECK(write && write->owner && write->value, "the caller owns a protected write claim");
    XrtProtectedSlot *cell = (XrtProtectedSlot *)write->owner;
    XR_CHECK(atomic_load_explicit(&cell->claims, memory_order_relaxed) == UINT32_MAX, "exclusive protected writer");
    atomic_store_explicit(&cell->claims, 0, memory_order_release);
    *write = (XrtProtectedI64Write){0};
    xrt_managed_drop(&cell->managed);
}
