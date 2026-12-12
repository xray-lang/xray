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
    (void)context;
    NativeAtomicCell *cell = (NativeAtomicCell *)owner;
    if (xrt_value_kind_is_atomic(cell->kind)) xrt_runtime_shared_sync_remove(sizeof(*cell));
}
static void atomic_cell_finish(void *context) {
    (void)context;
}

static const XrtRuntimeTypeSpec atomic_cell_spec = {
    .fixed_size = sizeof(NativeAtomicCell), .alignment = _Alignof(NativeAtomicCell),
    .capacity_offset = SIZE_MAX, .drop_payload = atomic_cell_drop
};

typedef struct NativeOnceGate {
    NativeAtomicCell cell;
    XrtChannelPair ends;
} NativeOnceGate;

static void native_once_gate_drop(XrtManagedHeader *owner, void *context) {
    (void)context;
    NativeOnceGate *gate = (NativeOnceGate *)owner;
    xrt_managed_drop(gate->ends.receiver);
    xrt_managed_drop(gate->ends.sender);
    if (gate->cell.kind == XRT_VALUE_ATOMIC_BOOL) xrt_runtime_shared_sync_remove(sizeof(*gate));
}

static const XrtRuntimeTypeSpec native_once_gate_spec = {
    .fixed_size=sizeof(NativeOnceGate), .alignment=_Alignof(NativeOnceGate),
    .capacity_offset=SIZE_MAX, .drop_payload=native_once_gate_drop
};

static bool atomic_cell_matches(const XrtManagedHeader *owner, XrtValueKind kind) {
    return xrt_value_kind_is_atomic(kind) && xrt_managed_layout_matches_static(owner, &atomic_cell_spec) &&
        ((const NativeAtomicCell *)owner)->kind == kind;
}

static bool native_once_gate_matches(const XrtManagedHeader *owner) {
    return xrt_managed_layout_matches_static(owner, &native_once_gate_spec) &&
        ((const NativeOnceGate *)owner)->cell.kind == XRT_VALUE_ATOMIC_BOOL;
}

XR_FUNC bool xrt_native_atomic_matches(const XrtManagedHeader *owner, XrtValueKind kind) {
    return atomic_cell_matches(owner, kind) || (kind == XRT_VALUE_ATOMIC_BOOL && native_once_gate_matches(owner));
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
    atomic_init(&cell->bits, initial->bits);
    /* Providers may guarantee lock freedom only for particular addresses;
     * every supported host gives it for an aligned 64-bit cell. A pending
     * cell has kind zero until the provider permits publication. Its
     * destructor uses the initialized kind to balance this allocation. */
    XRT_PROVEN(atomic_is_lock_free(&cell->bits), "atomic cells are lock free on supported hosts");
    cell->kind = initial->kind;
    xrt_runtime_shared_sync_add(sizeof(*cell));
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

static void native_once_gate_return(NativeOnceGate *gate) {
    const XrtValuePlan *plan = xrt_channel_endpoint_i64_plan(gate->ends.sender, XRT_VALUE_SENDER_I64);
    const int64_t token = 1;
    XrtChannelResult sent = XRT_CHANNEL_FULL;
    XR_CHECK(xrt_channel_try_send(gate->ends.sender, plan, &token, &sent) == XRT_MANAGED_OK &&
        sent == XRT_CHANNEL_SENT, "the private Once gate returns its only token");
}

XRAY_API bool xrt_native_atomic_bool_load(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!xr_atomic_read_order(order) || !xrt_native_atomic_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    return atomic_load_explicit(&((NativeAtomicCell *)owner)->bits,xr_atomic_success_order(order)) != 0;
}
XRAY_API void xrt_native_atomic_bool_store(XrtManagedHeader *owner, bool value, uint32_t order, uint32_t source) {
    if (atomic_cell_matches(owner, XRT_VALUE_ATOMIC_BOOL) && xr_atomic_write_order(order)) {
        atomic_store_explicit(&((NativeAtomicCell *)owner)->bits, value, xr_atomic_success_order(order));
        return;
    }
    XRT_PROVEN(!value && order == XR_ORDER_RELEASE && native_once_gate_matches(owner),
        "any other Bool store releases a Once gate");
    NativeOnceGate *gate = (NativeOnceGate *)owner;
    bool held = atomic_exchange_explicit(&gate->cell.bits, 0, memory_order_release) != 0;
    XRT_PROVEN(held, "only the holder of a Once gate releases it");
    (void)held; (void)source;
    native_once_gate_return(gate);
}
XRAY_API bool xrt_native_atomic_bool_swap(XrtManagedHeader *owner, bool value, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(order > XR_ORDER_SEQ_CST || !atomic_cell_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    return atomic_exchange_explicit(&((NativeAtomicCell *)owner)->bits,value,xr_atomic_success_order(order)) != 0;
}
XRAY_API bool xrt_native_atomic_bool_toggle(XrtManagedHeader *owner, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(order > XR_ORDER_SEQ_CST || !atomic_cell_matches(owner,XRT_VALUE_ATOMIC_BOOL)),
        "atomic operands are proven by the verifier");
    return atomic_fetch_xor_explicit(&((NativeAtomicCell *)owner)->bits,UINT64_C(1),xr_atomic_success_order(order)) != 0;
}
XRAY_API bool xrt_native_atomic_compare_exchange(XrtManagedHeader *owner, XrtValueKind kind, uint64_t *expected,
    uint64_t desired, uint32_t order, uint32_t source) {
    (void)source;
    XRT_PROVEN(!(!expected || order > XR_ORDER_SEQ_CST || !atomic_cell_matches(owner,kind) ||
    (kind == XRT_VALUE_ATOMIC_BOOL && (*expected > 1 || desired > 1))),
        "atomic operands are proven by the verifier");
    return atomic_compare_exchange_strong_explicit(&((NativeAtomicCell *)owner)->bits,expected,desired,
        xr_atomic_success_order(order),xr_atomic_failure_order(order));
}

typedef struct NativeOnceInit {
    const XrtChannelTypes *types;
    XrtValuePlan *element;
    uint32_t source;
} NativeOnceInit;

static XrtManagedStatus native_once_initialize(XrtManagedHeader *owner, void *data) {
    const NativeOnceInit *init = data;
    NativeOnceGate *gate = (NativeOnceGate *)owner;
    atomic_init(&gate->cell.bits, 0);
    gate->cell.kind = 0;
    gate->ends = (XrtChannelPair){0};
    XRT_PROVEN(atomic_is_lock_free(&gate->cell.bits), "supported hosts keep a word-sized atomic lock free");
    XrtManagedStatus status = xrt_channel_new(init->types, init->element, 1, init->source, &gate->ends);
    if (status == XRT_MANAGED_OK) status = xrt_managed_publish(init->types->billing, gate->ends.sender);
    if (status == XRT_MANAGED_OK) status = xrt_managed_publish(init->types->billing, gate->ends.receiver);
    if (status != XRT_MANAGED_OK) return status;
    gate->cell.kind = XRT_VALUE_ATOMIC_BOOL;
    xrt_runtime_shared_sync_add(sizeof(*gate));
    native_once_gate_return(gate);
    return XRT_MANAGED_OK;
}

XRAY_API XrtManagedHeader *xrt_native_once_gate_new(uint32_t source) {
    NativeOnceInit init = {.source=source};
    XrtManagedStatus status = xrt_native_values_channel_i64(xrt_value_root_current(source), &init.types, &init.element);
    XrtRuntimeTypePlan *plan = NULL;
    XrtManagedOps *ops = NULL;
    XrtManagedHeader *made = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_runtime_type_plan_new_synchronized(init.types->billing, &native_once_gate_spec, &plan);
    if (status == XRT_MANAGED_OK) status = xrt_managed_ops_bind(init.types->billing, plan, &ops);
    if (status == XRT_MANAGED_OK) {
        XrtManagedSlotConstruction construct = {.initialize=native_once_initialize,.finish=atomic_cell_finish,.context=&init};
        status = xrt_managed_construct(ops, sizeof(NativeOnceGate), &construct, &made);
    }
    xrt_managed_ops_drop(ops);
    xrt_runtime_type_plan_drop(plan);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return NULL;
    }
    return made;
}

static void native_once_take(NativeOnceGate *gate, int64_t token) {
    XR_CHECK(token == 1 && !atomic_exchange_explicit(&gate->cell.bits, 1, memory_order_acq_rel),
        "only the receipt of the one private token acquires the gate");
}

XRAY_API void xrt_native_once_gate_drop(XrtOnceGateWait *wait) {
    if (!wait || !wait->gate) return;
    XR_CHECK(native_once_gate_matches(wait->gate), "an owned Once wait keeps its exact gate");
    NativeOnceGate *gate = (NativeOnceGate *)wait->gate;
    if (wait->channel.operation) {
        /* If delivery beat cancellation, the registration still owns the
         * token. A cancelled registration owns no token to return. */
        (void)xrt_channel_wait_cancel(wait->channel.operation);
        int64_t token = 0;
        XrtChannelResult outcome = XRT_CHANNEL_EMPTY;
        XR_CHECK(xrt_channel_once_recv_take(&wait->channel, &token, &outcome) == XRT_MANAGED_OK,
            "the abandoned Once wait retires its settled receive");
        if (outcome == XRT_CHANNEL_VALUE) {
            XR_CHECK(token == 1, "the abandoned receive owns this gate's token");
            native_once_gate_return(gate);
        } else XR_CHECK(outcome == XRT_CHANNEL_CANCELLED, "a private Once wait is delivered or cancelled");
    }
    *wait = (XrtOnceGateWait){0};
    xrt_managed_drop(&gate->cell.header);
}

XRAY_API bool xrt_native_once_gate_acquire(XrtManagedHeader *owner, XrtOnceGateWait *empty, uint32_t source) {
    XrtScheduler *scheduler = xrt_execution_tasks();
    XRT_PROVEN(native_once_gate_matches(owner) && scheduler &&
        empty && !empty->gate && !empty->channel.operation && !empty->channel.ready,
        "a Once acquisition runs inside an execution on its gate into an empty wait");
    XrtBillingOwner *billing = scheduler->billing;
    XrtManagedStatus status = billing ? XRT_MANAGED_OK : xrt_native_values_prepare(scheduler->values, &billing);
    if (status != XRT_MANAGED_OK) {
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return true;
    }
    XRT_PROVEN(owner->ops->billing == billing, "a Once gate is acquired inside the execution that made it");
    if (xrt_native_task_checkpoint_status(source)) return true;
    NativeOnceGate *gate = (NativeOnceGate *)owner;
    const XrtValuePlan *plan = xrt_channel_endpoint_i64_plan(gate->ends.receiver, XRT_VALUE_RECEIVER_I64);
    XrtChannelResult outcome = XRT_CHANNEL_EMPTY;
    int64_t token = 0;
    XR_CHECK(xrt_channel_try_recv(gate->ends.receiver, plan, &token, &outcome) == XRT_MANAGED_OK,
        "the authenticated gate keeps its receive endpoint alive");
    if (outcome == XRT_CHANNEL_VALUE) {
        native_once_take(gate, token);
        return true;
    }
    XR_CHECK(outcome == XRT_CHANNEL_EMPTY, "a private Once gate cannot close during acquisition");
    if (!xrt_managed_retain(owner)) {
        (void)xrt_fail_managed(xrt_exec_current(), XRT_MANAGED_REFCOUNT, source);
        return true;
    }
    empty->gate = owner;
    status = scheduler->core ? XRT_MANAGED_OK : xrt_sched_init(scheduler);
    if (status == XRT_MANAGED_OK)
        status = xrt_channel_once_recv_begin(scheduler, gate->ends.receiver, &empty->channel, &token, &outcome);
    if (status != XRT_MANAGED_OK) {
        xrt_native_once_gate_drop(empty);
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return true;
    }
    if (empty->channel.ready) return false;
    XR_CHECK(outcome == XRT_CHANNEL_VALUE, "the private channel only yields its token");
    native_once_take(gate, token);
    xrt_native_once_gate_drop(empty);
    return true;
}

XRAY_API bool xrt_native_once_gate_finish(XrtOnceGateWait *wait, XrtTaskResult result, uint32_t source) {
    XRT_PROVEN(wait && native_once_gate_matches(wait->gate) && wait->channel.operation && wait->channel.ready,
        "a Once acquisition resumes its own settled wait");
    if (result.kind != XRT_TASK_VALUE || result.failure) {
        xrt_native_once_gate_drop(wait);
        uint8_t status = xrt_native_task_result_status(result, source);
        XRT_PROVEN(status != 0, "a Once wait resumes with its token or with a failure");
        (void)status;
        return true;
    }
    int64_t token = 0;
    XrtChannelResult outcome = XRT_CHANNEL_EMPTY;
    XR_CHECK(xrt_channel_once_recv_take(&wait->channel, &token, &outcome) == XRT_MANAGED_OK &&
        outcome == XRT_CHANNEL_VALUE, "only a delivered token resumes a successful Once acquisition");
    native_once_take((NativeOnceGate *)wait->gate, token);
    xrt_native_once_gate_drop(wait);
    return false;
}
