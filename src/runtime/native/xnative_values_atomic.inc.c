/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xnative_values_atomic.inc.c - Shared lock-free atomic scalar cells
 */
#include "shared/xr_ieee_add.h"
#include "xray_native_task.h"

typedef struct NativeAtomicCell {
    XrtManagedHeader header;
    XrtValueKind kind;
    _Atomic(uint64_t) bits;
} NativeAtomicCell;

_Static_assert(_Alignof(NativeAtomicCell) >= _Alignof(_Atomic(uint64_t)) &&
    offsetof(NativeAtomicCell, bits) % _Alignof(_Atomic(uint64_t)) == 0,
    "managed atomic cell must preserve the provider's payload alignment");

/* The distinct lifecycle function identifies this scalar object layout when
 * a value crosses an untyped managed frame or module slot. */
static void atomic_cell_drop(XrtManagedHeader *owner, void *context) {
    (void)owner;
    (void)context;
}
static void atomic_cell_finish(void *context) {
    (void)context;
}

static const XrtRuntimeTypeSpec atomic_cell_spec = {
    .fixed_size = sizeof(NativeAtomicCell), .alignment = _Alignof(NativeAtomicCell),
    .capacity_offset = SIZE_MAX, .drop_payload = atomic_cell_drop
};

XR_FUNC bool xrt_native_atomic_matches(const XrtManagedHeader *owner, XrtValueKind kind) {
    return xrt_value_kind_is_atomic(kind) && xrt_managed_layout_matches_static(owner, &atomic_cell_spec) &&
        ((const NativeAtomicCell *)owner)->kind == kind;
}
XR_FUNC void xrt_native_atomic_i64_publish(XrtManagedHeader *owner) {
    XR_CHECK(xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_I64),"a published atomic argument is a retained i64 cell");
    XR_CHECK(xrt_managed_publish(owner->ops->billing,owner) == XRT_MANAGED_OK,
        "a published atomic cell still has owners");
}
typedef struct AtomicInitial {
    XrtValueKind kind;
    uint64_t bits;
} AtomicInitial;

static XrtManagedStatus atomic_cell_initialize(XrtManagedHeader *owner, void *context) {
    NativeAtomicCell *cell = (NativeAtomicCell *)owner;
    const AtomicInitial *initial = context;
    cell->kind = initial->kind;
    atomic_init(&cell->bits, initial->bits);
    /* Providers may guarantee lock freedom only for particular addresses;
     * every supported host gives it for an aligned 64-bit cell. */
    XRT_PROVEN(atomic_is_lock_free(&cell->bits), "atomic cells are lock free on supported hosts");
    return XRT_MANAGED_OK;
}

static XrtManagedStatus native_atomic_cell_ops(struct XrtNativeValues *values) {
    if (values->atomic_cell_ops) return XRT_MANAGED_OK;
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedStatus status = xrt_runtime_type_plan_new_synchronized(values->billing, &atomic_cell_spec, &plan);
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_ops_bind(values->billing, plan, &values->atomic_cell_ops);
    if (plan) xrt_runtime_type_plan_drop(plan);
    return status;
}

static XrtManagedHeader *native_atomic_new(XrtExec *exec, AtomicInitial initial, uint32_t source) {
    struct XrtNativeValues *values = native_values(exec, source);
    if (!values) return NULL;
    XrtManagedStatus status = native_atomic_cell_ops(values);
    XrtManagedSlotConstruction init = {.initialize=atomic_cell_initialize, .finish=atomic_cell_finish, .context=&initial};
    XrtManagedHeader *cell = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_managed_construct(values->atomic_cell_ops, sizeof(NativeAtomicCell), &init, &cell);
    if (status != XRT_MANAGED_OK) (void)xrt_fail_managed(exec, status, source);
    return cell;
}

static XrtManagedHeader *native_atomic_new_entry(AtomicInitial initial, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    XrtManagedHeader *cell = native_atomic_new(exec, initial, source);
    xrt_exec_bridge(exec);
    return cell;
}

XRAY_API XrtManagedHeader *xrt_native_atomic_i64_new(int64_t value, uint32_t source) {
    return native_atomic_new_entry((AtomicInitial){XRT_VALUE_ATOMIC_I64,(uint64_t)value},source);
}
XRAY_API XrtManagedHeader *xrt_native_atomic_f64_new(uint64_t bits, uint32_t source) {
    return native_atomic_new_entry((AtomicInitial){XRT_VALUE_ATOMIC_F64,bits},source);
}
XRAY_API uint64_t xrt_native_atomic_f64_load(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_read_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_F64)),
        "atomic operands are proven by the verifier");
    return atomic_load_explicit(&((NativeAtomicCell *)owner)->bits,xr_atomic_success_order(order));
}
XRAY_API void xrt_native_atomic_f64_store(XrtManagedHeader *owner, uint64_t bits, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_write_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_F64)),
        "atomic operands are proven by the verifier");
    atomic_store_explicit(&((NativeAtomicCell *)owner)->bits,bits,xr_atomic_success_order(order));
}
XRAY_API uint64_t xrt_native_atomic_f64_swap(XrtManagedHeader *owner, uint64_t bits, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(order > XR_ORDER_SEQ_CST || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_F64)),
        "atomic operands are proven by the verifier");
    return atomic_exchange_explicit(&((NativeAtomicCell *)owner)->bits,bits,xr_atomic_success_order(order));
}
XRAY_API bool xrt_native_atomic_f64_attempt(XrtManagedHeader *owner, uint64_t *observed, uint64_t operand,
    bool subtract, uint32_t order, uint32_t source) {
    XRT_PROVEN(!(!observed || order > XR_ORDER_SEQ_CST || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_F64)),
        "atomic operands are proven by the verifier");
    XrIeeeFormat format;
    XrIeeeParts left, right;
    xr_ieee_format(64,&format);
    xr_ieee_decode(64,*observed,&left);
    xr_ieee_decode(64,operand,&right);
    uint64_t desired = xr_ieee_add_parts(&format,left,right,subtract);
    if (atomic_compare_exchange_strong_explicit(&((NativeAtomicCell *)owner)->bits,observed,desired,
        xr_atomic_success_order(order),xr_atomic_failure_order(order))) return true;
    xrt_native_task_checkpoint(source);
    return false;
}
XRAY_API XrtManagedHeader *xrt_native_atomic_bool_new(bool value, uint32_t source) {
    return native_atomic_new_entry((AtomicInitial){XRT_VALUE_ATOMIC_BOOL,value},source);
}
XRAY_API int64_t xrt_native_atomic_i64_load(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_read_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_I64)),
        "atomic operands are proven by the verifier");
    NativeAtomicCell *cell = (NativeAtomicCell *)owner;
    uint64_t bits = atomic_load_explicit(&cell->bits, xr_atomic_success_order(order));
    int64_t value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}

XRAY_API void xrt_native_atomic_i64_store(XrtManagedHeader *owner, int64_t value, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_write_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_I64)),
        "atomic operands are proven by the verifier");
    NativeAtomicCell *cell = (NativeAtomicCell *)owner;
    atomic_store_explicit(&cell->bits, (uint64_t)value, xr_atomic_success_order(order));
}

XRAY_API int64_t xrt_native_atomic_i64_rmw(XrtManagedHeader *owner, int64_t operand, XrtAtomicI64Rmw op,
    uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(order > XR_ORDER_SEQ_CST || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_I64)),
        "atomic operands are proven by the verifier");
    NativeAtomicCell *cell = (NativeAtomicCell *)owner;
    memory_order ordering = xr_atomic_success_order(order);
    uint64_t previous;
    switch (op) {
    case XRT_ATOMIC_I64_ADD: previous = atomic_fetch_add_explicit(&cell->bits,(uint64_t)operand,ordering); break;
    case XRT_ATOMIC_I64_SUB: previous = atomic_fetch_sub_explicit(&cell->bits,(uint64_t)operand,ordering); break;
    case XRT_ATOMIC_I64_EXCHANGE: previous = atomic_exchange_explicit(&cell->bits,(uint64_t)operand,ordering); break;
    default: XR_UNREACHABLE();
    }
    int64_t value;
    memcpy(&value, &previous, sizeof(value));
    return value;
}

XRAY_API bool xrt_native_atomic_bool_load(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_read_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    return atomic_load_explicit(&((NativeAtomicCell *)owner)->bits,xr_atomic_success_order(order)) != 0;
}
XRAY_API void xrt_native_atomic_bool_store(XrtManagedHeader *owner, bool value, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_write_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    atomic_store_explicit(&((NativeAtomicCell *)owner)->bits,value,xr_atomic_success_order(order));
}
XRAY_API bool xrt_native_atomic_bool_swap(XrtManagedHeader *owner, bool value, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(order > XR_ORDER_SEQ_CST || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    return atomic_exchange_explicit(&((NativeAtomicCell *)owner)->bits,value,xr_atomic_success_order(order)) != 0;
}
XRAY_API bool xrt_native_atomic_bool_toggle(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(order > XR_ORDER_SEQ_CST || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    return atomic_fetch_xor_explicit(&((NativeAtomicCell *)owner)->bits,UINT64_C(1),xr_atomic_success_order(order)) != 0;
}
XRAY_API bool xrt_native_atomic_compare_exchange(XrtManagedHeader *owner, XrtValueKind kind, uint64_t *expected,
    uint64_t desired, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!expected || order > XR_ORDER_SEQ_CST || !xrt_native_atomic_matches(owner,kind) ||
    (kind == XRT_VALUE_ATOMIC_BOOL && (*expected > 1 || desired > 1))),
        "atomic operands are proven by the verifier");
    return atomic_compare_exchange_strong_explicit(&((NativeAtomicCell *)owner)->bits,expected,desired,
        xr_atomic_success_order(order),xr_atomic_failure_order(order));
}
