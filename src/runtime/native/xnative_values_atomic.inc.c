/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_values_atomic.inc.c - Shared lock-free atomic integer cells
 */
typedef struct NativeAtomicI64 {
    XrtManagedHeader header;
    _Atomic(uint64_t) bits;
} NativeAtomicI64;

/* The distinct lifecycle function identifies this scalar object layout when
 * a value crosses an untyped managed frame or module slot. */
static void atomic_i64_drop(XrtManagedHeader *owner, void *context) {
    (void)owner;
    (void)context;
}
static void atomic_i64_finish(void *context) {
    (void)context;
}

static const XrtRuntimeTypeSpec atomic_i64_spec = {
    .fixed_size = sizeof(NativeAtomicI64), .alignment = _Alignof(NativeAtomicI64), .capacity_offset = SIZE_MAX, .drop_payload = atomic_i64_drop
};

XR_FUNC bool xrt_native_atomic_i64_matches(const XrtManagedHeader *owner) {
    return xrt_managed_layout_matches_static(owner, &atomic_i64_spec);
}

static XrtManagedStatus atomic_i64_initialize(XrtManagedHeader *owner, void *context) {
    NativeAtomicI64 *cell = (NativeAtomicI64 *)owner;
    atomic_init(&cell->bits, *(uint64_t *)context);
    return atomic_is_lock_free(&cell->bits) ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}

XRAY_API void xrt_native_atomic_i64_new(XrtManagedFrame *frame, size_t slot, int64_t value, uint32_t source) {
    struct XrtNativeValues *values = native_values(source);
    XrtManagedStatus status = XRT_MANAGED_OK;
    if (!values->atomic_i64_ops) {
        XrtRuntimeTypePlan *plan = NULL;
        status = xrt_runtime_type_plan_new(values->billing, &atomic_i64_spec, &plan);
        if (status == XRT_MANAGED_OK)
            status = xrt_managed_ops_bind(values->billing, plan, &values->atomic_i64_ops);
        if (plan) xrt_runtime_type_plan_drop(plan);
    }
    uint64_t bits = (uint64_t)value;
    XrtManagedSlotConstruction init = {.initialize=atomic_i64_initialize, .finish=atomic_i64_finish, .context=&bits};
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_slot_construct(frame, slot, values->atomic_i64_ops, sizeof(NativeAtomicI64), &init);
    if (status != XRT_MANAGED_OK) xrt_native_managed_failure(status, source);
}

XRAY_API int64_t xrt_native_atomic_i64_load(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    if (!xr_atomic_read_order(order) || !xrt_native_atomic_i64_matches(owner)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    NativeAtomicI64 *cell = (NativeAtomicI64 *)owner;
    uint64_t bits = atomic_load_explicit(&cell->bits, xr_atomic_success_order(order));
    int64_t value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

XRAY_API void xrt_native_atomic_i64_store(XrtManagedHeader *owner, int64_t value, uint32_t order, uint32_t source) {
    if (!xr_atomic_write_order(order) || !xrt_native_atomic_i64_matches(owner)) xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    NativeAtomicI64 *cell = (NativeAtomicI64 *)owner;
    atomic_store_explicit(&cell->bits, (uint64_t)value, xr_atomic_success_order(order));
}

XRAY_API int64_t xrt_native_atomic_i64_rmw(XrtManagedHeader *owner, int64_t operand, XrtAtomicI64Rmw op,
    uint32_t order, uint32_t source) {
    if (order > XR_ORDER_SEQ_CST || !xrt_native_atomic_i64_matches(owner))
        xrt_native_managed_failure(XRT_MANAGED_ARGUMENT, source);
    NativeAtomicI64 *cell = (NativeAtomicI64 *)owner;
    memory_order ordering = xr_atomic_success_order(order);
    uint64_t previous;
    switch (op) {
    case XRT_ATOMIC_I64_ADD: previous = atomic_fetch_add_explicit(&cell->bits,(uint64_t)operand,ordering); break;
    case XRT_ATOMIC_I64_SUB: previous = atomic_fetch_sub_explicit(&cell->bits,(uint64_t)operand,ordering); break;
    case XRT_ATOMIC_I64_EXCHANGE: previous = atomic_exchange_explicit(&cell->bits,(uint64_t)operand,ordering); break;
    default: xrt_native_managed_failure(XRT_MANAGED_ARGUMENT,source);
    }
    int64_t value;
    memcpy(&value, &previous, sizeof(value));
    return value;
}
