/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc.c - Scalar register interpreter with movable, indexed frames.
 *
 * KEY CONCEPT:
 *   VM calls stay in one C dispatch loop. Frame and register locations are
 *   indices; no pointer into either growing array survives a call.
 */

#include "xrbc_internal.h"
#include "shared/xr_text_kernel.h"
#include "xrbc_process.h"
#include "xrbc_ctfe.h"
#include "xrbc_value_code.h"
#include "xrbc_code_owner.h"
#include "lir/xlir_string.h"
#include "lir/xlir_map.h"
#include "lir/xlir_callable.h"
#include "lir/xlir_pod.h"
#include "base/xchecks.h"
#include "shared/xr_atomic_order.h"
#include "base/xmalloc.h"
#include "base/xsigned_rc.h"
#include "runtime/native/xnative_values.h"
#include "runtime/native/xnative_task.h"
#include "runtime/native/xnative_stack.h"
#include "runtime/native/xnative_status.h"
#include "xray_native_channel.h"
#include "xray_native_iterator.h"
#include "xray_native_resolve.h"
#include "xray_native_pipe.h"
#include "runtime/native/xnative_connect.h"
#include "runtime/native/xnative_net_listener.h"
#include "runtime/native/xnative_net_read.h"
#include "runtime/native/xnative_host_process.h"
#ifdef XR_PRODUCT_NET_TLS
#include "runtime/native/xnative_tls_native.h"
#endif
#include "runtime/native/xnative_buffer_storage.h"
#include "base/xplatform.h"
#include "runtime/native/xnative_channel.h"
#include "runtime/native/xnative_capture_backing.h"
#include "runtime/native/xnative_array_slice.h"
#include "runtime/native/xnative_class_array.h"
#include "runtime/native/xnative_host_file.h"
#include "runtime/native/xnative_host_nullable.h"
#include "runtime/native/xnative_host_stat.h"
#include "runtime/native/xnative_host_io.h"
#include "lir/xlir_view.h"
#include "runtime/native/xnative_module_state.h"
#include "runtime/native/xnative_value_image.h"
#include "shared/xnative_host_leaf.h"
#include "shared/xr_value_format_core.h"
#include <float.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(_M_FP_FAST) || defined(__FAST_MATH__) || \
    (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)
#error HARDWARE_F64_REQUIRES_NONFAST_FLOATING_POINT_MODE
#endif
XR_STATIC_ASSERT(CHAR_BIT == 8 && sizeof(double) == 8 && sizeof(uint64_t) == 8 && FLT_RADIX == 2 &&
    DBL_MANT_DIG == 53 && DBL_MIN_EXP == -1021 && DBL_MAX_EXP == 1024,
    "The register interpreter requires binary64 double");

/* The interpreter returns this, only to xr_rbc_dispatch, when it leaves with
 * a failure pending on the execution. */
/* Private sentinels past the public statuses: the guarded dispatch request
 * sits at the first free value, the pending failure at the second. */
static const XrRbcStatus rbc_failure_pending = (XrRbcStatus)(XR_RBC_CLEANUP_DOUBLE_FAILURE + 2);

/* Each records a failure on the running execution and returns the pending
 * status for the interpreter to leave with. */
static XrRbcStatus rbc_fail_managed(XrtManagedStatus status, uint32_t source) {
    (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return rbc_failure_pending;
}
/* A checked call's fault word carries its status and, above it, its site. */
static XrRbcStatus rbc_fail_managed_call(uint64_t fault, uint32_t call_site) {
    uint32_t status = (uint32_t)fault, site = (uint32_t)(fault >> 32);
    XR_CHECK(status > XRT_MANAGED_OK && status <= XRT_MANAGED_DEADLOCK,
        "the checked call reports a valid managed status");
    return rbc_fail_managed((XrtManagedStatus)status, site ? site : call_site);
}
static XrRbcStatus rbc_fail_typed(uint32_t code, uint32_t source) {
    (void)xrt_fail_typed(xrt_exec_current(), code, source);
    return rbc_failure_pending;
}
static XrRbcStatus rbc_fail_null_unwrap(uint32_t source) {
    (void)xrt_fail_null_unwrap(xrt_exec_current(), source);
    return rbc_failure_pending;
}
/* A program that does not own its process cannot exit it. */
static XrRbcStatus rbc_process_exit(int64_t code) {
    (void)xrt_fail_process_exit(xrt_exec_current(), code);
    return rbc_failure_pending;
}
static XrRbcStatus rbc_fail_bounds(uint32_t source) {
    (void)xrt_fail_bounds(xrt_exec_current(), source);
    return rbc_failure_pending;
}
XR_STATIC_ASSERT(sizeof(float) == 4 && FLT_MANT_DIG == 24 && FLT_MIN_EXP == -125 && FLT_MAX_EXP == 128,
    "The register interpreter requires binary32 float");
XR_STATIC_ASSERT(FLT_EVAL_METHOD == 0, "The register interpreter requires binary32 evaluation");
static float xr_rbc_f32(uint64_t raw) {
    uint32_t bits = (uint32_t)raw;
    float value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
static uint64_t xr_rbc_f32_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return (bits & UINT32_C(0x7fffffff)) > UINT32_C(0x7f800000) ? UINT32_C(0x7fc00000) : bits;
}
static double xr_rbc_float(uint64_t bits) {
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
static uint64_t xr_rbc_narrow_f32(uint64_t raw) {
    uint64_t magnitude = raw & UINT64_C(0x7fffffffffffffff);
    if (magnitude <= XR_LIR_F32_MAX_F64_BITS)
        return xr_rbc_f32_bits((float)xr_rbc_float(raw));
    if (magnitude > UINT64_C(0x7ff0000000000000)) return UINT32_C(0x7fc00000);
    uint32_t sign = (uint32_t)(raw >> 32) & UINT32_C(0x80000000);
    return sign | (magnitude < XR_LIR_F32_OVERFLOW_F64_BITS ? UINT32_C(0x7f7fffff) : UINT32_C(0x7f800000));
}
static uint64_t xr_rbc_float_bits(double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

#if defined(XR_RBC_LINKED_MATH_LERP)
extern double xray_stdlib_math_lerp(double, double, double);
#endif

typedef struct RbcTaskGroup {
    XrtTaskScope *handle;
    struct RbcTaskGroup *parent;
    size_t depth;
    uint32_t slot;
    XrtTaskHandle join;
    bool checked;
} RbcTaskGroup;
typedef union {
    RbcTaskGroup *group;
    uint64_t bits;
    XrtManagedHeader *string;
    XrtModuleState *state;
    XrtModuleAccess *state_ref;
    XrtManagedHeader *array;
    XrtManagedHeader *map;
} XrRbcRegister;
XR_STATIC_ASSERT(sizeof(XrRbcRegister) == 8, "physical register lanes occupy eight bytes");

#include "xrbc_entry.inc.c"

typedef struct XrRbcClosureScope { size_t depth; uint32_t id; } XrRbcClosureScope;

typedef struct {
    size_t function, pc, base;
    uint32_t destination;
    uint32_t landing; // In a recovered frame: where a failure of its current failure point continues, or 0.
    size_t cell_base;
    uint32_t initialized_cells; // Actual ready count, never an ordinal prefix.
    uint32_t recovery; // The execution's recovery count when a recovered function entered.
    size_t spill_base;
    size_t aggregate_base;
} XrRbcFrame;
typedef struct {
    XrtTaskHandle handle;
    const XrRbcValueCode *code;
    size_t depth;
    uint32_t slot;
} RbcFrameTask;
struct XrRbcOwnedJson {
    _Atomic(int32_t) references;
    _Alignas(uint64_t) XrRbcCodeLease code;
    XrtValuePlan *plan;
    uint32_t type;
};
/* The exact result's inline bytes follow the aligned owner allocation. */
static void *rbc_owned_json_bytes(XrRbcOwnedJson *value) { return value + 1; }

XR_FUNC void xr_rbc_owned_json_drop(XrRbcOwnedJson **owned) {
    if (!owned || !*owned) return;
    XrRbcOwnedJson *value = *owned;
    *owned = NULL;
    XrSignedRcRelease released = xr_signed_rc_release(&value->references);
    XR_CHECK(released != XR_SIGNED_RC_INVALID, "a JSON host result has a real owner");
    if (released != XR_SIGNED_RC_LAST) return;
    if (value->plan) {
        xrt_value_drop(value->plan, rbc_owned_json_bytes(value));
        xrt_value_plan_drop(value->plan);
    }
    value->code.release(value->code.owner);
    xr_free(value);
}


typedef struct {
    XrRbcExecution *task_owner;
    XrtScheduler *scheduler;
    XrtTaskHandle task_wait, timeout_wait;
    XrtTaskLocalOwners task_owners;
    XrtTaskHandle inline_task_owners[XRT_TASK_LOCAL_OWNER_INLINE];
    RbcFrameTask inline_frame_tasks[XRT_TASK_LOCAL_OWNER_INLINE];
    RbcFrameTask *frame_tasks;
    size_t frame_task_count, frame_task_capacity;
    uint32_t task_wait_source;
    bool await_result;
    bool worker_failed;
    uint32_t worker_error_type, worker_error_ordinal;
    XrtChannelI64Wait channel_wait;
    XrtChannelI64Select selection;
    XrtSleepWait sleep;
    XrtResolveWait resolver;
    XrtConnectWait connector;
    XrtAcceptWait acceptor;
    XrtNativeTcpReadWait tcp_read;
    XrtNetReadInto net_read_into;
    XrtNativeTcpWriteWait tcp_write;
    XrtNativeUdpSendWait udp_send;
    XrtNativeUdpReceiveWait udp_receive;
#ifdef XR_PRODUCT_NET_TLS
    XrtNativeTlsWait tls_handshake;
    XrtNativeTlsReadWait tls_read;
    XrtNativeStreamReadWait stream_read;
    XrtNativeStreamWriteWait stream_write;
#endif
    XrtBoundClass owned_net_listener, owned_net_connection, owned_tls_context;
    XrtPipeWait pipe_wait;
    XrtOnceGateWait once_wait;
    RbcTaskGroup *group;
    bool group_wait;
    bool resuming_wait;
    bool guarded_wait, guarded_dispatch;
    size_t guarded_calls;
    /* The verified wrapper cannot suspend or recursively enter this landing.
     * While unwinding, the failed CFG edge owns original through this slot. */
    struct {
        struct RbcValueActivation *caller;
        XrtManagedFrame *boundary;
        uint32_t window;
        bool unwinding;
        XrtExecutionFailure original;
    } pipe_call;
    XrtTaskResult guarded_dependency;
    XrtManagedStatus scope_open_status;
    XrRbcRegister *slots;
    size_t slot_capacity;
    XrRbcFrame *frames;
    size_t frame_capacity, depth;
    XrRbcRegister *cells;
    size_t cell_capacity, cell_count;
    XrRbcRegister *spills;
    size_t spill_capacity, spill_count;
    XrtModuleAccess *module_accesses;
    void *array_arguments;
    size_t array_argument_capacity;
    // Borrowed from the execution and its pending outcome for one synchronous
    // run. Neither pointer owns another stack or survives execution retirement.
    const XrRbcEntry *entries;
    uint8_t *aggregate_result;
    XrRbcClosureScope *closure_scopes;
    size_t closure_scope_count, closure_scope_capacity;
    XrRbcValueRuntime *values;
    XrtValueImagePlans *plans;
    bool worker_plans_ready;
    const XrtModuleLayout *layout;
    XrtManagedHeader **value_result;
    XrtFunction *function_result;
    XrRbcOwnedJson *json_result;
    const XrtFunction *entry_function;
    /* Borrowed only during execution; the pending outcome retains this owner.
     * Keeping it in cold state avoids a live dispatch register on scalar paths. */
    const XrtLocationOwner *call_locations;
    // One byte per reserved Cell lane, in the tail of the cells allocation.
    // Reservation alone never makes a constructor's handle readable.
    uint8_t *cell_ready;
    /* Set on a generator body's own stack: its yields park the stack and
     * hand the element out here. */
    bool generator, capture_result;
    uint64_t generator_element;
    /* The recovery count the execution's code keeps between its steps. */
    uint32_t recovery;
    bool recovery_held;
    /* A handler's PanicInfo, taken before its frame's typed activation is
     * built and stored once it is. A failure in between drops it. */
    struct XrtManagedHeader *panic_held;
} XrRbcStack;

struct XrRbcOutcome {
    XrRbcStatus status;
    XrRbcRegister value;
    XrRbcRegisterKind result_kind;
    bool bool_result;
    XrtExecutionFailure failure;
    XrtTempFailure temp;
    XrtLocationOwner *locations;
    uint32_t *try_callers;
    size_t try_caller_count;
    bool try_trace;
    XrPodType aggregate_type;
    XrPodType *aggregate_types;
    size_t aggregate_type_count;
    uint8_t *aggregate_bytes;
    XrtFunction function;
    XrRbcOwnedJson *json_result;
    XrtManagedHeader *capture_owner;
    bool json_value_result, capture_result;
    const XrtValueImage *inline_image;
    uint32_t inline_type;
    XrRbcCodeLease inline_code;
};

struct XrRbcExecution {
    // Code buffers retain their leased or borrowed lifetime; Layout owns a separate pin.
    XrRbcModule module_snapshot;
    const XrRbcModule *module;
    XrRbcEntry *entries;
    XrRbcStack stack;
    XrRbcOutcome *pending;
    XrtValueRoot values;
    XrtModuleLayout *layout;
    XrtModuleState *state;
    /* Children whose close failed, pushed by whichever worker dropped them
     * and drained when the execution itself is freed. */
    _Atomic(XrRbcExecution *) retired_tasks;
    XrRbcExecution *retired_next;
    struct RbcTaskArguments *task_arguments;
    XrtExecutionFailure scope_failure;
    XrtModuleState *task_state; /* Borrow from the owner of this invocation. */
    XrRbcCodeLease code_lease;
    XrtFunction owned_function;
    XrRbcOwnedJson *json_input;
    bool consumed;
};

static bool xr_rbc_grow(void **storage, size_t *capacity, size_t count, size_t item_size) {
    if (count <= *capacity)
        return true;
    if (count > SIZE_MAX / item_size)
        return false;
    size_t next = *capacity ? *capacity : 16;
    while (next < count) {
        if (next > SIZE_MAX / 2) {
            next = count;
            break;
        }
        next *= 2;
    }
    if (next > SIZE_MAX / item_size)
        next = count;
    void *grown = xr_realloc(*storage, next * item_size);
    if (!grown)
        return false;
    *storage = grown;
    *capacity = next;
    return true;
}

/* A register can borrow a Task, and two array reads can own the same handle.
 * Record each acquired reference separately, only after its producer succeeds.
 * Live entries of nested calls follow those of their callers across suspensions. */
static RbcFrameTask *rbc_frame_tasks(XrRbcStack *stack) {
    return stack->frame_tasks ? stack->frame_tasks : stack->inline_frame_tasks;
}

static XrtManagedStatus rbc_reserve_frame_task(XrRbcStack *stack) {
    size_t count = stack->frame_task_count;
    if (count < XRT_TASK_LOCAL_OWNER_INLINE || count < stack->frame_task_capacity) return XRT_MANAGED_OK;
    void *storage = stack->frame_tasks;
    if (count == SIZE_MAX || !xr_rbc_grow(&storage, &stack->frame_task_capacity, count + 1, sizeof(RbcFrameTask)))
        return XRT_MANAGED_OOM;
    if (!stack->frame_tasks) memcpy(storage, stack->inline_frame_tasks, sizeof(stack->inline_frame_tasks));
    stack->frame_tasks = storage;
    return XRT_MANAGED_OK;
}

static void rbc_record_frame_task(XrRbcStack *stack, const XrRbcValueCode *code, uint32_t slot, XrtTaskHandle handle) {
    XR_DCHECK(handle && (stack->frame_task_count < XRT_TASK_LOCAL_OWNER_INLINE ||
        stack->frame_task_count < stack->frame_task_capacity), "a Task producer reserved its owner before acquiring it");
    rbc_frame_tasks(stack)[stack->frame_task_count++] = (RbcFrameTask){handle, code, stack->depth, slot};
}

static bool rbc_take_frame_task(XrRbcStack *stack, uint32_t slot, XrtTaskHandle handle) {
    RbcFrameTask *tasks = rbc_frame_tasks(stack);
    for (size_t i = stack->frame_task_count; i && tasks[i - 1].depth == stack->depth; --i) {
        if (tasks[i - 1].slot == slot && tasks[i - 1].handle == handle) {
            tasks[i - 1] = tasks[--stack->frame_task_count];
            return true;
        }
    }
    return false;
}

static void rbc_unwind_task(XrtScheduler *scheduler, XrtTaskHandle handle) {
    XR_CHECK(xrt_sched_unwind_release(scheduler, handle) == XRT_MANAGED_OK,
        "retiring a VM frame releases its remaining Task owners once");
}

/* The native continuation visits its live values in SSA order. Typed spill
 * layouts may assign registers in another order, notably a checked aggregate's
 * landing register. Consult only the saved owners and the immutable value map. */
static XR_NOINLINE void rbc_drop_frame_task_row(XrtScheduler *scheduler, const RbcFrameTask *row, size_t count) {
    XrtTaskHandle slots[XR_RBC_REGISTER_COUNT_MAX] = {0};
    for (size_t i = 0; i < count; ++i) slots[row[i].slot] = row[i].handle;
    const XrRbcValueCode *code = row->code;
    if (code && code->locations) {
        for (size_t v = 1; v <= code->value_count; ++v) {
            XrRbcValueLocation location = code->locations[v];
            if (location.kind == XR_RBC_VALUE_REGISTER && location.index < XR_RBC_REGISTER_COUNT_MAX &&
                slots[location.index]) {
                rbc_unwind_task(scheduler, slots[location.index]);
                slots[location.index] = NULL;
            }
        }
    }
    /* Plain scalar code allocates its Task registers in value order. */
    xrt_sched_local_owners_drop(scheduler, (XrtTaskLocalOwners){slots, XR_RBC_REGISTER_COUNT_MAX, false});
}

static void rbc_drop_frame_tasks_after(XrRbcStack *stack, size_t depth) {
    RbcFrameTask *tasks = rbc_frame_tasks(stack);
    while (stack->frame_task_count && tasks[stack->frame_task_count - 1].depth > depth) {
        size_t end = stack->frame_task_count;
        size_t first = end - 1;
        while (first && tasks[first - 1].depth == tasks[end - 1].depth) --first;
        stack->frame_task_count = first;
        if (end - first == 1) rbc_unwind_task(stack->scheduler, tasks[first].handle);
        else rbc_drop_frame_task_row(stack->scheduler, tasks + first, end - first);
    }
}

static bool xr_rbc_cells_reserve(XrRbcStack *stack, size_t count) {
    if (count <= stack->cell_capacity) return true;
    size_t stride=sizeof(*stack->cells)+sizeof(*stack->cell_ready);
    if (count>SIZE_MAX/stride) return false;
    size_t next=stack->cell_capacity ? stack->cell_capacity : 16;
    while (next<count) {
        if (next>SIZE_MAX/stride/2) { next=count; break; }
        next*=2;
    }
    if (next>SIZE_MAX/stride) next=count;
    uint8_t *storage=xr_realloc(stack->cells,next*stride);
    if (!storage) return false;
    uint8_t *ready=storage+next*sizeof(*stack->cells);
    if (stack->cell_capacity)
        memmove(ready,storage+stack->cell_capacity*sizeof(*stack->cells),stack->cell_capacity);
    memset(ready+stack->cell_capacity,0,next-stack->cell_capacity);
    stack->cells=(XrRbcRegister *)storage;
    stack->cell_ready=ready;
    stack->cell_capacity=next;
    return true;
}
static void xr_rbc_cells_begin(XrRbcStack *stack, size_t base, uint32_t count) {
    if (!count) return;
    XR_DCHECK(base<=stack->cell_capacity && count<=stack->cell_capacity-base,
        "the actual activation owns its complete reserved Cell range");
    memset(stack->cell_ready+base,0,count);
}
static bool xr_rbc_reserve(XrRbcStack *stack, size_t slots, size_t frames, size_t cells,
    size_t spills) {
    // Use real void* objects, not a type-punned pointer-to-pointer.
    void *storage = stack->slots;
    if (!xr_rbc_grow(&storage, &stack->slot_capacity, slots, sizeof(*stack->slots)))
        return false;
    stack->slots = storage;
    storage = stack->frames;
    if (!xr_rbc_grow(&storage, &stack->frame_capacity, frames, sizeof(XrRbcFrame)))
        return false;
    stack->frames = storage;
    if (!xr_rbc_cells_reserve(stack,cells)) return false;
    storage = stack->spills;
    if (!xr_rbc_grow(&storage, &stack->spill_capacity, spills, sizeof(*stack->spills)))
        return false;
    stack->spills = storage;
    return true;
}

static XrRbcRegisterKind rbc_register_kind(const XrRbcFunction *function, uint32_t slot) {
    return function->register_kinds ? function->register_kinds[slot] : XR_RBC_BITS;
}
static XrRbcRegisterKind rbc_scalar_task_kind(const XrRbcFunction *worker) {
    if (worker->bool_result) return XR_RBC_TASK_BOOL;
    return worker->unit_result ? XR_RBC_TASK_UNIT : XR_RBC_TASK_I64;
}

/* The execution supplies the final State capability of a module worker. */
static uint32_t rbc_worker_arguments(const XrRbcFunction *worker) {
    return worker->parameter_count - (worker->parameter_count &&
        rbc_register_kind(worker, worker->parameter_count - 1) == XR_RBC_STATE);
}

/* A direct spawn has no closure environment. Only the sealed callable's
 * trailing module State can be supplied by the execution starting the task. */
static bool rbc_state_only_worker(const XrRbcModule *module, uint32_t target) {
    const XrRbcCodeOwner *owner = xr_rbc_module_code_owner(module);
    if (!owner || !module->state_spec || !owner->entries || target >= owner->entry_count ||
        target >= module->function_count) return false;
    const XrRbcFunction *worker = &module->functions[target];
    const XrRbcCallableEntry *entry = &owner->entries[target];
    return worker->state_capture && !worker->capture_count && worker->callable &&
        worker->parameter_count && rbc_worker_arguments(worker) == worker->parameter_count - 1u &&
        entry->kind == XR_RBC_CALLABLE_ENTRY_CODE && entry->producer == owner &&
        entry->physical_function == target && entry->callable == worker->callable;
}

#include "xrbc_array_admission.inc.c"

#include "xrbc_state_admission.inc.c"
static bool rbc_value_i64_ref(const XrRbcModule *, const XrRbcValueCode *, uint32_t);
static bool rbc_field_ref_leaf(const XrRbcFunction *, const XrRbcValueCode *);
#include "xrbc_callable_admission.inc.c"
#include "xrbc_aggregate_admission.inc.c"
#include "xrbc_value_admission.inc.c"
#include "xrbc_borrowed_values.inc.c"

static bool xr_rbc_function_valid(const XrRbcFunction *function) {
    if (!(function->code && function->code_count && function->register_count &&
           (!function->task_name_length || function->task_name) &&
           function->register_count <= XR_RBC_REGISTER_COUNT_MAX &&
           function->parameter_count <= function->register_count &&
           function->cell_count <= 65536 && function->spill_count <= XR_RBC_SPILL_COUNT_MAX &&
           function->reference_spill_count <= function->spill_count &&
           function->spill_parameter_count <=
               function->spill_count - function->reference_spill_count &&
           (!function->spill_parameter_count ||
            (function->parameter_count == XR_RBC_REGISTER_PARAMETER_MAX && !function->callable &&
             !function->capture_count && !function->state_capture && !function->cleanup_only &&
             !function->aggregate_parameter_count)) &&
           (!function->constant_count || function->constants) &&
           (function->state_accesses ? function->state_access_count <= 65536 :
            function->state_access_count == 0))) return false;
    if ((function->register_kinds ? function->register_kind_count != function->register_count :
         function->register_kind_count != 0) ||
        (function->cell_kinds ? function->cell_kind_count != function->cell_count :
         function->cell_kind_count != 0) ||
        (function->result_kind != XR_RBC_BITS && function->result_kind != XR_RBC_FUNCTION &&
         function->result_kind != XR_RBC_STRING)) return false;
    for (uint32_t i = 0; function->register_kinds && i < function->register_count; ++i) {
        XrRbcRegisterKind kind = function->register_kinds[i];
        if (kind == XR_RBC_BOXED || kind == XR_RBC_CAPTURED_CELL || kind == XR_RBC_CAPTURED_CELL_BORROW ||
            kind == XR_RBC_STRING_CELL || rbc_array_cell_kind(kind) || xr_rbc_view_kind(kind) ||
            kind == XR_RBC_MAP_STRING_I64_REF || kind == XR_RBC_STRING_REF ||
            xr_rbc_array_ref_family(kind) < XR_RBC_ARRAY_FAMILY_COUNT) return false;
    }
    for (uint32_t i = 0; function->register_kinds && i < function->register_count; ++i)
        if ((unsigned)function->register_kinds[i] >= XR_RBC_REGISTER_KIND_COUNT ||
            (i < function->parameter_count &&
                (function->register_kinds[i] == XR_RBC_TASK_GROUP ||
                 function->register_kinds[i] == XR_RBC_CALL_WINDOW ||
                 function->register_kinds[i] == XR_RBC_STATE_REF || function->register_kinds[i] == XR_RBC_VIEW_FRAME ||
                 (function->register_kinds[i] == XR_RBC_STATE && i + 1 != function->parameter_count)))) return false;
    for (uint32_t i = 0; function->cell_kinds && i < function->cell_count; ++i)
        if (function->cell_kinds[i] != XR_RBC_BITS) return false;
    return rbc_array_metadata_valid(function);
}

static bool xr_rbc_typed_container_function_valid(const XrRbcModule *module,const XrRbcFunction *function) {
    const XrRbcValueCode *code=rbc_value_code(module,function);
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!code || !code->homes || !image || !image->types || !code->homes->result_type ||
        code->homes->result_type>image->type_count) return false;
    XrtValueKind kind=image->types[code->homes->result_type-1].kind;
    if (kind==XRT_VALUE_MAP_STRING_I64) {
        if (function->result_kind!=XR_RBC_MAP_STRING_I64) return false;
    } else if (kind==XRT_VALUE_SET_I64) {
        if (function->result_kind!=XR_RBC_SET_I64) return false;
    } else if (!xrt_value_kind_is_scalar_array(kind) ||
        function->result_kind!=xr_rbc_array_kind_at(xrt_backing_array_kind_from_value(kind))) return false;
    /* Only the sealed CodeOwner grants this extension. Keep the raw function
     * validator and every other physical descriptor obligation unchanged. */
    XrRbcFunction shape=*function; shape.result_kind=XR_RBC_BITS;
    return xr_rbc_function_valid(&shape);
}

static bool rbc_immediate_spawn(const XrRbcModule *module, const XrRbcFunction *function,
    size_t pc, uint32_t slot, bool scoped) {
    if (!pc) return false;
    uint32_t prior = function->code[pc - 1];
    XrRbcOp spawn = xr_rbc_word_op(prior);
    if (spawn == XR_RBC_TASK_SPAWN || spawn == XR_RBC_TASK_SPAWN_MAIN || spawn == XR_RBC_TASK_SPAWN_PINNED ||
        (!scoped && (spawn == XR_RBC_TASK_SPAWN_BACKGROUND || spawn == XR_RBC_TASK_SPAWN_MAIN_BACKGROUND ||
            spawn == XR_RBC_TASK_SPAWN_PINNED_BACKGROUND)))
        return ((prior >> 8) & 255u) == slot;
    if (spawn != XR_RBC_VALUE_ACCESS) return false;
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)(function - module->functions));
    uint32_t site = prior >> 16;
    if (!code || site >= code->access_count || !code->accesses) return false;
    XrRbcValueAccess access = code->accesses[site];
    return access.operation == XR_RBC_VALUE_TASK_OWNER_SPAWN &&
        !(access.window & (scoped ? XR_RBC_SPAWN_BACKGROUND : XR_RBC_SPAWN_THREAD)) &&
        rbc_value_id(code, access.result) && code->locations[access.result].kind == XR_RBC_VALUE_REGISTER &&
        code->locations[access.result].index == slot;
}

static bool xr_rbc_instruction_valid(const XrRbcModule *module,
    const XrRbcFunction *function, size_t pc) {
    uint32_t word = function->code[pc], op = xr_rbc_word_op(word);
    uint32_t a = (word >> 8) & 255, b = (word >> 16) & 255, c = word >> 24;
    uint32_t index = word >> 16, registers = function->register_count;
    size_t remaining = function->code_count - pc;
    bool comparison = xr_rbc_op_is_branch(op);
    switch (op) {
    case XR_RBC_RECOVERY_BASE: case XR_RBC_UNWIND_END: case XR_RBC_PANIC_DISCARD:
        if (!function->recovered || a || b || c) return false;
        break;
    case XR_RBC_RECOVERY_SET:
        if (!function->recovered || a) return false;
        break;
    case XR_RBC_RECOVERY_MARK: case XR_RBC_UNWIND_BEGIN:
        if (!function->recovered || a || b || c || remaining <= 2 ||
            xr_rbc_word_op(function->code[pc + 1]) != XR_RBC_JMP) return false;
        break;
    case XR_RBC_FAIL_STATUS:
        if (!function->recovered || a >= registers || b || c || rbc_register_kind(function, a) != XR_RBC_BITS)
            return false;
        break;
    /* A frame with typed values leaves through its activation instead. */
    case XR_RBC_FAIL_RETURN:
        return function->recovered && !a && !b && !c && !rbc_value_code(module, function) &&
            !function->callable && !function->aggregate_result_type;
    case XR_RBC_STRING_LITERAL_MAP_READ:
    case XR_RBC_STRING_LITERAL_BORROW:
    case XR_RBC_MAP_READ:
    case XR_RBC_MAP_EDIT:
    case XR_RBC_OWNER_DROP:
    case XR_RBC_OWNER_COPY:
    case XR_RBC_OWNER_EDGE:
    case XR_RBC_OWNER_ARRAY_GET:
    case XR_RBC_OWNER_MAP_INDEX:
    case XR_RBC_OWNER_ARRAY_HOLD:
    case XR_RBC_OWNER_ARRAY_UNHOLD:
    case XR_RBC_OWNER_ADOPT:
    case XR_RBC_OWNER_STRING_APPEND:
    case XR_RBC_OWNER_ARRAY_LEN:
    case XR_RBC_OWNER_CELL_READ:
    case XR_RBC_OWNER_STRING_EQUAL:
    case XR_RBC_OWNER_STRING_LENGTH:
    case XR_RBC_OWNER_BINDING_MOVE:
    case XR_RBC_OWNER_CALL:
    case XR_RBC_OWNER_RETURN:
    case XR_RBC_VALUE_ACCESS:
        return xr_rbc_value_instruction_valid(module, function, pc) &&
            (xr_rbc_value_return_word(module, function, word) || remaining > 1);
    case XR_RBC_AGGREGATE_ACCESS:
        if (a || index >= function->aggregate_access_count) return false;
        if (xr_rbc_aggregate_return_word(function->aggregate_accesses, function->aggregate_access_count, word)) return true;
        break;
    case XR_RBC_MODULE_BEGIN: case XR_RBC_MODULE_READY:
    case XR_RBC_STATE_CONSTRUCT: case XR_RBC_STATE_PUBLISH:
    case XR_RBC_STATE_INITIALIZE: case XR_RBC_STATE_REFERENCE:
    case XR_RBC_STATE_READ: case XR_RBC_STATE_WRITE:
        if (!xr_rbc_state_instruction_valid(module, function, word)) return false;
        break;
    case XR_RBC_FLEK:
        if (a >= registers || b >= registers || c >= function->constant_count) return false;
        break;
    case XR_RBC_ADDI: case XR_RBC_SUBI: case XR_RBC_MULI: case XR_RBC_REMI:
        if (a >= registers || b >= registers) return false;
        break;
    case XR_RBC_ZEXT: case XR_RBC_SEXT:
        if (a >= registers || b >= registers || (c != 8 && c != 16 && c != 32)) return false;
        break;
    case XR_RBC_LTI: case XR_RBC_LEI: case XR_RBC_GTI: case XR_RBC_GEI: case XR_RBC_EQI:
        if (a >= registers || remaining <= 2 || xr_rbc_word_op(function->code[pc + 1]) != XR_RBC_JMP)
            return false;
        break;
    case XR_RBC_MOV: case XR_RBC_NEG: case XR_RBC_FNEG: case XR_RBC_F32_TO_F64:
    case XR_RBC_F32_NEG:
    case XR_RBC_I64_TO_F32: case XR_RBC_U64_TO_F32: case XR_RBC_U64_TO_F64:
    case XR_RBC_F64_TO_F32:
    case XR_RBC_ITOF: case XR_RBC_FTOI: case XR_RBC_RUNE_FROM_I64:
    case XR_RBC_RUNE_IS_LETTER:
    case XR_RBC_RUNE_IS_NUMBER:
    case XR_RBC_RUNE_IS_ALPHANUMERIC:
    case XR_RBC_RUNE_IS_WHITESPACE:
    case XR_RBC_CELL_READ: case XR_RBC_CELL_WRITE:
    case XR_RBC_LT: case XR_RBC_LE: case XR_RBC_EQ:
    case XR_RBC_LTU: case XR_RBC_LEU:
        if (a >= registers || b >= registers || c) return false;
        if (comparison && (remaining <= 2 || xr_rbc_word_op(function->code[pc + 1]) != XR_RBC_JMP))
            return false;
        break;
    case XR_RBC_ADD: case XR_RBC_SUB: case XR_RBC_MUL:
    case XR_RBC_FADD: case XR_RBC_FSUB: case XR_RBC_FMUL: case XR_RBC_FDIV:
    case XR_RBC_F32_ADD: case XR_RBC_F32_SUB: case XR_RBC_F32_MUL: case XR_RBC_F32_DIV:
    case XR_RBC_F32_EQ: case XR_RBC_F32_NE: case XR_RBC_F32_LT: case XR_RBC_F32_LE:
    case XR_RBC_FEQ: case XR_RBC_FNE: case XR_RBC_FLT: case XR_RBC_FLE: case XR_RBC_FGT: case XR_RBC_FGE:
    case XR_RBC_DIV: case XR_RBC_REM: case XR_RBC_AND: case XR_RBC_OR:
    case XR_RBC_XOR: case XR_RBC_SHL: case XR_RBC_SHR: case XR_RBC_USHR:
        if (a >= registers || b >= registers || c >= registers) return false;
        break;
    case XR_RBC_LOADK:
        if (a >= registers || index >= function->constant_count) return false;
        break;
    case XR_RBC_SPILL: case XR_RBC_RELOAD:
        if (a >= registers || index >= function->spill_count) return false;
        break;
    case XR_RBC_SPILL_ARG:
        if (a >= registers || index >= XR_RBC_SPILL_COUNT_MAX) return false;
        break;
    /* Held words exist only in compiler-owned code. The bytecode flow proves
     * every view register and its element width; a push names the growth
     * access that follows it and that refreshes the same view. */
    case XR_RBC_ARRAY_HELD_GET: case XR_RBC_ARRAY_HELD_GET_U8:
        if (!xr_rbc_module_code_owner(module) || a >= registers || b >= registers || c >= registers) return false;
        break;
    case XR_RBC_ARRAY_HELD_LEN:
        if (!xr_rbc_module_code_owner(module) || a >= registers || b >= registers || c) return false;
        break;
    case XR_RBC_ARRAY_HELD_SET: case XR_RBC_ARRAY_HELD_SET_U8:
    case XR_RBC_ARRAY_HELD_PUSH: case XR_RBC_ARRAY_HELD_PUSH_U8: {
        const XrRbcValueCode *code = rbc_value_code(module, function);
        bool set = op == XR_RBC_ARRAY_HELD_SET || op == XR_RBC_ARRAY_HELD_SET_U8;
        uint32_t write = remaining > 2 ? function->code[pc + 1] : 0;
        if (!xr_rbc_module_code_owner(module) || a >= registers || b >= registers ||
            (set ? c >= registers : c != 0) || remaining <= 2 ||
            xr_rbc_word_op(write) != XR_RBC_VALUE_ACCESS || ((write >> 8) & 255) || !code || !code->accesses ||
            (write >> 16) >= code->access_count) return false;
        XrRbcValueAccess completion = code->accesses[write >> 16];
        if (completion.operation != XR_RBC_VALUE_ARRAY_HELD_WRITE || completion.window != a) return false;
        break;
    }
    case XR_RBC_LOADI:
        if (a >= registers) return false;
        break;
    /* A kept Map read skips exactly the words that perform it: an optional
     * literal keeper check, the read itself and the keep that follows. */
    case XR_RBC_MAP_MEMO: {
        if (!xr_rbc_module_code_owner(module) || a + 1u >= registers || b >= registers || c < 2u || c > 3u ||
            remaining <= c + 1u ||
            xr_rbc_word_base(function->code[pc + c]) != ((uint32_t)XR_RBC_MAP_MEMO_KEEP | a << 8 | b << 16)) return false;
        for (uint32_t w = 1; w < c; ++w) {
            uint32_t skipped = xr_rbc_word_op(function->code[pc + w]);
            bool read = w + 1u == c;
            if (read ? skipped != XR_RBC_OWNER_MAP_INDEX && skipped != XR_RBC_MAP_READ && skipped != XR_RBC_VALUE_ACCESS :
                skipped != XR_RBC_STRING_LITERAL_MAP_READ && skipped != XR_RBC_STRING_LITERAL_BORROW) return false;
        }
        break;
    }
    case XR_RBC_MAP_MEMO_KEEP:
        if (!xr_rbc_module_code_owner(module) || a + 1u >= registers || b >= registers || c) return false;
        break;
    case XR_RBC_PRINT: {
        if (a || index >= function->constant_count) return false;
        uint64_t count = function->constants[index];
        if (!count || count > function->constant_count - index - 1) return false;
        for (uint64_t n = 1; n <= count; ++n) {
            uint64_t operand = function->constants[index + n];
            if (xr_rbc_print_kind(operand) >= XR_RBC_PRINT_STRING || xr_rbc_print_register(operand) >= registers)
                return false;
        }
        break;
    }
    case XR_RBC_CELL_NEW:
        if (a >= registers || index >= function->cell_count) return false;
        break;
    case XR_RBC_JMP: {
        uint32_t bits = word >> 8;
        int32_t offset = bits <= XR_RBC_JUMP_MAX ? (int32_t) bits : (int32_t) bits - 16777216;
        size_t next = pc + 1;
        if (offset < 0) return (size_t) -offset <= next;
        return (size_t) offset < function->code_count - next;
    }
    case XR_RBC_SCOPE_JOIN_ERROR:
        /* The join of a group whose members may throw names the register
         * that receives the first business error's ordinal plus one. */
        return xr_rbc_module_code_owner(module) && a < registers && b < registers && !c &&
            rbc_register_kind(function,a) == XR_RBC_TASK_GROUP &&
            (rbc_register_kind(function,b) == XR_RBC_BITS || rbc_register_kind(function,b) == XR_RBC_CALL_WINDOW);
    case XR_RBC_SCOPE_WATCH_UNIT: case XR_RBC_SCOPE_WATCH_RESULT:
        return xr_rbc_module_code_owner(module) && a < registers && b < registers &&
            rbc_register_kind(function,a) == XR_RBC_TASK_GROUP &&
            (op == XR_RBC_SCOPE_WATCH_RESULT ? (rbc_register_kind(function,b) == XR_RBC_TASK_CAPTURE || rbc_register_kind(function,b) == XR_RBC_TASK_I64) : rbc_register_kind(function,b) == XR_RBC_TASK_UNIT) &&
            c < (op == XR_RBC_SCOPE_WATCH_RESULT ? XRT_SCOPE_CAPTURE_SLOTS : 1u) && pc &&
            xr_rbc_word_op(function->code[pc - 1]) == XR_RBC_SCOPE_MEMBER &&
            ((function->code[pc - 1] >> 8) & 0xffffu) == (a | (b << 8));
    case XR_RBC_SCOPE_AWAIT_UNIT:
    case XR_RBC_SCOPE_DRAIN_SLEEP:
    case XR_RBC_SCOPE_DRAIN_SUBMIT:
    case XR_RBC_SCOPE_DRAIN_PENDING:
    case XR_RBC_SCOPE_CAPTURE_DRAINED:
    case XR_RBC_SCOPE_JOIN_CHECK:
    case XR_RBC_SCOPE_OPEN_FAILED:
    case XR_RBC_SCOPE_SUBMIT_FAILED:
    case XR_RBC_SCOPE_OPEN_STATUS:
    case XR_RBC_SCOPE_FINISH_OK:
    case XR_RBC_SCOPE_RAISE_OPEN:
    case XR_RBC_SCOPE_CAPTURE_OPEN:
    case XR_RBC_SCOPE_RAISE_DRAINED:
        return xr_rbc_module_code_owner(module) && a < registers && !c &&
            rbc_register_kind(function,a) == XR_RBC_TASK_GROUP &&
            (op == XR_RBC_SCOPE_JOIN_CHECK || op == XR_RBC_SCOPE_AWAIT_UNIT || op == XR_RBC_SCOPE_OPEN_FAILED || op == XR_RBC_SCOPE_SUBMIT_FAILED ||
                op == XR_RBC_SCOPE_OPEN_STATUS || op == XR_RBC_SCOPE_RAISE_OPEN || op == XR_RBC_SCOPE_CAPTURE_OPEN ?
                b < registers && rbc_register_kind(function,b) == XR_RBC_BITS : !b) &&
            (op != XR_RBC_SCOPE_DRAIN_SLEEP || function->spill_count - function->reference_spill_count -
                function->spill_parameter_count >= XR_RBC_SLEEP_FAILURE_SLOTS) &&
            (op != XR_RBC_SCOPE_CAPTURE_OPEN || (pc && xr_rbc_word_base(function->code[pc - 1]) ==
                (XR_RBC_SCOPE_OPEN_STATUS | (a << 8) | (b << 16))));
    case XR_RBC_SCOPE_PROPAGATE_PENDING:
        return xr_rbc_module_code_owner(module) && !function->cleanup_only && !a && !b && !c;
    case XR_RBC_SCOPE_BEGIN: case XR_RBC_SCOPE_JOIN: case XR_RBC_SCOPE_MEMBER: {
        if (a >= registers || rbc_register_kind(function, a) != XR_RBC_TASK_GROUP || c)
            return false;
        if (op == XR_RBC_SCOPE_BEGIN) return !b || (b == 1 && xr_rbc_module_code_owner(module));
        if (op != XR_RBC_SCOPE_MEMBER) return !b;
        /* A scope member is never spelled background. */
        return b < registers && xr_rbc_task_kind(rbc_register_kind(function, b)) &&
            rbc_immediate_spawn(module, function, pc, b, true);
    }
    case XR_RBC_TASK_SPAWN: case XR_RBC_TASK_SPAWN_MAIN:
    case XR_RBC_TASK_SPAWN_BACKGROUND: case XR_RBC_TASK_SPAWN_MAIN_BACKGROUND:
    case XR_RBC_TASK_SPAWN_PINNED: case XR_RBC_TASK_SPAWN_PINNED_BACKGROUND: {
        if (index >= module->function_count || a >= registers || !function->register_kinds ||
            !xr_rbc_task_kind(function->register_kinds[a])) return false;
        const XrRbcFunction *worker = &module->functions[index];
        if (worker->parameter_count > worker->register_count) return false;
        uint32_t count = rbc_worker_arguments(worker);
        if (function->register_kinds[a] != rbc_scalar_task_kind(worker) ||
            (count < worker->parameter_count && !module->state_spec) ||
            worker->parameter_count > XR_RBC_REGISTER_PARAMETER_MAX ||
            count > registers - a - 1 || worker->result_kind != XR_RBC_BITS ||
            worker->capture_count || (worker->state_capture && !rbc_state_only_worker(module, index)) ||
            worker->cleanup_only || worker->generator_element ||
            worker->spill_parameter_count || worker->aggregate_parameter_count || worker->aggregate_result_type ||
            rbc_requires_typed_call(module, index)) return false;
        const XrRbcCallableType *signature = worker->callable ?
            &module->callable_types[worker->callable - 1] : NULL;
        if (signature && (signature->result.kind != XR_RBC_CALLABLE_SCALAR ||
            signature->result.type != (worker->unit_result ? XR_POD_UNIT : worker->bool_result ? XR_POD_BOOL : XR_POD_I64) ||
            signature->parameter_count != count))
            return false;
        for (uint32_t p = 0; p < count; ++p) {
            if (signature && (signature->parameters[p].value.kind != XR_RBC_CALLABLE_SCALAR ||
                signature->parameters[p].value.type != XR_POD_I64 || signature->parameters[p].mode))
                return false;
            if (rbc_register_kind(worker, p) != XR_RBC_BITS ||
                function->register_kinds[registers - count + p] != XR_RBC_CALL_WINDOW) return false;
        }
        break;
    }
    case XR_RBC_TASK_AWAIT:
        if (a >= registers || b >= registers || !function->register_kinds) return false;
        if (xr_rbc_consuming_await(c)) {
            if (remaining <= 1 || function->cleanup_only) return false;
            if (c == XR_RBC_AWAIT_OWNED_UNIT) return !a && function->register_kinds[b] == XR_RBC_TASK_UNIT;
            if (c == XR_RBC_AWAIT_OWNED_CAPTURE) return !a && function->register_kinds[b] == XR_RBC_TASK_CAPTURE &&
                xr_rbc_module_code_owner(module);
            return (function->register_kinds[b] == XR_RBC_TASK_I64 || function->register_kinds[b] == XR_RBC_TASK_BOOL) &&
                (function->register_kinds[a] == XR_RBC_BITS || function->register_kinds[a] == XR_RBC_CALL_WINDOW);
        }
        if (c == XR_RBC_AWAIT_COMPLETION) {
            if (a || !xr_rbc_task_kind(function->register_kinds[b])) return false;
        } else if (function->register_kinds[b] == XR_RBC_TASK_UNIT) {
            if (a || c != XR_RBC_AWAIT_UNIT) return false;
        } else if (function->register_kinds[b] == XR_RBC_TASK_STRING || function->register_kinds[b] == XR_RBC_TASK_ARRAY_I64 ||
            function->register_kinds[b] == XR_RBC_TASK_CAPTURE) {
            if (a || c != XR_RBC_AWAIT_MANAGED || !xr_rbc_module_code_owner(module)) return false;
        } else if ((function->register_kinds[b] != XR_RBC_TASK_I64 && function->register_kinds[b] != XR_RBC_TASK_BOOL) || c ||
            (function->register_kinds[a] != XR_RBC_BITS && function->register_kinds[a] != XR_RBC_CALL_WINDOW)) return false;
        break;
    case XR_RBC_TASK_TRACK:
        return remaining > 1 && !function->cleanup_only && a < registers && !c &&
            (rbc_register_kind(function,a) == XR_RBC_TASK_UNIT || rbc_register_kind(function,a) == XR_RBC_TASK_I64 ||
                rbc_register_kind(function,a) == XR_RBC_TASK_CAPTURE || rbc_register_kind(function,a) == XR_RBC_TASK_BOOL) &&
            rbc_immediate_spawn(module, function, pc, a, false);
    case XR_RBC_THREAD_JOIN:
        /* As TASK_AWAIT, but the caller blocks instead of suspending. */
        if (a >= registers || b >= registers || !function->register_kinds) return false;
        if (function->register_kinds[b] == XR_RBC_TASK_UNIT) {
            if (a || c != XR_RBC_AWAIT_UNIT) return false;
        } else if (function->register_kinds[b] == XR_RBC_TASK_STRING || function->register_kinds[b] == XR_RBC_TASK_ARRAY_I64) {
            if (a || c != XR_RBC_AWAIT_MANAGED || !xr_rbc_module_code_owner(module)) return false;
        } else if ((function->register_kinds[b] != XR_RBC_TASK_I64 && function->register_kinds[b] != XR_RBC_TASK_BOOL) || c ||
            (function->register_kinds[a] != XR_RBC_BITS && function->register_kinds[a] != XR_RBC_CALL_WINDOW)) return false;
        break;
    case XR_RBC_THREAD_DONE:
        if (a >= registers || b >= registers || c || !function->register_kinds ||
            rbc_register_kind(function, a) != XR_RBC_BITS || !xr_rbc_task_kind(rbc_register_kind(function, b))) return false;
        break;
    case XR_RBC_TASK_TIMEOUT_UNIT:
        return xr_rbc_module_code_owner(module) && !function->cleanup_only && a < registers && b < registers && c < registers &&
            rbc_register_kind(function,a) == XR_RBC_BITS && rbc_register_kind(function,b) == XR_RBC_TASK_UNIT &&
            rbc_register_kind(function,c) == XR_RBC_BITS;
    case XR_RBC_TASK_AWAIT_DISCARD_GUARD:
        return xr_rbc_module_code_owner(module) && a < registers && b < registers && !c &&
            rbc_register_kind(function, a) == XR_RBC_BITS && xr_rbc_task_kind(rbc_register_kind(function, b));
    case XR_RBC_TASK_GUARDED_I64:
        return xr_rbc_module_code_owner(module) && a < registers && b < registers && !c &&
            rbc_register_kind(function, a) == XR_RBC_BITS && rbc_register_kind(function, b) == XR_RBC_TASK_I64;
    case XR_RBC_TASK_AWAIT_RAISE: case XR_RBC_TASK_AWAIT_RAISE_BORROWED:
        return xr_rbc_module_code_owner(module) && a < registers && !b && !c &&
            xr_rbc_task_kind(rbc_register_kind(function, a));
    case XR_RBC_SLEEP:
        /* The durationless form uses the compiler's owned continuation. */
        if (b > 1 || c ||
            (b ? a || !xr_rbc_module_code_owner(module) :
                a >= registers || rbc_register_kind(function, a) != XR_RBC_BITS)) return false;
        break;
    case XR_RBC_TASK_YIELD:
        return xr_rbc_module_code_owner(module) && !function->cleanup_only && !function->generator_element && !a && !b && !c;
    case XR_RBC_SLEEP_GUARD: case XR_RBC_SLEEP_RAISE:
        if (!xr_rbc_module_code_owner(module) ||
            function->spill_count - function->reference_spill_count - function->spill_parameter_count <
                XR_RBC_SLEEP_FAILURE_SLOTS) return false;
        if (op == XR_RBC_SLEEP_RAISE) return !a && !b && !c;
        return a < registers && c <= 1 && rbc_register_kind(function, a) == XR_RBC_BITS &&
            (c ? b == 0 : b < registers && rbc_register_kind(function, b) == XR_RBC_BITS);
    case XR_RBC_CHANNEL_SEND_RAISE: case XR_RBC_TASK_RAISE_CANCEL: return xr_rbc_module_code_owner(module) && !a && !b && !c;
    case XR_RBC_TEST_BEGIN_DEADLINE_UNWIND: case XR_RBC_TEST_RAISE_DEADLINE: {
        const XrRbcCodeOwner *owner = xr_rbc_module_code_owner(module);
        size_t ordinal = (size_t)(function - module->functions);
        if (!owner || !owner->deadline_roots || owner->functions != module->functions ||
            ordinal >= owner->function_count || !owner->deadline_roots[ordinal] || function->cleanup_only || b || c)
            return false;
        if (op == XR_RBC_TEST_RAISE_DEADLINE) return !a;
        if (a >= registers || rbc_register_kind(function, a) != XR_RBC_BITS) return false;
        break;
    }
    case XR_RBC_TASK_BEGIN_CANCEL_UNWIND:
        if (!xr_rbc_module_code_owner(module) || a >= registers || b || c || rbc_register_kind(function,a) != XR_RBC_BITS) return false;
        break;
    case XR_RBC_TASK_CHECK_CANCELLED:
        if (a || b || c) return false;
        break;
    case XR_RBC_REPLACED_ERROR_LEAVE:
        if (!xr_rbc_module_code_owner(module) || a || b || c) return false;
        break;
    case XR_RBC_TASK_MASK_CLEANUP: case XR_RBC_TASK_RESTORE_CLEANUP:
        if (!xr_rbc_module_code_owner(module) || a || b || c) return false;
        break;
    case XR_RBC_TASK_IS_MAIN: case XR_RBC_CONTEXT_CAPTURE:
        if (a >= registers || b || c || rbc_register_kind(function, a) != XR_RBC_BITS) return false;
        break;
    case XR_RBC_TASK_CANCEL:
    case XR_RBC_TASK_RELEASE:
    case XR_RBC_TASK_UNWIND_RELEASE:
        if (a >= registers || index || !function->register_kinds ||
            !xr_rbc_task_handle(function->register_kinds[a]) ||
            (op == XR_RBC_TASK_UNWIND_RELEASE && !xr_rbc_module_code_owner(module))) return false;
        break;
    case XR_RBC_CALL:
        if (a >= registers || index >= module->function_count ||
            rbc_requires_typed_call(module,index) ||
            module->functions[index].callable || module->functions[index].generator_element ||
            module->functions[index].aggregate_parameter_count || module->functions[index].aggregate_result_type ||
            a + 1 + module->functions[index].parameter_count != registers) return false;
        break;
    case XR_RBC_CALLN: {
        if (index >= module->native_count) return false;
        XrRbcNativeShape shape = xr_rbc_native_shape(module->natives[index]);
        if (!shape.window_inputs || a + shape.window_inputs >= registers) return false;
        if (shape.requires_typed_window) {
            if (!function->register_kinds) return false;
            for (uint32_t p = 0; p <= shape.window_inputs; ++p)
                if (function->register_kinds[a + p] != XR_RBC_CALL_WINDOW) return false;
        }
        break;
    }
    case XR_RBC_PACKAGE_CALL_I64:
        if (a >= registers || rbc_register_kind(function, a) != XR_RBC_BITS ||
            !xr_rbc_package_i64_binding(xr_rbc_module_code_owner(module), index)) return false;
        break;
    case XR_RBC_ARITHMETIC_PANIC:
        return !a && xr_rbc_arithmetic_panic_code(index) && function->source_ids &&
            function->source_id_count == function->code_count && function->source_ids[pc] != 0;
    case XR_RBC_RET: case XR_RBC_RET0: {
        const XrRbcValueCode *value_code = rbc_value_code(module, function);
        const XrtValueImage *image = xr_rbc_module_value_image(module);
        uint32_t type = rbc_result_value_type(value_code);
        if ((value_code && value_code->error_type) || function->callable || function->aggregate_result_type ||
            rbc_requires_typed_value(image, type)) return false;
        if (op==XR_RBC_RET0) return xr_rbc_word_base(word)==XR_RBC_RET0;
        return !function->unit_result && a < registers && !(word >> 16) &&
            (function->result_kind == XR_RBC_BITS || function->result_kind == XR_RBC_SLICE_I64 ||
                function->result_kind == XR_RBC_BOXED || function->result_kind == XR_RBC_STRING);
    }
    default:
        return false;
    }
    // Every possible successor must remain within the validated function,
    // even when the instruction or comparison's false edge is unreachable.
    return remaining > (comparison ? 2u : 1u);
}

#include "xrbc_string_admission.inc.c"

static XrRbcStatus xr_rbc_module_valid(const XrRbcModule *module) {
    XrRbcCodeLease lease = module->code_lease;
    if (lease.owner ? !lease.retain || !lease.release : lease.retain || lease.release)
        return XR_RBC_INVALID;
    for (size_t t = 0; t < module->aggregate_type_count; ++t) {
        XrRbcAggregateLayout layout;
        if (!xr_rbc_aggregate_type_valid(module, (uint32_t)t) ||
            !xr_rbc_aggregate_layout(module->aggregate_types[t], &layout)) return XR_RBC_INVALID;
    }
    for (size_t i = 0; i < module->literal_count; ++i)
        if (module->literals[i].length == SIZE_MAX ||
            (module->literals[i].length && !module->literals[i].bytes)) return XR_RBC_INVALID;
    // Validate descriptors before using any call target's parameter count.
    const XrRbcCodeOwner *owner=xr_rbc_module_code_owner(module);
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function=&module->functions[f];
        if (function->bool_result && (function->unit_result || function->result_kind != XR_RBC_BITS)) return XR_RBC_INVALID;
        if (function->generator_element && (!owner || (function->generator_element != XRT_VALUE_I64 &&
            function->generator_element != XRT_VALUE_RUNE))) return XR_RBC_INVALID;
        if ((function->cleanup_only && !owner) || (!xr_rbc_function_valid(function) &&
            !xr_rbc_typed_container_function_valid(module,function))) return XR_RBC_INVALID;
    }
    if (!owner && !rbc_callable_signatures_valid(module)) return XR_RBC_INVALID;
    XrRbcStatus borrowed=rbc_borrowed_values_admit(module);
    if (borrowed!=XR_RBC_OK) return borrowed;
    if (!rbc_callable_metadata_valid(module) || !rbc_callable_image_valid(module)) return XR_RBC_INVALID;
    for (size_t f = 0; f < module->function_count; ++f)
        if (!rbc_aggregate_metadata_valid(module, &module->functions[f])) return XR_RBC_INVALID;
    if (!xr_rbc_state_layout_valid(module)) return XR_RBC_INVALID;
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        if (!rbc_aggregate_calls_valid(module, function)) return XR_RBC_INVALID;
        for (size_t pc = 0; pc < function->code_count; ++pc)
            if (!xr_rbc_instruction_valid(module, function, pc)) return XR_RBC_INVALID;
        XrRbcStatus status = xr_rbc_strings_valid(module, function);
        if (status != XR_RBC_OK) return status;
    }
    return rbc_field_ref_targets_valid(module);
}

static bool xr_rbc_source_maps_valid(const XrRbcModule *module, const XrtLocationOwner *locations) {
    // An unreachable callee must not hide invalid IDs until after guest effects.
    size_t count = xrt_locations_count(locations);
    for (size_t f = 0; f < module->function_count; ++f) {
        const XrRbcFunction *function = &module->functions[f];
        if (!function->source_ids) {
            if (function->source_id_count) return false;
            continue;
        }
        if (!function->source_id_count || function->source_id_count != function->code_count)
            return false;
        for (size_t pc = 0; pc < function->source_id_count; ++pc)
            if (function->source_ids[pc] > count) return false;
    }
    return true;
}

XR_FUNC XrRbcStatus xr_rbc_module_admit(const XrRbcModule *module, const XrtLocationOwner *locations) {
    if (!module || !module->functions || !module->function_count || !locations ||
        (module->native_count && !module->natives) || module->native_count > 65536 ||
        (module->literal_count && !module->literals) || module->literal_count > 65536 ||
        (module->aggregate_type_count && !module->aggregate_types) || module->aggregate_type_count > UINT32_MAX ||
        module->aggregate_type_count > SIZE_MAX / sizeof(*module->aggregate_types))
        return XR_RBC_INVALID;
    XrRbcStatus status = xr_rbc_module_valid(module);
    if (status != XR_RBC_OK) return status;
    const XrRbcCodeOwner *code = xr_rbc_module_code_owner(module);
    if ((code && code->package_i64 && code->locations != locations) ||
        !xr_rbc_source_maps_valid(module, locations)) return XR_RBC_INVALID;
    for (size_t i = 0; i < module->native_count; ++i)
        if (!xr_rbc_native_shape(module->natives[i]).window_inputs) return XR_RBC_INVALID;
    return XR_RBC_OK;
}

static int64_t xr_rbc_signed(uint64_t bits) {
    // Avoid implementation-defined unsigned-to-signed conversion.
    return bits <= INT64_MAX ? (int64_t) bits : -1 - (int64_t) ~bits;
}

static uint64_t xr_rbc_shift_right(uint64_t bits, uint64_t amount) {
    unsigned shift = (unsigned) (amount & 63);
    uint64_t result = bits >> shift;
    if (shift && (bits >> 63))
        result |= UINT64_MAX << (64 - shift);
    return result;
}

/* The VM's call stack is its register file and frames, which grow on the
 * heap. Past this multiple of a native thread's stack a call ends the
 * program as a stack overflow does natively; depths differ between the two. */
#define XR_RBC_STACK_SCALE 32u

static void rbc_stack_frame(XrtStackReport *report, const XrRbcFunction *function) {
    static const char unnamed[] = "<unnamed>";
    if (function->name) xrt_stack_report_frame(report, function->name, function->name_length);
    else xrt_stack_report_frame(report, unnamed, sizeof(unnamed) - 1);
}

static XR_NORET void rbc_stack_overflow(const XrRbcModule *module, const XrRbcStack *stack,
    const XrRbcFunction *callee) {
    XrtStackReport report;
    xrt_stack_report_begin(&report);
    rbc_stack_frame(&report, callee);
    for (size_t depth = stack->depth; depth; --depth)
        rbc_stack_frame(&report, &module->functions[stack->frames[depth - 1].function]);
    xrt_stack_report_end(&report);
}

static bool rbc_stack_fits(size_t slots, size_t frames) {
    size_t thread = xrt_stack_thread_bytes();
    size_t limit = thread > SIZE_MAX / XR_RBC_STACK_SCALE ? SIZE_MAX : thread * XR_RBC_STACK_SCALE;
    if (slots > limit / sizeof(XrRbcRegister)) return false;
    return frames <= (limit - slots * sizeof(XrRbcRegister)) / sizeof(XrRbcFrame);
}

static bool xr_rbc_call_reserve(const XrRbcModule *module, XrRbcStack *stack, size_t base,
    const XrRbcFunction *callee) {
    if (base > SIZE_MAX - callee->register_count ||
        stack->cell_count > SIZE_MAX - callee->cell_count ||
        stack->spill_count > SIZE_MAX - callee->spill_count || stack->depth == SIZE_MAX)
        return false;
    if (!rbc_stack_fits(base + callee->register_count, stack->depth + 1))
        rbc_stack_overflow(module, stack, callee);
    return xr_rbc_reserve(stack, base + callee->register_count, stack->depth + 1,
        stack->cell_count + callee->cell_count, stack->spill_count + callee->spill_count);
}

static XrRbcRegister *xr_rbc_cell(XrRbcStack *stack, const XrRbcModule *module,
    uint64_t handle, XrRbcRegisterKind expected) {
    if (!handle || handle > stack->cell_count) return NULL;
    size_t index = (size_t)handle - 1;
    // A later constructor does not initialize earlier reserved ordinals.
    // Each active owner must also have executed that exact slot's NEW.
    for (size_t depth = stack->depth; depth; --depth) {
        const XrRbcFrame *frame = &stack->frames[depth - 1];
        const XrRbcFunction *owner = &module->functions[frame->function];
        if (frame->initialized_cells && index >= frame->cell_base &&
            index-frame->cell_base<owner->cell_count && stack->cell_ready[index]) {
            XrRbcRegisterKind actual = owner->cell_kinds ? owner->cell_kinds[index - frame->cell_base] : XR_RBC_BITS;
            if (actual != expected) return NULL;
            return &stack->cells[index];
        }
    }
    return NULL;
}

#include "xrbc_state_execute.inc.c"
#include "xrbc_aggregate_execute.inc.c"
#include "xrbc_aggregate_call.inc.c"
#include "xrbc_owned_function.inc.c"
/* Cleanup bodies are explicit calls. Their ordinary and nested callees share
 * the mask for as long as the cleanup frame remains on this stack. The
 * runtime's waits, scopes and cancellation unwinding read the execution's own
 * mask instead, which compiled code raises around every cleanup call
 * (TASK_MASK_CLEANUP) and sets back from these frames once it returns
 * (TASK_RESTORE_CLEANUP). */
static bool rbc_task_cancel_masked(const XrRbcModule *module, const XrRbcStack *stack) {
    for (size_t depth = stack->depth; depth; --depth)
        if (module->functions[stack->frames[depth - 1].function].cleanup_only) return true;
    return false;
}
static XrtManagedStatus rbc_reserve_task_owners(XrRbcStack *stack, const XrRbcFunction *function, size_t pc) {
    XrtManagedStatus status = rbc_reserve_frame_task(stack);
    if (status != XRT_MANAGED_OK) return status;
    if (pc >= function->code_count || xr_rbc_word_op(function->code[pc]) != XR_RBC_TASK_TRACK)
        return XRT_MANAGED_OK;
    uint32_t count = stack->entries[stack->frames[stack->depth - 1].function].task_owner_slots;
    if (count <= stack->task_owners.count) return XRT_MANAGED_OK;
    for (uint32_t slot = 0; slot < stack->task_owners.count; ++slot)
        if (stack->task_owners.slots[slot]) return XRT_MANAGED_ARGUMENT;
    XrtTaskHandle *slots = stack->inline_task_owners;
    if (count > sizeof(stack->inline_task_owners) / sizeof(*slots)) {
        slots = xr_calloc(count, sizeof(*slots));
        if (!slots) return XRT_MANAGED_OOM;
    }
    if (stack->task_owners.slots != stack->inline_task_owners) xr_free(stack->task_owners.slots);
    stack->task_owners = (XrtTaskLocalOwners){slots, count, false};
    return XRT_MANAGED_OK;
}

static uint32_t rbc_tracked_task_slot(const XrRbcStack *stack, XrtTaskHandle task) {
    if (task)
        for (uint32_t slot = 0; slot < stack->task_owners.count; ++slot)
            if (stack->task_owners.slots[slot] == task) return slot;
    return XRT_TASK_LOCAL_OWNER_MAX;
}

static void rbc_drop_waits(XrRbcStack *stack) {
    xrt_native_channel_i64_wait_drop(&stack->channel_wait);
    xrt_native_channel_i64_select_drop(&stack->selection);
    xrt_native_sleep_drop(&stack->sleep);
    xrt_native_resolve_drop(&stack->resolver);
    xrt_sched_local_owners_drop(stack->scheduler, stack->task_owners);
    xrt_native_connect_drop(&stack->connector);
    xrt_native_accept_drop(&stack->acceptor);
    xrt_native_net_tcp_read_drop(&stack->tcp_read);
    xrt_net_read_into_drop(&stack->net_read_into);
    xrt_native_net_tcp_write_drop(&stack->tcp_write);
    xrt_native_net_udp_send_drop(&stack->udp_send);
    xrt_native_net_udp_receive_drop(&stack->udp_receive);
#ifdef XR_PRODUCT_NET_TLS
    xrt_native_net_tls_handshake_drop(&stack->tls_handshake);
    xrt_native_net_tls_read_drop(&stack->tls_read);
    xrt_native_net_stream_read_drop(&stack->stream_read);
    xrt_native_net_stream_write_drop(&stack->stream_write);
#endif
    xrt_native_pipe_drop(&stack->pipe_wait);
    xrt_native_once_gate_drop(&stack->once_wait);
    if (stack->timeout_wait) {
        (void)xrt_sched_unwind_release(stack->scheduler,stack->timeout_wait);
        stack->timeout_wait = 0;
    }
}
/* Each returns whether it left a failure pending. */
static bool rbc_deliver_cancel(XrRbcStack *stack, XrtTaskResult cancelled, uint32_t source) {
    rbc_drop_waits(stack);
    if (!cancelled.source_id) cancelled.source_id = source;
    return xrt_native_task_result_status(cancelled, source) != XRT_STATUS_OK;
}
static bool rbc_cancel_point(const XrRbcModule *module, XrRbcStack *stack, uint32_t source) {
    /* This instruction already observed cancellation before parking. Consume
     * its winning dependency before observing a later cancellation request. */
    if (stack->resuming_wait) {
        stack->resuming_wait = false;
        return false;
    }
    XrtTaskResult cancelled = {0};
    return !rbc_task_cancel_masked(module, stack) && xrt_native_task_take_cancel(source, &cancelled) &&
        rbc_deliver_cancel(stack, cancelled, source);
}
static bool rbc_timeout_poll(XrRbcStack *stack, XrtTaskHandle input,
    uint64_t duration, uint32_t source, XrtTaskResult *result) {
    if (!stack->timeout_wait) {
        int64_t milliseconds;
        memcpy(&milliseconds,&duration,sizeof(milliseconds));
        stack->timeout_wait = xrt_native_task_timeout_start(input,milliseconds,source,NULL,NULL);
        if (!stack->timeout_wait) return false;
    }
    bool ready = false;
    XrtManagedStatus status = xrt_sched_poll(stack->scheduler,stack->timeout_wait,&ready,result);
    if (status != XRT_MANAGED_OK) {
        XrtManagedStatus release = xrt_sched_unwind_release(stack->scheduler, stack->timeout_wait);
        stack->timeout_wait = 0;
        XR_CHECK(release == XRT_MANAGED_OK, "a failed timeout poll retires its observation");
        (void)xrt_fail_managed(xrt_exec_current(), status, source);
        return false;
    }
    if (!ready) {
        stack->task_wait = stack->timeout_wait;
        stack->task_wait_source = source;
    }
    return ready;
}

/* A pending channel operation owns the endpoint and queued message until
 * this same bytecode word resumes. Keep only the token in the activation:
 * a result register or typed value home may move between VM calls. */
static bool rbc_channel_i64_block(XrRbcStack *stack, XrtManagedHeader *endpoint,
    bool send, int64_t *value, XrtChannelResult *outcome, uint32_t source) {
    XrtChannelI64Result result;
    if (stack->channel_wait.ready) {
        result = xrt_native_channel_i64_finish_status(&stack->channel_wait, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return false;
    } else {
        XrtExec *exec = xrt_exec_current();
        result = xrt_channel_i64_begin(exec, endpoint, send, send ? *value : 0, &stack->channel_wait, source);
        /* A failed operation leaves its failure pending for the word. */
        if (exec->status != XRT_STATUS_OK) return false;
        if (stack->channel_wait.ready) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->channel_wait.ready;
            stack->task_wait_source = source;
            return false;
        }
    }
    if (send) *outcome = XRT_CHANNEL_SENT;
    else if (result.tag == 0) {
        *outcome = XRT_CHANNEL_VALUE;
        *value = result.value;
    } else *outcome = XRT_CHANNEL_CLOSED;
    return true;
}

typedef struct {
    XrtManagedHeader *owner;
    XrtExternalOwner place;
    union { uint64_t bits; const XrtFunction *function; };
    bool callable;
    bool busy;
    bool task; /* bits name a Task handle whose owner this argument holds */
} RbcTaskArgument;

typedef struct RbcTaskArguments {
    XrRbcExecution *root;
    XrtScheduler *scheduler;
    XrtBillingOwner *billing;
    uint32_t count, worker, source, references, error_type;
    bool publishes_net_handle;
    size_t bytes;
} RbcTaskArguments;

static RbcTaskArgument *rbc_task_args(RbcTaskArguments *args) {
    return (RbcTaskArgument *)(args + 1);
}
XR_STATIC_ASSERT(sizeof(RbcTaskArguments) % _Alignof(RbcTaskArgument) == 0,
    "task argument headers align their trailing formals");
static bool rbc_spawn_group(const XrRbcStack *, const XrRbcFunction *, size_t pc, RbcTaskGroup **);
static bool rbc_scope_submit_status(const RbcTaskGroup *, XrtManagedStatus, uint32_t source);
static void rbc_guard_failed_at_landing(XrRbcStack *);
/* Whether a recovered caller takes the failure at its landing; otherwise
 * the interpreter leaves with it. */
static bool rbc_fail_resume(const XrRbcModule *module, XrRbcStack *stack) {
    XrRbcFrame *caller = stack->depth ? &stack->frames[stack->depth - 1] : NULL;
    if (!caller || !module->functions[caller->function].recovered || !caller->landing) return false;
    if (stack->guarded_calls) rbc_guard_failed_at_landing(stack);
    caller->pc = caller->landing;
    caller->landing = 0;
    return true;
}

/* A PRINT line formats each scalar operand into its own text slot; a String
 * operand lends its bytes in place. Lines longer than RBC_PRINT_INLINE
 * operands take one temporary block for their pieces and slots. */
enum { RBC_PRINT_INLINE = 16 };
typedef struct RbcPrintLine {
    XrtPrintPiece *pieces;
    char (*text)[XRT_PRINT_TEXT_MAX];
    XrtPrintPiece inline_pieces[RBC_PRINT_INLINE];
    char inline_text[RBC_PRINT_INLINE][XRT_PRINT_TEXT_MAX];
} RbcPrintLine;

static bool rbc_print_open(RbcPrintLine *line, uint32_t count) {
    line->pieces = line->inline_pieces;
    line->text = line->inline_text;
    if (count <= RBC_PRINT_INLINE) return true;
    XrtPrintPiece *block = xr_malloc((size_t)count * (sizeof(XrtPrintPiece) + XRT_PRINT_TEXT_MAX));
    if (!block) return false;
    line->pieces = block;
    line->text = (char (*)[XRT_PRINT_TEXT_MAX])(void *)(block + count);
    return true;
}

/* True when the line failed to print; the failure is pending. */
static bool rbc_print_close(RbcPrintLine *line, uint32_t count, uint32_t source) {
    bool failed = xrt_print_line(line->pieces, count, source);
    if (line->pieces != line->inline_pieces) xr_free(line->pieces);
    return failed;
}

/* Registers keep a U8 zero-extended, so it prints as an I64. */
static XrtPrintPiece rbc_print_scalar(char *text, uint32_t kind, uint64_t bits, uint32_t source) {
    switch (kind) {
    case XR_RBC_PRINT_BOOL: return bits ? (XrtPrintPiece){"true", 4} : (XrtPrintPiece){"false", 5};
    case XR_RBC_PRINT_F64: return (XrtPrintPiece){text, xrt_print_text_f64(text, bits)};
    case XR_RBC_PRINT_RUNE: return (XrtPrintPiece){text, xrt_print_text_rune(text, bits, source)};
    default: {
        int64_t value;
        memcpy(&value, &bits, sizeof(value));
        return (XrtPrintPiece){text, xrt_print_text_i64(text, value)};
    }
    }
}

/* The scalar PRINT word: constants[shape] is the operand count, then one
 * descriptor per operand, register in the low byte and print kind above it. */
static XR_NOINLINE XrRbcStatus rbc_print_registers(const XrRbcFunction *function, const XrRbcRegister *registers,
    uint32_t shape, uint32_t source) {
    const uint64_t *operands = function->constants + shape;
    uint32_t count = (uint32_t)operands[0];
    RbcPrintLine line;
    if (!rbc_print_open(&line, count)) return rbc_fail_managed(XRT_MANAGED_OOM, source);
    for (uint32_t n = 0; n < count; ++n) {
        uint64_t operand = operands[n + 1];
        line.pieces[n] = rbc_print_scalar(line.text[n], (uint32_t)xr_rbc_print_kind(operand),
            registers[xr_rbc_print_register(operand)].bits, source);
    }
    return rbc_print_close(&line, count, source) ? rbc_failure_pending : XR_RBC_OK;
}
#include "xrbc_value_execute.inc.c"

static XrtTaskStep xr_rbc_task_start(void *, uint32_t, const int64_t *, uint32_t);
static XrtManagedStatus rbc_submit_scalar_task(const XrRbcModule *, XrRbcStack *, uint32_t, const int64_t *, uint32_t, uint32_t,
    XrtTaskScope *, XrtTaskHandle *, bool main);

/* Records a failed scheduler operation; true when it failed. */
static bool rbc_task_failed(XrtManagedStatus status, uint32_t source) {
    if (XR_LIKELY(status == XRT_MANAGED_OK)) return false;
    (void)xrt_fail_managed(xrt_exec_current(), status, source);
    return true;
}
/* A released handle may leave a task failure nobody observed; the root takes
 * it at this edge as the generated release entry does. */
static bool rbc_task_unobserved(XrtScheduler *s) {
    if (s->disposing) return false;
    XrtExec *exec = xrt_exec_current();
    return xrt_sched_unobserved_fail(exec, s) != XRT_STATUS_OK;
}

#include "xrbc_task_scope.inc.c"

/* Keep dispatch handlers independent of unrelated cold code placement. MSVC
 * uses a dedicated executable section because its function alignment attribute
 * applies only to data. Other providers retain their cache-line alignment. */
#if defined(_MSC_VER) && !defined(__clang__)
__declspec(code_seg(".xrayvm"))
#elif defined(__clang__) || defined(__GNUC__)
XR_ALIGN(64)
#endif
static XrRbcStatus xr_rbc_execute(const XrRbcModule *module, XrRbcStack *stack,
    const XrtLocationOwner *locations, XrRbcRegister *result, const XrRbcEntry *entries) {
    (void)locations;
    XR_DCHECK(stack->call_locations==locations,"prepared native calls borrow the retained source owner");
    const XrRbcFunction *function;
    const uint32_t *code;
    const uint64_t *constants;
    XrRbcFrame *frame;
    XrRbcRegister *registers;
    size_t pc;
    uint32_t instruction, op;
    // Dispatch mechanics follow the existing register interpreter: each
    // handler owns its next fetch on compilers supporting labels as values.
#include "xrbc_dispatch.inc.c"
}

/* A billed activation owns the sealed module lease. Only this activation's
 * registers and bounded one-frame stack are mutable on its executor. No
 * parent register bank, value root, module state or scheduler binding is
 * accessed by the worker. All retirement runs on the submitting owner. */
typedef struct RbcScalarActivation {
    _Alignas(XrRbcRegister) const XrRbcModule *module;
    uint32_t function;
} RbcScalarActivation;
_Static_assert(_Alignof(RbcScalarActivation)>=_Alignof(XrRbcRegister),
    "private register storage follows its aligned activation header");

static XrtTaskStep rbc_isolated_dispatch(void *context) {
    RbcScalarActivation *activation=context;
    XrRbcFrame frame={.function=activation->function};
    XrRbcStack stack={.slots=(XrRbcRegister *)(activation+1),.frames=&frame,.depth=1};
    XrRbcRegister result={0};
    XrRbcStatus status=xr_rbc_execute(activation->module,&stack,NULL,&result,NULL);
    /* A failed step leaves its failure pending for the scheduler. */
    if (status==rbc_failure_pending) return (XrtTaskStep){.failed=true};
    XR_CHECK(status==XR_RBC_OK && !stack.depth,"admitted scalar code returns through its private frame");
    XrtTaskStep completed={0};
    memcpy(&completed.result.value,&result.bits,sizeof(result.bits));
    return completed;
}
static void rbc_scalar_activation_drop(void *context) {
    RbcScalarActivation *activation=context;
    XrRbcCodeLease lease=activation->module->code_lease;
    lease.release(lease.owner);
    xrt_native_task_frame_free(activation);
}
static XrtManagedStatus rbc_submit_scalar_task(const XrRbcModule *module, XrRbcStack *stack, uint32_t worker,
    const int64_t *arguments, uint32_t count, uint32_t source, XrtTaskScope *scope, XrtTaskHandle *output, bool main) {
    const XrRbcFunction *function=&module->functions[worker];
    /* The scheduler resolves this ordinal in its task owner's Program. */
    if (function->state_capture && module != stack->task_owner->module) return XRT_MANAGED_ARGUMENT;
    const char *name=function->task_name_length ? function->task_name : NULL;
    if (main)
        return xrt_sched_spawn_main_at(stack->scheduler,xr_rbc_task_start,stack->task_owner,worker,arguments,count,
            source,name,function->task_name_length,scope,output);
    /* A pinned task waits on its own thread, which the scalar route has not. */
    if (stack->scheduler->requested_workers<2 || module!=stack->task_owner->module || !stack->entries[worker].isolated_scalar ||
        (source & XRT_TASK_SITE_PINNED))
        return xrt_sched_spawn_at(stack->scheduler,xr_rbc_task_start,stack->task_owner,worker,arguments,count,
            source,name,function->task_name_length,scope,output);
    if (count!=function->parameter_count) return XRT_MANAGED_ARGUMENT;
    void *storage=NULL;
    XrtManagedStatus status=xrt_sched_frame_allocate(stack->scheduler,
        sizeof(RbcScalarActivation)+(size_t)function->register_count*sizeof(XrRbcRegister),&storage);
    if (status!=XRT_MANAGED_OK) return status;
    RbcScalarActivation *activation=storage;
    if (!module->code_lease.retain(module->code_lease.owner)) {
        xrt_native_task_frame_free(activation);
        return XRT_MANAGED_REFCOUNT;
    }
    *activation=(RbcScalarActivation){.module=module,.function=worker};
    XrRbcRegister *registers=(XrRbcRegister *)(activation+1);
    for (uint32_t i=0;i<count;++i) memcpy(&registers[i].bits,&arguments[i],sizeof(arguments[i]));
    return xrt_sched_spawn_scalar_owned(stack->scheduler,rbc_isolated_dispatch,activation,
        rbc_scalar_activation_drop,source,name,function->task_name_length,scope,output);
}
static XrRbcStatus xr_rbc_prepare_state(XrRbcExecution *execution, bool inject,
    XrtModuleLayout *shared_layout, XrtModuleState *shared_state) {
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(&execution->values, &billing);
    const XrRbcModule *module = execution->module;
    XrRbcCodeLease code = execution->code_lease;
    if (status == XRT_MANAGED_OK) {
        if (shared_layout) {
            if (xrt_module_layout_retain(shared_layout)) execution->layout = shared_layout;
            else status = XRT_MANAGED_REFCOUNT;
        } else
            status = xrt_module_layout_new(billing, module->state_spec,
                (XrtManagedLease){code.owner, code.retain, code.release}, &execution->layout);
    }
    if (status == XRT_MANAGED_OK && inject && !shared_state)
        status = xrt_module_state_new(execution->layout, billing, &execution->state);
    if (status == XRT_MANAGED_OK && inject)
        status = xr_rbc_state_caches(execution->layout, shared_state ? shared_state : execution->state,
            &execution->stack.module_accesses);
    if (status == XRT_MANAGED_OK) {
        execution->stack.layout = execution->layout;
        xrt_native_values_borrow_literals(&execution->values,
            xrt_module_literal_registry(shared_state ? shared_state : execution->state));
    }
    return status == XRT_MANAGED_OK ? XR_RBC_OK :
        status == XRT_MANAGED_OOM ? XR_RBC_OUT_OF_MEMORY : XR_RBC_VALUE_FAILURE;
}

typedef struct RbcPrepareRequest {
    const XrtValueRoot *monitoring_parent;
    XrtValueRoot *main_task_parent;
    int64_t worker_execution_id;
    const XrtBillingOwner *session_monitoring_billing;
    const XrRbcModule *module;
    uint32_t entry;
    const uint64_t *arguments;
    size_t argument_count;
    XrtLocationOwner *locations;
    XrtFunction *owned_function;
    XrRbcOwnedJson *json_input;
    uint32_t json_capture_type;
    const XrtValuePlan *json_capture_plan;
    XrtModuleLayout *shared_layout;
    XrtModuleState *shared_state;
    /* A task makes its literals in the registry of the execution that runs
     * its scheduler: they are shared with every other task and outlive it. */
    XrtLiteralRegistry *literals;
    RbcTaskArguments *task_arguments;
    bool parallel, direct_task;
} RbcPrepareRequest;
static XrRbcStatus rbc_prepare(const RbcPrepareRequest *request, XrRbcExecution **output) {
    const XrRbcModule *module=request->module;
    uint32_t entry=request->entry;
    const uint64_t *arguments=request->arguments;
    size_t argument_count=request->argument_count;
    XrtLocationOwner *locations=request->locations;
    if (!output || *output || !locations || !module || !module->functions ||
        entry >= module->function_count || (argument_count && !arguments && !request->task_arguments))
        return XR_RBC_INVALID;
    const XrRbcFunction *function = &module->functions[entry];
    if (function->cleanup_only) return XR_RBC_INVALID;
    bool owned=request->owned_function!=NULL;
    const XrRbcOwnedJson *json_input = request->json_input;
    size_t captures = owned || request->parallel ? function->capture_count : 0;
    size_t prefix = captures + (json_input ? 1u : 0u);
    /* A State layout binds its own plans. Only an independent image can
     * receive the retained JSON plan through this owned host-entry route. */
    if (request->json_capture_type && ((!owned && !json_input) || module->state_spec)) return XR_RBC_INVALID;
    if (json_input && (owned || request->parallel || request->task_arguments || module->state_spec || function->callable))
        return XR_RBC_INVALID;
    if (!!request->shared_layout != !!request->shared_state ||
        (request->shared_state && (owned || !module->state_spec))) return XR_RBC_INVALID;
    bool session_state = request->shared_state && function->parameter_count &&
        rbc_register_kind(function, function->parameter_count - 1) == XR_RBC_STATE;
    bool inject_state = !owned && module->state_spec && (entry == module->state_entry || session_state);
    if (function->state_capture) {
        if (!inject_state) return XR_RBC_INVALID;
        if (!request->parallel &&
            !(request->direct_task && session_state && rbc_state_only_worker(module, entry))) return XR_RBC_INVALID;
    }
    const XrRbcValueCode *value_code=xr_rbc_module_value_code(module,entry);
    uint32_t worker_error_type = request->task_arguments ? request->task_arguments->error_type : 0;
    if (worker_error_type != (value_code ? value_code->error_type : 0) ||
        (worker_error_type && !xr_rbc_module_code_owner(module)))
        return XR_RBC_INVALID;
    for (uint32_t p=0;value_code && value_code->parameters && p<value_code->parameter_count;++p)
        if (rbc_value_i64_ref(module,value_code,value_code->parameters[p])) return XR_RBC_INVALID;
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    uint32_t result_type = rbc_result_value_type(value_code);
    bool inline_result = rbc_inline_tuple_result(image,result_type);
    bool json_result = rbc_json_capture_type(image, result_type);
    bool capture_result = xrt_value_image_capture_result(image, result_type);
    const XrRbcCodeOwner *owner=xr_rbc_code_owner_borrow((XrtManagedLease){module->code_lease.owner,
        module->code_lease.retain,module->code_lease.release});
    /* Typed errors own their true source location across root retirement.
     * A raw caller may still supply a map for ordinary admitted code. */
    const XrRbcCodeOwner *code_owner=xr_rbc_module_code_owner(module);
    if (code_owner && locations!=code_owner->locations && code_owner->value_codes) {
        for (size_t n=0;n<code_owner->function_count;++n)
            if (code_owner->value_codes[n] && code_owner->value_codes[n]->error_type) return XR_RBC_INVALID;
    }
    bool function_result=function->result_kind==XR_RBC_FUNCTION;
    XrtValueKind result_kind = rbc_image_value_kind(image, result_type);
    if (function->result_kind == XR_RBC_SLICE_I64 || function->result_kind == XR_RBC_BOXED ||
        rbc_callable_home_type(image, result_type) || result_kind==XRT_VALUE_CLASS ||
        (!owned && !request->task_arguments && !request->parallel && function->capture_count) ||
        function->aggregate_parameter_count || (inject_state && !function->parameter_count) ||
        (inline_result && (function->aggregate_result_type || function->result_kind != XR_RBC_BITS ||
            !xr_rbc_module_code_owner(module))) ||
        (capture_result && (!request->task_arguments || function->aggregate_result_type ||
            function->result_kind != XR_RBC_BITS || !code_owner || worker_error_type)) ||
        (json_result && (owned || json_input || module->state_spec || request->task_arguments ||
            function->aggregate_result_type || function->result_kind != XR_RBC_BITS || !code_owner)) ||
        prefix>function->parameter_count ||
        argument_count != (size_t)function->parameter_count + function->spill_parameter_count -
            prefix - (inject_state ? 1u : 0u) ||
        (function_result && (!owner || !image || !value_code || !value_code->homes ||
            !value_code->homes->result_type || value_code->homes->result_type>image->type_count ||
            image->types[value_code->homes->result_type-1].kind!=XRT_VALUE_FUNCTION)) ||
        (!inject_state && function->parameter_count &&
         rbc_register_kind(function, function->parameter_count - 1) == XR_RBC_STATE)) return XR_RBC_INVALID;
    if (request->task_arguments && (request->task_arguments->worker != entry ||
        request->task_arguments->count != argument_count || request->task_arguments->root->module != module))
        return XR_RBC_INVALID;
    for (size_t p = 0; !request->task_arguments && p < argument_count; ++p) {
        uint32_t parameter = (uint32_t)(prefix + p);
        uint32_t type = rbc_formal_value_type(value_code, parameter);
        if ((function->register_kinds && parameter < function->parameter_count &&
             function->register_kinds[parameter] != XR_RBC_BITS) ||
            rbc_requires_typed_value(image, type) || rbc_json_capture_type(image, type))
            return XR_RBC_INVALID;
    }
    if (function->callable && !request->task_arguments) {
        XrRbcCallableType type = module->callable_types[function->callable - 1];
        if (rbc_callable_needs_homes(type)) return XR_RBC_INVALID;
        for (size_t p = 0; p < argument_count; ++p)
            if (!xr_rbc_callable_scalar_valid(type.parameters[p].value, arguments[p])) return XR_RBC_INVALID;
    }
    XrRbcExecution *execution = xr_calloc(1, sizeof(*execution));
    if (!execution) return XR_RBC_OUT_OF_MEMORY;
    execution->stack.worker_error_type=worker_error_type;
    if (owned) {
        execution->owned_function=*request->owned_function;
        *request->owned_function=(XrtFunction){0};
        execution->stack.entry_function=&execution->owned_function;
    }
    if (module->code_lease.owner) {
        if (!module->code_lease.retain(module->code_lease.owner)) {
            xrt_managed_drop(execution->owned_function.owner);
            xr_free(execution);
            return XR_RBC_VALUE_FAILURE;
        }
        execution->code_lease = module->code_lease;
    }
    /* An authenticated code owner keeps its sealed description alive for this
     * execution's lease, and it equals the caller's descriptor field for field.
     * Run on it directly; only a raw descriptor needs a private copy. */
    const XrRbcCodeOwner *sealed = xr_rbc_module_code_owner(module);
    execution->module_snapshot = *module;
    execution->module = sealed ? sealed->module : &execution->module_snapshot;
    module = execution->module;
    execution->values.worker_execution_id = request->worker_execution_id;
    XrtManagedStatus monitor = XRT_MANAGED_OK;
    if (request->main_task_parent) {
        /* Root-affine tasks share the entry runner's allocation budget.
         * Their value caches, owned frames and unwind chains remain private. */
        XrtBillingOwner *billing = NULL;
        monitor = xrt_native_values_prepare(request->main_task_parent, &billing);
        if (monitor == XRT_MANAGED_OK)
            monitor = xrt_native_values_prepare_shared_billing(&execution->values, billing);
    } else if (request->monitoring_parent) {
        monitor = xrt_native_values_prepare_child(&execution->values, request->monitoring_parent);
    } else if (request->session_monitoring_billing) {
        monitor = xrt_native_values_prepare_in_domain(&execution->values, request->session_monitoring_billing);
    } else if (xr_rbc_module_tracks_live_values(module)) {
        execution->values.track_live_values = true;
        XrtBillingOwner *billing = NULL;
        monitor = xrt_native_values_prepare(&execution->values, &billing);
    }
    if (monitor != XRT_MANAGED_OK) {
        xr_rbc_execution_free(&execution);
        return monitor == XRT_MANAGED_OOM ? XR_RBC_OUT_OF_MEMORY : XR_RBC_VALUE_FAILURE;
    }
    if (json_input) {
        if (!xr_signed_rc_retain(&request->json_input->references)) {
            xr_rbc_execution_free(&execution);
            return XR_RBC_VALUE_FAILURE;
        }
        execution->json_input = request->json_input;
    }

    if (request->json_capture_type) {
        XrtBillingOwner *billing = NULL;
        XrtManagedStatus status = xrt_native_values_prepare(&execution->values, &billing);
        if (status == XRT_MANAGED_OK)
            status = xrt_value_image_bind_owned_json(billing, image,
                (XrtManagedLease){execution->code_lease.owner, execution->code_lease.retain,
                    execution->code_lease.release}, request->json_capture_type,
                request->json_capture_plan, &execution->stack.plans);
        if (status != XRT_MANAGED_OK) {
            xr_rbc_execution_free(&execution);
            return status == XRT_MANAGED_OOM ? XR_RBC_OUT_OF_MEMORY : XR_RBC_VALUE_FAILURE;
        }
    }
    execution->pending = xr_calloc(1, sizeof(*execution->pending));
    if (module->function_count > SIZE_MAX / sizeof(*execution->entries)) {
        xr_rbc_execution_free(&execution);
        return XR_RBC_OUT_OF_MEMORY;
    }
    execution->entries = xr_malloc(module->function_count * sizeof(*execution->entries));
    if (!execution->pending || !execution->entries || !xr_rbc_entries(module, execution->entries) ||
        !xr_rbc_reserve(&execution->stack, function->register_count, 1, function->cell_count,
            function->spill_count) ||
        !xrt_locations_retain(locations)) {
        xr_rbc_execution_free(&execution);
        return XR_RBC_OUT_OF_MEMORY;
    }
    execution->pending->locations = locations;
    execution->stack.call_locations=locations;
    execution->pending->status = XR_RBC_INVALID;
    execution->pending->result_kind = function->result_kind;
    execution->pending->bool_result = function->bool_result;
    execution->stack.entries = execution->entries;
    execution->stack.value_result = capture_result ? &execution->pending->capture_owner : &execution->pending->value.string;
    execution->stack.capture_result = execution->pending->capture_result = capture_result;
    execution->stack.function_result = &execution->pending->function;
    if (json_result) {
        const XrtValueImageType *row = &image->types[result_type - 1];
        if (row->size > SIZE_MAX - sizeof(XrRbcOwnedJson) || row->alignment > _Alignof(XrRbcOwnedJson)) {
            xr_rbc_execution_free(&execution);
            return XR_RBC_INVALID;
        }
        XrRbcOwnedJson *value = xr_calloc(1, sizeof(*value) + row->size);
        if (!value || !execution->code_lease.retain(execution->code_lease.owner)) {
            XrRbcStatus status = value ? XR_RBC_VALUE_FAILURE : XR_RBC_OUT_OF_MEMORY;
            xr_free(value);
            xr_rbc_execution_free(&execution);
            return status;
        }
        atomic_init(&value->references, -1);
        value->code = execution->code_lease;
        value->type = result_type;
        execution->pending->json_result = value;
        execution->pending->json_value_result = true;
        execution->stack.json_result = value;
    } else if (function->aggregate_result_type) {
        execution->pending->aggregate_type = module->aggregate_types[function->aggregate_result_type - 1];
        execution->pending->aggregate_bytes = xr_malloc(execution->pending->aggregate_type.physical.size);
        execution->pending->aggregate_types = xr_malloc(module->aggregate_type_count * sizeof(*module->aggregate_types));
        if (!execution->pending->aggregate_bytes || !execution->pending->aggregate_types) {
            xr_rbc_execution_free(&execution);
            return XR_RBC_OUT_OF_MEMORY;
        }
        memcpy(execution->pending->aggregate_types, module->aggregate_types,
            module->aggregate_type_count * sizeof(*module->aggregate_types));
        execution->pending->aggregate_type_count = module->aggregate_type_count;
        execution->stack.aggregate_result = execution->pending->aggregate_bytes;
    } else if (inline_result) {
        execution->pending->aggregate_bytes = xr_malloc(image->types[result_type - 1].size);
        if (!execution->pending->aggregate_bytes) {
            xr_rbc_execution_free(&execution);
            return XR_RBC_OUT_OF_MEMORY;
        }
        if (!execution->code_lease.retain(execution->code_lease.owner)) {
            xr_rbc_execution_free(&execution);
            return XR_RBC_VALUE_FAILURE;
        }
        execution->pending->inline_code = execution->code_lease;
        execution->pending->inline_image = image;
        execution->pending->inline_type = result_type;
        execution->stack.aggregate_result = execution->pending->aggregate_bytes;
    }
    if (module->state_spec) {
        XrRbcStatus status = xr_rbc_prepare_state(execution, inject_state || (request->parallel && request->shared_state),
            request->shared_layout, request->shared_state);
        if (status != XR_RBC_OK) {
            xr_rbc_execution_free(&execution);
            return status;
        }
    }
    if (request->literals) {
        XrtBillingOwner *billing = NULL;
        XrtManagedStatus status = xrt_native_values_prepare(&execution->values, &billing);
        if (status != XRT_MANAGED_OK) {
            xr_rbc_execution_free(&execution);
            return status == XRT_MANAGED_OOM ? XR_RBC_OUT_OF_MEMORY : XR_RBC_VALUE_FAILURE;
        }
        xrt_native_values_borrow_literals(&execution->values, request->literals);
    }
    xr_rbc_entry_clear(execution->stack.slots, &execution->entries[entry]);
    /* The host is the entry's caller: arguments past the register window go to
     * the spill parameters, which only a capture-free plain function declares. */
    for (size_t i = 0; i < argument_count; ++i) {
        const RbcTaskArgument *arg = request->task_arguments ? &rbc_task_args(request->task_arguments)[i] : NULL;
        uint64_t bits = arg ? (arg->owner ? 0 : arg->bits) : arguments[i];
        if (prefix + i < function->parameter_count) execution->stack.slots[prefix+i].bits = bits;
        else execution->stack.spills[function->reference_spill_count + (prefix + i - function->parameter_count)] =
            (XrRbcRegister){.bits = bits};
    }
    execution->task_state = request->shared_state ? request->shared_state : execution->state;
    if (inject_state) execution->stack.slots[captures + argument_count].state =
        request->shared_state ? request->shared_state : execution->state;
    if (function->reference_spill_count)
        memset(execution->stack.spills, 0, function->reference_spill_count * sizeof(*execution->stack.spills));
    execution->stack.frames[0] = (XrRbcFrame) {entry, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    xr_rbc_cells_begin(&execution->stack,0,function->cell_count);
    execution->stack.depth = 1;
    execution->stack.cell_count = function->cell_count;
    execution->stack.spill_count = function->spill_count;
    *output = execution;
    return XR_RBC_OK;
}

XR_FUNC XrRbcStatus xr_rbc_module_prepare_admitted(const XrRbcModule *module, uint32_t entry,
    const uint64_t *arguments, size_t argument_count, XrtLocationOwner *locations,
    XrRbcExecution **output) {
    RbcPrepareRequest request={.module=module,.entry=entry,.arguments=arguments,
        .argument_count=argument_count,.locations=locations};
    return rbc_prepare(&request,output);
}

XR_FUNC XrRbcStatus xr_rbc_module_prepare_test_action(const XrRbcModule *module, uint32_t entry,
    XrtLocationOwner *locations, XrtModuleLayout *layout, XrtModuleState *state,
    const XrtBillingOwner *monitoring_billing, XrRbcExecution **output) {
    if (!module || !!module->state_spec != !!state || (monitoring_billing && !state)) return XR_RBC_INVALID;
    RbcPrepareRequest request={.module=module,.entry=entry,.locations=locations,
        .shared_layout=layout,.shared_state=state,.session_monitoring_billing=monitoring_billing};
    return rbc_prepare(&request,output);
}

XR_FUNC XrRbcStatus xr_rbc_owned_function_prepare(const XrtFunction *borrowed,
    const uint64_t *arguments, size_t argument_count, XrRbcExecution **empty) {
    if (!borrowed || !borrowed->entry || !borrowed->owner || !empty || *empty ||
        (argument_count && !arguments)) return XR_RBC_INVALID;
    XrtFunction owned=*borrowed;
    if (!xrt_managed_retain(owned.owner)) return XR_RBC_VALUE_FAILURE;
    RbcOwnedFunction received={0};
    XrtManagedStatus native=rbc_owned_function_borrow(&owned,&received);
    XrRbcStatus status=native==XRT_MANAGED_OOM ? XR_RBC_OUT_OF_MEMORY : XR_RBC_INVALID;
    if (native==XRT_MANAGED_OK && received.entry->kind==XR_RBC_CALLABLE_ENTRY_CODE) {
        status=xr_rbc_module_admit(received.code->module,received.code->locations);
        if (status==XR_RBC_OK) {
            RbcPrepareRequest request={.module=received.code->module,.entry=received.function,
                .arguments=arguments,.argument_count=argument_count,
                .locations=received.code->locations,.owned_function=&owned,
                .json_capture_type=received.json_type,.json_capture_plan=received.json_plan};
            status=rbc_prepare(&request,empty);
        }
    }
    xrt_managed_drop(owned.owner);
    return status;
}

XR_FUNC XrRbcStatus xr_rbc_owned_json_prepare(XrRbcOwnedJson *value, XrRbcCodeLease receiver,
    uint32_t entry, XrRbcExecution **empty) {
    if (!value || !value->plan || receiver.owner != value->code.owner ||
        receiver.retain != value->code.retain || receiver.release != value->code.release)
        return XR_RBC_INVALID;
    const XrRbcCodeOwner *owner = value->code.owner;
    if (xr_rbc_module_code_owner(owner->module) != owner || entry >= owner->function_count ||
        !rbc_json_capture_type(owner->values, value->type) || owner->module->state_spec ||
        !xrt_value_json_input_valid(value->plan, rbc_owned_json_bytes(value)))
        return XR_RBC_INVALID;
    const XrRbcFunction *function = &owner->functions[entry];
    const XrRbcValueCode *code = xr_rbc_module_value_code(owner->module, entry);
    if (function->capture_count || function->parameter_count != 1 || function->spill_parameter_count ||
        rbc_register_kind(function, 0) != XR_RBC_BITS ||
        !rbc_callable_home_parameter(owner->module, code, 0, value->type) ||
        rbc_image_value_kind(owner->values, rbc_result_value_type(code)) != XRT_VALUE_I64)
        return XR_RBC_INVALID;
    RbcPrepareRequest request = {.module=owner->module, .entry=entry,
        .locations=owner->locations, .json_input=value,
        .json_capture_type=value->type, .json_capture_plan=value->plan};
    return rbc_prepare(&request, empty);
}

XR_FUNC XrRbcStatus xr_rbc_module_prepare(const XrRbcModule *module, uint32_t entry,
    const uint64_t *arguments, size_t argument_count, XrtLocationOwner *locations,
    XrRbcExecution **output) {
    if (!output || *output || !locations || !module || !module->functions ||
        entry >= module->function_count || (argument_count && !arguments))
        return XR_RBC_INVALID;
    XrRbcStatus status = xr_rbc_module_admit(module, locations);
    if (status != XR_RBC_OK) return status;
    return xr_rbc_module_prepare_admitted(module, entry, arguments, argument_count, locations, output);
}

static XrtManagedStatus rbc_argument_readonly(void *context, XrtPlaceAction action) {
    (void)context;
    return action==XRT_PLACE_BORROW || action==XRT_PLACE_COPY_FROM ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}

static bool xr_rbc_begin(XrRbcExecution *execution) {
    execution->pending->status = xr_rbc_values_begin(execution->module, &execution->stack,
        (uint32_t)execution->stack.frames[0].function, 0);
    if (execution->pending->status != XR_RBC_OK) return false;
    if (execution->json_input) {
        RbcValueActivation *activation = execution->stack.values ? execution->stack.values->top : NULL;
        if (!activation) {
            execution->pending->status = XR_RBC_INVALID;
            return false;
        }
        activation->borrowed_parameters[0] = rbc_owned_json_bytes(execution->json_input);
    }
    if (execution->task_arguments) {
        RbcValueActivation *activation = execution->stack.values ? execution->stack.values->top : NULL;
        /* A worker without typed values receives only words and Task handles,
         * which the argument block keeps for the worker's whole run. */
        for (uint32_t p = 0; !activation && p < execution->task_arguments->count; ++p)
            if (rbc_task_args(execution->task_arguments)[p].owner) {
                (void)rbc_fail_managed(XRT_MANAGED_ARGUMENT, execution->task_arguments->source);
                return false;
            }
    }
    if (execution->task_arguments && execution->stack.values && execution->stack.values->top) {
        RbcValueActivation *activation = execution->stack.values->top;
        activation->task_arguments = rbc_task_args(execution->task_arguments);
        for (uint32_t p = 0; p < execution->task_arguments->count; ++p) {
            RbcTaskArgument *arg = &activation->task_arguments[p];
            if (arg->callable) activation->borrowed_parameters[p] = (const uint8_t *)arg->function;
            else if (arg->owner) activation->borrowed_parameters[p] = (const uint8_t *)&arg->owner;
        }
    }
    if (execution->stack.entry_function) {
        RbcFunctionCall call={0};
        uint32_t target=(uint32_t)execution->stack.frames[0].function;
        XrtManagedStatus status=rbc_value_function_target(execution->module,&execution->stack,
            execution->stack.entry_function,execution->module->functions[target].callable,&call);
        if (status==XRT_MANAGED_OK && execution->stack.values && execution->stack.values->top)
            status=rbc_value_function_captures(execution->module,&execution->stack,
                execution->stack.values->top,&call);
        else if (status==XRT_MANAGED_OK) status=XRT_MANAGED_ARGUMENT;
        if (status != XRT_MANAGED_OK) {
            (void)rbc_fail_managed(status, 0);
            return false;
        }
    }
    return true;
}

static void xr_rbc_dispatch(void *context) {
    XrRbcExecution *execution = context;
    XrRbcStatus status = xr_rbc_execute(execution->module, &execution->stack,
        execution->pending->locations, &execution->pending->value, execution->entries);
    /* A pending failure is the execution's, and its root lands it. */
    execution->pending->status = status == rbc_failure_pending ? XR_RBC_OK : status;
}

static void xr_rbc_try_trace(XrRbcExecution *, XrRbcOutcome *);

static void rbc_dispatch_step(void *context) {
    XrRbcExecution *execution = context;
    XrRbcStack *stack = &execution->stack;
    stack->task_wait = 0;
    stack->group_wait = false;
    stack->await_result = false;
    /* A nested task guard starts with a clean status and restores the
     * caller's recovery count on failure. Recovered callbacks keep both
     * the active count and any pending status in the existing execution. */
    if (!stack->guarded_calls || execution->module->recovers) {
        xr_rbc_dispatch(execution);
        if (execution->pending->status != rbc_guarded_dispatch_needed) return;
    }

    /* Nested callbacks share one register loop. Keep their real activation
     * marks when the actor publishes a wait and install a fresh landing
     * on the next turn. */
    for (;;) {
        XrtExecutionFailure failure = {0};
        stack->guarded_dispatch = true;
        bool completed = xrt_execution_task_guard(xr_rbc_dispatch, execution, &failure);
        stack->guarded_dispatch = false;
        if (completed) break;
        if (stack->pipe_call.unwinding && failure.kind != XRT_FAILURE_CLEANUP_DOUBLE) {
            stack->pipe_call.unwinding = false;
            stack->pipe_call.caller = NULL;
            (void)xrt_fail_cleanup_take(&stack->pipe_call.original, &failure);
            return;
        }
        if (stack->pipe_call.caller && !xrt_execution_failure_is_fatal(&failure)) {
            rbc_value_unwind_guarded_calls(stack, stack->pipe_call.caller);
            rbc_value_unwind_to_caller(stack, stack->pipe_call.caller, stack->pipe_call.boundary);
            const XrRbcFrame *caller = &stack->frames[stack->depth - 1];
            stack->slots[caller->base + stack->pipe_call.window].bits = 1;
            /* The register carries only a branch witness. The original cause
             * and any owned message stay here through the caller's cleanup. */
            stack->pipe_call.original = failure;
            stack->pipe_call.unwinding = true;
            continue;
        }
        if (failure.kind == XRT_FAILURE_TRY_ASSERT) xr_rbc_try_trace(execution, execution->pending);
        /* The failure stays pending on the execution for the caller's landing. */
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return;
    }
    if (stack->guarded_calls && execution->pending->status == XR_RBC_OK && !stack->task_wait)
        (void)rbc_fail_managed(XRT_MANAGED_ARGUMENT, 0);
}

/* A failure of the running frame's marked operation continues at its
 * landing, with the failure still pending. A callback may have a landing
 * of its own while its caller's guard remains armed. */
static bool rbc_recovery_land(XrRbcExecution *execution, const XrtExec *exec) {
    XrRbcStack *stack = &execution->stack;
    if (exec->status == XRT_STATUS_FATAL) return false;
    const RbcValueActivation *top = stack->values ? stack->values->top : NULL;
    if (top && top->depth > stack->depth) return false;
    return rbc_fail_resume(execution->module, stack);
}

/* A cancellation delivered to a parked step: a recovered frame whose marked
 * operation parked continues at its landing with the cancellation pending. */
static bool rbc_deliver_cancel_landed(XrRbcExecution *execution, XrtTaskResult cancelled, uint32_t source) {
    XrRbcStack *stack = &execution->stack;
    if (!execution->module->recovers) return rbc_deliver_cancel(stack, cancelled, source);
    rbc_drop_waits(stack);
    if (!cancelled.source_id) cancelled.source_id = source;
    XrtExec *exec = xrt_exec_current();
    if (stack->recovery_held) exec->recovery = stack->recovery;
    (void)xrt_native_task_result_status(cancelled, source);
    return !rbc_recovery_land(execution, exec);
}

/* Recovered code keeps the execution's recovery count across its steps,
 * whichever context runs each one. */
static void xr_rbc_dispatch_task(void *context) {
    XrRbcExecution *execution = context;
    if (!execution->module->recovers) {
        rbc_dispatch_step(execution);
        return;
    }
    XrRbcStack *stack = &execution->stack;
    XrtExec *exec = xrt_exec_current();
    if (stack->recovery_held) exec->recovery = stack->recovery;
    while (!xrt_execution_recover(rbc_dispatch_step, execution)) {
        if (stack->panic_held) {
            xrt_managed_drop(stack->panic_held);
            stack->panic_held = NULL;
        }
        if (!rbc_recovery_land(execution, exec)) return;
    }
    stack->recovery = exec->recovery;
    stack->recovery_held = true;
}

typedef struct RbcRootResume {
    XrRbcExecution *execution;
    XrtTaskResult dependency;
} RbcRootResume;

static void rbc_root_dispatch(void *context) {
    RbcRootResume *resume = context;
    XrRbcExecution *execution = resume->execution;
    bool owned_wait = rbc_tracked_task_slot(&execution->stack,execution->stack.task_wait) < XRT_TASK_LOCAL_OWNER_MAX;
    if (execution->stack.guarded_wait) execution->stack.guarded_dependency = resume->dependency;
    else if ((execution->stack.task_wait == XRT_TASK_YIELD || owned_wait) &&
        resume->dependency.kind == XRT_TASK_CANCELLED)
        if (rbc_deliver_cancel_landed(execution,resume->dependency,execution->stack.task_wait_source)) return;
    if (owned_wait) execution->stack.resuming_wait = true;
    xr_rbc_dispatch_task(execution);
}

/* A root step dropped while it waits gives up the waits it holds, before the
 * record that parked them goes. The execution outlives every step: its
 * caller retires it. */
static void rbc_root_drop(void *frame) {
    XrRbcExecution *execution = frame;
    rbc_drop_waits(&execution->stack);
}

static XrtTaskStep rbc_root_resume(void *frame, XrtTaskResult dependency);

/* Each wait of the root is a task step over the same execution. Where the
 * program lets its root roam, the root continuation resumes it on whichever
 * runner its wakeup reaches, so the root and its partners share a worker
 * instead of handing each turn to the entry thread. */
static XrtTaskStep rbc_root_step(XrRbcExecution *execution) {
    XrRbcStack *stack = &execution->stack;
    if (execution->pending->status != XR_RBC_OK || !stack->task_wait)
        return (XrtTaskStep){.result.kind=XRT_TASK_VALUE};
    return (XrtTaskStep){.wait_for=stack->task_wait, .frame=execution, .resume=rbc_root_resume,
        .drop_frame=rbc_root_drop, .completion_only=stack->await_result,
        .cancel_masked=stack->group_wait || rbc_task_cancel_masked(execution->module, stack),
        .wait_source=stack->task_wait_source};
}

/* A step may resume on a runner other than the entry thread: it runs in the
 * execution's own value context there, as on the entry thread. */
static XrtTaskStep rbc_root_resume(void *frame, XrtTaskResult dependency) {
    RbcRootResume resume = {frame, dependency};
    XrtExecutionFailure failure = {0};
    if (!xrt_execution_task_step(&resume.execution->values, rbc_root_dispatch, &resume, &failure)) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return (XrtTaskStep){0};
    }
    return rbc_root_step(resume.execution);
}

static void rbc_root_run(void *context) {
    XrRbcExecution *execution = context;
    if (execution->module->root_roams) xrt_native_task_root_unpin();
    xr_rbc_dispatch_task(execution);
    XrtTaskStep step = rbc_root_step(execution);
    /* Activations keep their frames on the root's chain across waits, and
     * the execution unwinds them itself. */
    /* A failure, here or in the drive, stays pending for the root. */
    if (step.wait_for && xrt_exec_current()->status == XRT_STATUS_OK)
        (void)xrt_sched_drive_root(step, step.wait_source, false);
}
static void rbc_root_unwind_groups(void *context) {
    XrRbcExecution *execution = context;
    for (;;) {
        rbc_scope_unwind(execution);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return;
        XrtTaskResult done = {0};
        XrtManagedStatus status = xrt_sched_await(execution->stack.scheduler, execution->stack.task_wait, &done);
        if (xrt_exec_current()->status != XRT_STATUS_OK ||
            rbc_task_failed(status, execution->stack.task_wait_source)) return;
    }
}
/* The outcome's managed result outlives the execution; the runner guards it
 * and makes it independent of the execution's immortal objects. */
static XrtManagedHeader **rbc_root_result(XrRbcExecution *execution) {
    XrRbcOutcome *outcome = execution->pending;
    if (outcome->result_kind == XR_RBC_STRING || outcome->result_kind == XR_RBC_MAP_STRING_I64 ||
        outcome->result_kind == XR_RBC_SET_I64 || rbc_array_kind(outcome->result_kind))
        return &outcome->value.string;
    return outcome->result_kind == XR_RBC_FUNCTION ? &outcome->function.owner : NULL;
}

static void rbc_fatal_trace(void *, const XrtExecutionFailure *);
static void xr_rbc_root(void *context) {
    XrRbcExecution *execution = context;
    execution->stack.task_owner = execution;
    if (!xr_rbc_begin(execution)) return;
    if (execution->pending->try_trace) xrt_execution_observe_fatal(rbc_fatal_trace, execution);
    XrtManagedHeader **result = rbc_root_result(execution);
    if (result) xrt_standalone_guard_result(result);
    else if (execution->pending->json_result) {
        XrRbcOwnedJson *value = execution->pending->json_result;
        xrt_execution_guard_json_result(&value->plan, rbc_owned_json_bytes(value));
    }
    /* A called closure may store into Cells its caller still holds. */
    if (execution->owned_function.owner) xrt_execution_guard_input(&execution->owned_function.owner);
    XrtExecutionFailure failure = {0};
    bool completed = xrt_execution_task_guard(rbc_root_run, execution, &failure);
    rbc_drop_waits(&execution->stack);
    if (!completed && execution->stack.group && !xrt_execution_failure_is_fatal(&failure)) {
        execution->scope_failure = failure;
        failure = (XrtExecutionFailure){0};
        completed = xrt_execution_task_guard(rbc_root_unwind_groups, execution, &failure);
    }
    while (execution->stack.group) rbc_scope_pop(&execution->stack);
    rbc_value_unwind_guarded_calls(&execution->stack, NULL);
    rbc_drop_frame_tasks_after(&execution->stack, 0);
    /* The root returns with its failure pending. */
    if (!completed) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
}

static void rbc_task_drop(void *frame) {
    XrRbcExecution *child = frame;
    XrRbcExecution *owner = child->stack.task_owner;
    if (xr_rbc_execution_free(&child) != XR_OS_IO_OK) {
        /* A failed close leaves the retired value root owned for another
         * attempt at execution teardown. Its guest code cannot restart. */
        XrRbcExecution *head = atomic_load_explicit(&owner->retired_tasks, memory_order_relaxed);
        do child->retired_next = head;
        while (!atomic_compare_exchange_weak_explicit(&owner->retired_tasks, &head, child,
            memory_order_release, memory_order_relaxed));
    }
}

/* The batch borrows the sealed program and the published module state until
 * all lanes join. Frame captures are copied before any runner sees the work. */
typedef struct RbcParallelRange {
    const XrRbcModule *module;
    XrRbcExecution *owner;
    XrtModuleLayout *layout;
    XrtModuleState *state;
    XrtLocationOwner *locations;
    uint64_t *captures;
    RbcFunctionCall owned;
    uint32_t target, source;
    XrPodScalar result;
    int64_t start;
    XrtLiteralRegistry *literals;
} RbcParallelRange;

typedef struct RbcParallelWork {
    const RbcParallelRange *range;
    XrRbcExecution *execution;
    uint64_t begin, end;
    unsigned char *output;
} RbcParallelWork;

/* A completed call has retired its activation. Reset the same private banks
 * before the next callback on this lane, including a reduce's binary merge. */
static XR_AINLINE bool rbc_parallel_call(XrRbcExecution *execution, const RbcParallelRange *call,
    const int64_t *arguments, uint32_t arity) {
    XrRbcStack *stack = &execution->stack;
    const XrRbcFunction *function = &call->module->functions[call->target];
    uint32_t captures = function->capture_count;
    xr_rbc_entry_clear(stack->slots, &execution->entries[call->target]);
    if (call->captures)
        for (uint32_t p = 0; p < captures; ++p) stack->slots[p].bits = call->captures[p];
    for (uint32_t p = 0; p < arity; ++p) memcpy(&stack->slots[captures + p].bits, &arguments[p], sizeof(int64_t));
    if (function->state_capture) stack->slots[captures + arity].state = call->state;
    if (function->reference_spill_count)
        memset(stack->spills, 0, function->reference_spill_count * sizeof(*stack->spills));
    stack->frames[0] = (XrRbcFrame){.function=call->target};
    xr_rbc_cells_begin(stack, 0, function->cell_count);
    stack->depth = 1;
    stack->cell_count = function->cell_count;
    stack->spill_count = function->spill_count;
    bool ready = xr_rbc_begin(execution);
    if (ready && call->owned.binding.owner) {
        RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
        XrtManagedStatus status = activation ? rbc_value_function_captures(call->module, stack,
            activation, &call->owned) : XRT_MANAGED_ARGUMENT;
        if (status != XRT_MANAGED_OK) {
            (void)rbc_fail_managed(status, call->source);
            return false;
        }
    }
    if (ready) xr_rbc_dispatch_task(execution);
    /* A callback failure takes precedence over the unfinished stack.
     * The task step will retire it. Never publish its return register. */
    if (xrt_exec_current()->status != XRT_STATUS_OK) return false;
    if (execution->pending->status != XR_RBC_OK || stack->depth || stack->task_wait || stack->group) {
        (void)rbc_fail_managed(execution->pending->status == XR_RBC_OUT_OF_MEMORY ?
            XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT, call->source);
        return false;
    }
    return true;
}

static bool rbc_parallel_invoke(XrRbcExecution *execution, const RbcParallelRange *call,
    const int64_t *arguments, uint32_t arity, int64_t *result) {
    if (!rbc_parallel_call(execution, call, arguments, arity)) return false;
    memcpy(result, &execution->pending->value.bits, sizeof(*result));
    return true;
}

static XrRbcExecution *rbc_parallel_prepare(const RbcParallelRange *call, uint32_t arity,
    const RbcParallelRange *additional) {
    uint64_t formals[2] = {0};
    RbcPrepareRequest request = {
        .module=call->module, .entry=call->target, .arguments=formals, .argument_count=arity,
        .locations=call->locations, .shared_layout=call->layout, .shared_state=call->state,
        .literals=call->literals, .parallel=true
    };
    XrRbcExecution *execution = NULL;
    XrRbcStatus status = rbc_prepare(&request, &execution);
    if (status != XR_RBC_OK) {
        (void)rbc_fail_managed(status == XR_RBC_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT, call->source);
        return NULL;
    }
    execution->stack.task_owner = call->owner;
    execution->stack.scheduler = xrt_execution_tasks();
    if (additional) {
        const XrRbcFunction *callee = &call->module->functions[additional->target];
        if (!xr_rbc_reserve(&execution->stack, callee->register_count, 1, callee->cell_count, callee->spill_count)) {
            rbc_task_drop(execution);
            (void)rbc_fail_managed(XRT_MANAGED_OOM, call->source);
            return NULL;
        }
    }
    return execution;
}

static void rbc_parallel_dispatch(void *context) {
    RbcParallelWork *work = context;
    if (work->output && work->range->result == XR_POD_U8) {
        for (uint64_t offset = work->begin; offset < work->end; ++offset) {
            int64_t item = work->range->start + (int64_t)offset;
            int64_t value;
            if (!rbc_parallel_invoke(work->execution, work->range, &item, 1, &value)) return;
            work->output[offset] = (uint8_t)value;
        }
        return;
    }
    for (uint64_t offset = work->begin; offset < work->end; ++offset) {
        int64_t item = work->range->start + (int64_t)offset;
        int64_t value;
        if (!rbc_parallel_invoke(work->execution, work->range, &item, 1, &value)) return;
        if (work->output) memcpy(work->output + (size_t)offset * sizeof(value), &value, sizeof(value));
    }
}

static void rbc_parallel_run_lane(const RbcParallelRange *range, uint64_t begin,
    uint64_t end, unsigned char *output) {
    XrRbcExecution *execution = rbc_parallel_prepare(range, 1, NULL);
    if (!execution) return;
    RbcParallelWork work = {range, execution, begin, end, output};
    XrtExecutionFailure failure = {0};
    bool complete = xrt_execution_task_step(&execution->values, rbc_parallel_dispatch, &work, &failure);
    rbc_task_drop(execution);
    if (!complete) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
}

static void rbc_parallel_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    (void)lane;
    rbc_parallel_run_lane(context, begin, end, NULL);
}

static void rbc_parallel_map_lane(void *context, uint32_t lane, int64_t start, uint64_t begin,
    uint64_t end, unsigned char *output) {
    (void)lane;
    const RbcParallelRange *range = context;
    XR_CHECK(start == range->start, "the output lane receives the admitted range");
    rbc_parallel_run_lane(range, begin, end, output);
}

static void rbc_parallel_string_map_dispatch(void *context) {
    const RbcParallelWork *work = context;
    for (uint64_t offset = work->begin; offset < work->end; ++offset) {
        int64_t index = work->range->start + (int64_t)offset;
        if (!rbc_parallel_call(work->execution, work->range, &index, 1)) return;
        XrtManagedHeader *value = NULL;
        if (!xr_rbc_outcome_take_string(work->execution->pending, &value)) {
            (void)rbc_fail_managed(XRT_MANAGED_ARGUMENT, work->range->source);
            return;
        }
        memcpy(work->output + (size_t)offset * sizeof(value), &value, sizeof(value));
    }
}

static void rbc_parallel_string_map_lane(void *context, uint32_t lane, int64_t start, uint64_t begin,
    uint64_t end, unsigned char *output) {
    (void)lane;
    const RbcParallelRange *range = context;
    XR_CHECK(start == range->start, "the String output lane receives the admitted range");
    XrRbcExecution *execution = rbc_parallel_prepare(range, 1, NULL);
    if (!execution) return;
    RbcParallelWork work = {range, execution, begin, end, output};
    XrtExecutionFailure failure = {0};
    bool complete = xrt_execution_task_step(&execution->values, rbc_parallel_string_map_dispatch, &work, &failure);
    rbc_task_drop(execution);
    if (!complete) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
}

static XrtManagedStatus rbc_parallel_arguments(const XrRbcModule *module, const XrRbcStack *stack,
    const RbcFunctionCall *call, uint64_t *captures, XrtModuleState **state) {
    const XrRbcFunction *function = &module->functions[call->entry->physical_function];
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    const XrtValueImageType *environment = call->binding.owner ? &image->types[call->entry->environment_type - 1] : NULL;
    for (uint32_t p = 0; p < function->capture_count; ++p) {
        XrRbcCallableValue capture = function->captures[p];
        uint64_t bits;
        if (environment) {
            XrtValueImageSlot field = image->slots[environment->first_capture + p];
            XrtValueKind kind = image->types[field.type - 1].kind;
            const uint8_t *address = call->captures + field.offset;
            if (capture.kind == XR_RBC_CALLABLE_HOME) {
                if (kind != XRT_VALUE_ATOMIC_I64 || capture.type != field.type) return XRT_MANAGED_ARGUMENT;
                XrtManagedHeader *atomic = NULL;
                memcpy(&atomic, address, sizeof(atomic));
                if (!xrt_native_atomic_matches(atomic, XRT_VALUE_ATOMIC_I64)) return XRT_MANAGED_ARGUMENT;
                continue;
            }
            /* Unit state reads have no destination bits. A scalar capture
             * always carries a value, even when the parallel body returns Unit. */
            if (kind == XRT_VALUE_UNIT || !rbc_state_scalar_load(kind, address, &bits))
                return XRT_MANAGED_ARGUMENT;
        } else bits = stack->spills[call->frame_captures + p].bits;
        if (capture.kind != XR_RBC_CALLABLE_SCALAR || !xr_rbc_callable_scalar_valid(capture, bits))
            return XRT_MANAGED_ARGUMENT;
        if (captures) captures[p] = bits;
    }
    if (function->state_capture) {
        if (environment) return XRT_MANAGED_ARGUMENT;
        *state = stack->spills[call->frame_captures + function->capture_count].state;
        if (!*state) return XRT_MANAGED_ARGUMENT;
    }
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_parallel_receive_result(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, uint32_t arity, XrPodScalar parameter, XrPodScalar result,
    bool string_result, int64_t start, uint32_t source, RbcParallelRange *output) {
    XrtFunction binding = {0};
    RbcFunctionCall call = {0};
    uint32_t signature = rbc_value_signature(module, activation->code, value);
    XrtManagedStatus status = rbc_value_function_read(module, stack, activation, value, &binding);
    if (status == XRT_MANAGED_OK) status = rbc_value_function_target(module, stack, &binding, signature, &call);
    if (status != XRT_MANAGED_OK) return status;
    XrRbcExecution *owner = stack->task_owner;
    if (call.entry->kind != XR_RBC_CALLABLE_ENTRY_CODE || !owner) return XRT_MANAGED_ARGUMENT;
    uint32_t target = call.entry->physical_function;
    const XrRbcFunction *function = &module->functions[target];
    if (function->unit_result != (result == XR_POD_UNIT) ||
        (string_result ? function->result_kind != XR_RBC_STRING ||
            !rbc_parallel_string_signature(module, function->callable) :
            !rbc_parallel_signature(module, function->callable, arity, parameter, result)) ||
        function->parameter_count != function->capture_count + arity + function->state_capture)
        return XRT_MANAGED_ARGUMENT;

    bool owned = false;
    for (uint32_t p = 0; p < function->capture_count; ++p)
        owned |= function->captures[p].kind == XR_RBC_CALLABLE_HOME;
    if (owned && !call.binding.owner) return XRT_MANAGED_ARGUMENT;
    void *storage = NULL;
    if (function->capture_count && !owned) {
        status = xrt_sched_frame_allocate(xrt_execution_tasks(),
            (size_t)function->capture_count * sizeof(uint64_t), &storage);
        if (status != XRT_MANAGED_OK) return status;
    }
    XrtModuleState *state = owner->task_state;
    status = rbc_parallel_arguments(module, stack, &call, storage, &state);
    if (status == XRT_MANAGED_OK && owned && !xrt_managed_retain(call.binding.owner))
        status = XRT_MANAGED_REFCOUNT;
    if (status == XRT_MANAGED_OK) {
        *output = (RbcParallelRange){
            .module=module, .owner=owner, .layout=state ? owner->layout : NULL, .state=state,
            .locations=owner->pending->locations, .captures=storage,
            .target=target, .source=source, .start=start, .result=result
        };
        if (owned) output->owned = call;
    } else if (storage) xrt_native_task_frame_free(storage);
    return status;
}

static XrtManagedStatus rbc_parallel_receive(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, uint32_t arity, XrPodScalar parameter, XrPodScalar result,
    int64_t start, uint32_t source, RbcParallelRange *output) {
    return rbc_parallel_receive_result(module, stack, activation, value, arity, parameter, result,
        false, start, source, output);
}

static void rbc_parallel_release(RbcParallelRange *range) {
    if (range->captures) xrt_native_task_frame_free(range->captures);
    xrt_managed_drop(range->owned.binding.owner);
}

static XrtManagedStatus rbc_parallel_bounds(XrRbcStack *stack, RbcValueActivation *activation,
    const uint32_t *args, int64_t bounds[3]) {
    for (uint32_t p = 0; p < 3; ++p) {
        XrRbcRegister *actual = rbc_value_register(stack, activation, args[p]);
        if (!actual) return XRT_MANAGED_ARGUMENT;
        memcpy(&bounds[p], &actual->bits, sizeof(bounds[p]));
    }
    int64_t start = bounds[0], count = bounds[1], workers = bounds[2];
    return count < 0 || workers < 0 || (count && start > INT64_MAX - (count - 1)) ?
        XRT_MANAGED_ARGUMENT : XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_parallel_range(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, uint32_t result, uint32_t source) {
    int64_t bounds[3];
    XrtManagedStatus status = rbc_parallel_bounds(stack, activation, args, bounds);
    if (status != XRT_MANAGED_OK) return status;
    int64_t start = bounds[0], count = bounds[1], workers = bounds[2];
    if (!count && !result) return XRT_MANAGED_OK;
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!scheduler) return XRT_MANAGED_ARGUMENT;

    RbcParallelRange range;
    XrtBackingArrayKind kind = result ?
        xrt_backing_array_kind_from_value(rbc_value_kind(module, activation->code, result)) : XRT_BACKING_ARRAY_COUNT;
    XrPodScalar scalar = result ? rbc_parallel_map_result(kind) : XR_POD_UNIT;
    bool string_result = kind == XRT_BACKING_ARRAY_STRING;
    status = rbc_parallel_receive_result(module, stack, activation, args[3], 1, XR_POD_I64, scalar,
        string_result, start, source, &range);
    if (status != XRT_MANAGED_OK) return status;
    XrtExecutionFailure failure = {0};
    if (result) {
        XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
            rbc_value_home(activation->code, result)->first_owner);
        const XrtBackingTypes *types = NULL;
        XrtValueRoot *values = xrt_value_root_current(source);
        XrtManagedHeader *made = NULL;
        status = home ? xrt_native_values_backings(values, &types) : XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK && string_result) {
            range.literals = xrt_native_values_literals(values);
            status = xrt_parallel_map_string(&made, types,
                start, count, workers, rbc_parallel_string_map_lane, &range, &failure);
        } else if (status == XRT_MANAGED_OK) {
            status = xrt_parallel_map_scalar(&made, types,
                kind, start, count, workers, rbc_parallel_map_lane, &range, &failure);
        }
        if (made) xrt_managed_home_store(home, made);
    } else {
        status = xrt_sched_batch(scheduler, (uint64_t)count, 128, workers, rbc_parallel_lane, &range, &failure);
    }
    rbc_parallel_release(&range);
    if (failure.kind) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return status;
}

static XrtManagedStatus rbc_parallel_map_into(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, uint32_t source) {
    int64_t bounds[3];
    XrtManagedStatus status = rbc_parallel_bounds(stack, activation, args, bounds);
    if (status != XRT_MANAGED_OK) return status;
    XrtExternalOwner external = {0};
    XrtPlace output;
    status = rbc_value_binding_place(module, stack, rbc_value_origin(activation, args[4]), &external, &output, source);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;

    int64_t start = bounds[0], count = bounds[1], workers = bounds[2];
    XrtBackingArrayKind kind = xrt_backing_array_kind_from_value(rbc_value_kind(module, activation->code, args[4]));
    RbcParallelRange range = {0};
    if (count) {
        status = rbc_parallel_receive(module, stack, activation, args[3], 1, XR_POD_I64,
            rbc_parallel_map_result(kind), start, source, &range);
        if (status != XRT_MANAGED_OK) return status;
    }
    const XrtParallelMapRequest request = {
        .start=start, .count=count, .workers=workers, .callback=rbc_parallel_map_lane, .context=&range
    };
    XrtExecutionFailure failure = {0};
    status = xrt_parallel_map_into_scalar(&output, types, kind, &request, &failure);
    rbc_parallel_release(&range);
    if (failure.kind) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return status;
}

typedef struct RbcParallelPlanWork {
    const RbcParallelRange *range;
    XrRbcExecution *execution;
    int64_t state;
    uint64_t begin, end;
    unsigned char *output;
} RbcParallelPlanWork;

static void rbc_parallel_plan_dispatch(void *context) {
    RbcParallelPlanWork *work = context;
    if (work->output && work->range->result == XR_POD_U8) {
        for (uint64_t offset = work->begin; offset < work->end; ++offset) {
            int64_t arguments[] = {work->state, work->range->start + (int64_t)offset};
            int64_t value;
            if (!rbc_parallel_invoke(work->execution, work->range, arguments, 2, &value)) return;
            work->output[offset] = (uint8_t)value;
        }
        return;
    }
    for (uint64_t offset = work->begin; offset < work->end; ++offset) {
        int64_t arguments[] = {work->state, work->range->start + (int64_t)offset};
        int64_t value;
        if (!rbc_parallel_invoke(work->execution, work->range, arguments, 2, &value)) return;
        if (work->output) memcpy(work->output + (size_t)offset * sizeof(value), &value, sizeof(value));
    }
}

static void rbc_parallel_plan_run_lane(void *context, int64_t state,
    uint64_t begin, uint64_t end, unsigned char *output) {
    const RbcParallelRange *range = context;
    XrRbcExecution *execution = rbc_parallel_prepare(range, 2, NULL);
    if (!execution) return;
    RbcParallelPlanWork work = {range, execution, state, begin, end, output};
    XrtExecutionFailure failure = {0};
    bool complete = xrt_execution_task_step(&execution->values, rbc_parallel_plan_dispatch, &work, &failure);
    rbc_task_drop(execution);
    if (!complete) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
}

static void rbc_parallel_plan_lane(void *context, uint32_t lane, int64_t state,
    uint64_t begin, uint64_t end) {
    (void)lane;
    rbc_parallel_plan_run_lane(context, state, begin, end, NULL);
}

static void rbc_parallel_plan_map_lane(void *context, uint32_t lane, int64_t state,
    int64_t start, uint64_t begin, uint64_t end, unsigned char *output) {
    (void)lane;
    const RbcParallelRange *range = context;
    XR_CHECK(start == range->start, "the Plan output lane receives the admitted range");
    rbc_parallel_plan_run_lane(context, state, begin, end, output);
}

static XrtManagedStatus rbc_parallel_plan_receive(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, int64_t *start, XrtPlanI64Dispatch *dispatch) {
    int64_t bounds[3];
    XrtManagedStatus status = rbc_parallel_bounds(stack, activation, args + 1, bounds);
    if (status != XRT_MANAGED_OK) return status;

    const XrLirValueHome *home = rbc_value_home(activation->code, args[0]);
    const XrtManagedHeader *instance = NULL;
    const XrtValuePlan *plan = NULL;
    status = rbc_value_borrow_header(rbc_value_origin(activation, args[0]), home, &instance);
    if (status == XRT_MANAGED_OK) status = rbc_value_image_plan(module, stack, home->type, &plan);
    if (status != XRT_MANAGED_OK) return status;

    *start = bounds[0];
    *dispatch = (XrtPlanI64Dispatch){
        .instance=(XrtManagedHeader *)instance, .plan=plan, .lifecycle_field=2, .lanes_field=1, .empty_field=3,
        .count=bounds[1], .workers=bounds[2]
    };
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_parallel_plan_range(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, uint32_t result, uint32_t source) {
    int64_t start;
    XrtPlanI64Dispatch dispatch;
    XrtManagedStatus status = rbc_parallel_plan_receive(module, stack, activation, args, &start, &dispatch);
    if (status != XRT_MANAGED_OK) return status;

    RbcParallelRange range = {0};
    if (dispatch.count) {
        status = rbc_parallel_receive(module, stack, activation, args[4], 2, XR_POD_I64, XR_POD_UNIT, start, source, &range);
        if (status != XRT_MANAGED_OK) return status;
    }
    dispatch.callback = rbc_parallel_plan_lane;
    dispatch.context = &range;
    int64_t outcome;
    XrtExecutionFailure failure = {0};
    status = xrt_sched_plan_i64(xrt_execution_tasks(), &dispatch, &outcome, &failure);
    rbc_parallel_release(&range);
    if (failure.kind) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return XRT_MANAGED_OK;
    }
    if (status == XRT_MANAGED_OK)
        memcpy(&rbc_value_register(stack, activation, result)->bits, &outcome, sizeof(outcome));
    return status;
}

static XrtManagedStatus rbc_parallel_plan_map(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, uint32_t result, uint32_t source) {
    int64_t start;
    XrtPlanI64Dispatch dispatch;
    XrtManagedStatus status = rbc_parallel_plan_receive(module, stack, activation, args, &start, &dispatch);
    if (status != XRT_MANAGED_OK) return status;
    const XrtBackingTypes *types = NULL;
    status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;

    XrtExternalOwner external = {0};
    XrtPlace output;
    if (!result) {
        status = rbc_value_binding_place(module, stack, rbc_value_origin(activation, args[5]), &external, &output, source);
        if (status != XRT_MANAGED_OK) return status;
    }
    uint32_t array = result ? result : args[5];
    XrtBackingArrayKind kind = xrt_backing_array_kind_from_value(rbc_value_kind(module, activation->code, array));
    RbcParallelRange range = {0};
    if (dispatch.count) {
        status = rbc_parallel_receive(module, stack, activation, args[4], 2, XR_POD_I64,
            rbc_parallel_map_result(kind), start, source, &range);
        if (status != XRT_MANAGED_OK) return status;
    }
    XrtExecutionFailure failure = {0};
    if (result) {
        XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
            rbc_value_home(activation->code, result)->first_owner);
        XrtManagedHeader *made = NULL;
        status = home ? xrt_parallel_plan_map_scalar(&made, types, kind, &dispatch,
            start, rbc_parallel_plan_map_lane, &range, &failure) : XRT_MANAGED_ARGUMENT;
        if (made) xrt_managed_home_store(home, made);
    } else {
        status = xrt_parallel_plan_map_into_scalar(&output, types, kind,
            &dispatch, start, rbc_parallel_plan_map_lane, &range, &failure);
    }
    rbc_parallel_release(&range);
    if (failure.kind) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return status;
}

typedef struct RbcParallelReduce {
    RbcParallelRange body, combine;
    XrRbcExecution *merge;
    uint32_t body_arity;
} RbcParallelReduce;

typedef struct RbcParallelPartial {
    const RbcParallelReduce *reduce;
    XrRbcExecution *execution;
    uint64_t begin, end;
    int64_t lane_state, subtotal;
} RbcParallelPartial;

static void rbc_parallel_reduce_dispatch(void *context) {
    RbcParallelPartial *work = context;
    const RbcParallelRange *body = &work->reduce->body;
    const RbcParallelRange *combine = &work->reduce->combine;
    uint32_t arity = work->reduce->body_arity;
    /* The ordinary mapper sees only the index, the Plan mapper sees both values. */
    int64_t mapper_args[] = {work->lane_state, body->start + (int64_t)work->begin};
    const int64_t *arguments = mapper_args + (2 - arity);
    int64_t subtotal;
    if (!rbc_parallel_invoke(work->execution, body, arguments, arity, &subtotal)) return;
    for (uint64_t offset = work->begin + 1; offset < work->end; ++offset) {
        mapper_args[1] = body->start + (int64_t)offset;
        int64_t value;
        if (!rbc_parallel_invoke(work->execution, body, arguments, arity, &value)) return;
        int64_t partials[] = {subtotal, value};
        if (!rbc_parallel_invoke(work->execution, combine, partials, 2, &subtotal)) return;
    }
    work->subtotal = subtotal;
}

static int64_t rbc_parallel_reduce_run_lane(RbcParallelReduce *reduce, int64_t lane_state,
    uint64_t begin, uint64_t end) {
    XrRbcExecution *execution = rbc_parallel_prepare(&reduce->body, reduce->body_arity, &reduce->combine);
    if (!execution) return 0;
    RbcParallelPartial work = {
        .reduce=reduce, .execution=execution, .begin=begin, .end=end, .lane_state=lane_state
    };
    XrtExecutionFailure failure = {0};
    bool complete = xrt_execution_task_step(&execution->values, rbc_parallel_reduce_dispatch, &work, &failure);
    rbc_task_drop(execution);
    if (!complete) (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    return work.subtotal;
}

static int64_t rbc_parallel_reduce_lane(void *context, uint32_t lane, uint64_t begin, uint64_t end) {
    (void)lane;
    return rbc_parallel_reduce_run_lane(context, 0, begin, end);
}

typedef struct RbcParallelMerge {
    RbcParallelReduce *reduce;
    int64_t arguments[2];
    int64_t result;
} RbcParallelMerge;

static void rbc_parallel_combine_dispatch(void *context) {
    RbcParallelMerge *work = context;
    (void)rbc_parallel_invoke(work->reduce->merge, &work->reduce->combine, work->arguments, 2, &work->result);
}

static int64_t rbc_parallel_combine(void *context, int64_t left, int64_t right) {
    RbcParallelReduce *reduce = context;
    if (!reduce->merge) reduce->merge = rbc_parallel_prepare(&reduce->combine, 2, NULL);
    if (!reduce->merge) return 0;
    RbcParallelMerge work = {reduce, {left, right}, 0};
    XrtExecutionFailure failure = {0};
    if (!xrt_execution_task_step(&reduce->merge->values, rbc_parallel_combine_dispatch, &work, &failure)) {
        rbc_task_drop(reduce->merge);
        reduce->merge = NULL;
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
    }
    return work.result;
}

static XrtManagedStatus rbc_parallel_reduce_receive(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t callbacks[2], XrPodScalar scalar, int64_t start, uint32_t source,
    RbcParallelReduce *reduce) {
    XrtManagedStatus status = rbc_parallel_receive(module, stack, activation, callbacks[0],
        reduce->body_arity, XR_POD_I64, scalar, start, source, &reduce->body);
    if (status == XRT_MANAGED_OK)
        status = rbc_parallel_receive(module, stack, activation, callbacks[1], 2, scalar, scalar,
            start, source, &reduce->combine);
    if (status == XRT_MANAGED_OK && reduce->body.state != reduce->combine.state) return XRT_MANAGED_ARGUMENT;
    return status;
}

static void rbc_parallel_reduce_drop(RbcParallelReduce *reduce) {
    if (reduce->merge) rbc_task_drop(reduce->merge);
    rbc_parallel_release(&reduce->body);
    rbc_parallel_release(&reduce->combine);
}

static XrtManagedStatus rbc_parallel_reduce(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, uint32_t result, XrPodScalar scalar, uint32_t source) {
    int64_t bounds[3], accumulator;
    XrtManagedStatus status = rbc_parallel_bounds(stack, activation, args, bounds);
    if (status != XRT_MANAGED_OK) return status;
    XrRbcRegister *initial = rbc_value_register(stack, activation, args[3]);
    XrRbcRegister *output = rbc_value_register(stack, activation, result);
    if (!initial || !output) return XRT_MANAGED_ARGUMENT;
    memcpy(&accumulator, &initial->bits, sizeof(accumulator));
    int64_t start = bounds[0], count = bounds[1], workers = bounds[2];
    if (!count) {
        output->bits = initial->bits;
        return XRT_MANAGED_OK;
    }
    XrtScheduler *scheduler = xrt_execution_tasks();
    if (!scheduler) return XRT_MANAGED_ARGUMENT;

    RbcParallelReduce reduce = {.body_arity=1};
    status = rbc_parallel_reduce_receive(module, stack, activation, args + 4, scalar, start, source, &reduce);
    XrtExecutionFailure failure = {0};
    if (status == XRT_MANAGED_OK) {
        const XrtBatchWordReduce request = {
            .count=(uint64_t)count, .grain=128, .requested=workers, .initial=accumulator,
            .lane=rbc_parallel_reduce_lane, .combine=rbc_parallel_combine, .context=&reduce
        };
        status = xrt_sched_reduce_word(scheduler, &request, &accumulator, &failure);
    }
    rbc_parallel_reduce_drop(&reduce);
    if (failure.kind) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return XRT_MANAGED_OK;
    }
    if (status == XRT_MANAGED_OK) memcpy(&output->bits, &accumulator, sizeof(accumulator));
    return status;
}

static int64_t rbc_parallel_plan_reduce_lane(void *context, uint32_t lane,
    int64_t state, uint64_t begin, uint64_t end) {
    (void)lane;
    return rbc_parallel_reduce_run_lane(context, state, begin, end);
}

static XrtManagedStatus rbc_parallel_plan_reduce(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, const uint32_t *args, uint32_t result, XrPodScalar scalar, uint32_t source) {
    int64_t start;
    XrtPlanWordReduce request = {0};
    XrtManagedStatus status = rbc_parallel_plan_receive(module, stack, activation, args, &start, &request.dispatch);
    if (status != XRT_MANAGED_OK) return status;
    XrRbcRegister *initial = rbc_value_register(stack, activation, args[4]);
    XrRbcRegister *output = rbc_value_register(stack, activation, result);
    if (!initial || !output) return XRT_MANAGED_ARGUMENT;
    memcpy(&request.initial, &initial->bits, sizeof(request.initial));

    RbcParallelReduce reduce = {.body_arity=2};
    if (request.dispatch.count)
        status = rbc_parallel_reduce_receive(module, stack, activation, args + 5, scalar, start, source, &reduce);
    request.lane = rbc_parallel_plan_reduce_lane;
    request.combine = rbc_parallel_combine;
    request.context = &reduce;
    int64_t disposition, reduced;
    XrtExecutionFailure failure = {0};
    if (status == XRT_MANAGED_OK)
        status = xrt_sched_plan_reduce_word(xrt_execution_tasks(), &request, &disposition, &reduced, &failure);
    rbc_parallel_reduce_drop(&reduce);
    if (failure.kind) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return XRT_MANAGED_OK;
    }
    if (status != XRT_MANAGED_OK) return status;
    if (disposition) return XRT_MANAGED_ARGUMENT;
    memcpy(&output->bits, &reduced, sizeof(reduced));
    return XRT_MANAGED_OK;
}

typedef struct RbcWorkerDispatch {
    XrRbcExecution *child;
    const XrtTaskResult *dependency;
} RbcWorkerDispatch;

static void rbc_worker_dispatch(void *context) {
    RbcWorkerDispatch *dispatch = context;
    XrRbcExecution *child = dispatch->child;
    if (child->scope_failure.kind) {
        rbc_scope_unwind(child);
        return;
    }
    if (child->stack.guarded_wait && dispatch->dependency) child->stack.guarded_dependency = *dispatch->dependency;
    else if (!child->stack.group_wait && dispatch->dependency && dispatch->dependency->kind == XRT_TASK_CANCELLED)
        if (rbc_deliver_cancel_landed(child, *dispatch->dependency, child->stack.task_wait_source)) return;
    child->stack.resuming_wait = dispatch->dependency && !child->stack.group_wait && child->stack.task_wait != XRT_TASK_YIELD;
    if (!child->consumed) {
        child->consumed = true;
        if (!xr_rbc_begin(child)) return;
    }
    xr_rbc_dispatch_task(child);
}

static XrtTaskStep rbc_worker_step(XrRbcExecution *child, const XrtTaskResult *dependency);

static XrtTaskStep rbc_worker_resume(void *frame, XrtTaskResult dependency) {
    return rbc_worker_step(frame, &dependency);
}

static XrtTaskStep rbc_worker_step(XrRbcExecution *child, const XrtTaskResult *dependency) {
    XrtExecutionFailure failure = {0};
    RbcWorkerDispatch dispatch = {child, dependency};
    bool ok = xrt_execution_task_step(&child->values, rbc_worker_dispatch, &dispatch, &failure);
    if (!ok && child->stack.group && !xrt_execution_failure_is_fatal(&failure) && !child->scope_failure.kind) {
        rbc_drop_waits(&child->stack);
        child->scope_failure = failure;
        failure = (XrtExecutionFailure){0};
        ok = xrt_execution_task_step(&child->values, rbc_scope_unwind, child, &failure);
    }
    XrRbcStatus status = child->pending->status;
    if (ok && status == XR_RBC_OK && child->stack.task_wait)
        return (XrtTaskStep){.wait_for=child->stack.task_wait, .frame=child,
            .resume=rbc_worker_resume, .drop_frame=rbc_task_drop, .completion_only=child->stack.await_result,
            .cancel_masked=child->stack.group_wait || rbc_task_cancel_masked(child->module, &child->stack),
            .wait_source=child->stack.task_wait_source};
    XrtTaskStep done = {.result.kind=XRT_TASK_VALUE};

    if (child->stack.guarded_calls) {
        rbc_drop_waits(&child->stack);
        while (child->stack.group) rbc_scope_pop(&child->stack);
        rbc_value_unwind_guarded_calls(&child->stack, NULL);
    }
    /* After a suspension the scheduler already owns this frame and drops
     * it once the callback returns or unwinds to the task landing pad. */
    XrOsIoStatus retired = xrt_value_root_drain(&child->values);
    if (ok && status == XR_RBC_OK && retired == XR_OS_IO_OK) {
        if (child->stack.worker_failed) {
            done.result.kind=XRT_TASK_ERROR;
            done.result.value=child->stack.worker_error_ordinal;
        } else if (child->pending->capture_result) {
            done.result.kind = XRT_TASK_NULLABLE_CAPTURE;
            done.result.managed = child->pending->capture_owner;
            child->pending->capture_owner = NULL;
        } else if (child->pending->result_kind == XR_RBC_STRING) {
            done.result.kind = XRT_TASK_STRING;
            if (!xr_rbc_outcome_take_string(child->pending, &done.result.string)) status = XR_RBC_INVALID;
        } else if (child->pending->result_kind == XR_RBC_ARRAY_I64) {
            done.result.kind = XRT_TASK_ARRAY_I64;
            if (!xr_rbc_outcome_take_array(child->pending, &done.result.managed)) status = XR_RBC_INVALID;
        } else if (child->pending->bool_result && child->pending->value.bits > 1) {
            status = XR_RBC_INVALID;
        } else memcpy(&done.result.value, &child->pending->value.bits, sizeof(done.result.value));
    }
    if (!dependency) rbc_task_drop(child);
    /* A failed step returns with its failure pending. */
    if (!ok) {
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &failure);
        return (XrtTaskStep){.failed=true};
    }
    if (retired != XR_OS_IO_OK) {
        (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(retired), 0);
        return (XrtTaskStep){.failed=true};
    }
    if (status != XR_RBC_OK) {
        (void)rbc_fail_managed(status == XR_RBC_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT, 0);
        return (XrtTaskStep){.failed=true};
    }
    return done;
}

/* A task start runs on whichever runner took the task. It reads the
 * scheduler of the execution that runner serves, never the owner's stack,
 * which the owner's own thread keeps writing. */
static XrtTaskStep xr_rbc_task_start(void *context, uint32_t worker, const int64_t *arguments, uint32_t count) {
    XrRbcExecution *owner = context, *child = NULL;
    XrtScheduler *scheduler = xrt_execution_tasks();
    bool main_task = xrt_native_task_is_main();
    uint64_t bits[XR_RBC_REGISTER_PARAMETER_MAX];
    for (uint32_t a = 0; a < count; ++a) memcpy(&bits[a], &arguments[a], sizeof(bits[a]));
    RbcPrepareRequest request = {.module=owner->module, .entry=worker, .arguments=bits,
        .direct_task=true, .argument_count=count, .locations=owner->pending->locations,
        .shared_layout=owner->task_state ? owner->layout : NULL,
        .shared_state=main_task ? owner->task_state : xrt_module_worker_view(owner->task_state),
        .main_task_parent=main_task ? scheduler->values : NULL,
        .literals=xrt_native_values_literals(scheduler->values), .monitoring_parent=scheduler->values,
        .worker_execution_id=scheduler->execution_id};
    XrRbcStatus prepared = rbc_prepare(&request, &child);
    if (prepared != XR_RBC_OK) {
        (void)rbc_fail_managed(prepared == XR_RBC_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT, 0);
        return (XrtTaskStep){.failed=true};
    }
    child->stack.task_owner = owner;
    child->stack.scheduler = scheduler;
    return rbc_worker_step(child, NULL);
}

/* An Iterator's VM producer. The generator body runs as an execution of its
 * own, prepared at the first pull, on the pulling thread inside the pull,
 * and parked between pulls at a yield. It never waits, so each run returns
 * before its consumer continues. */
typedef struct RbcGenerator {
    XrRbcExecution *owner, *body;
    RbcTaskArguments *captured;
    uint32_t function, count, source;
    int64_t arguments[XRT_GENERATOR_ARGUMENTS];
} RbcGenerator;

static void rbc_task_args_drop(void *context);
static XrtManagedStatus rbc_capture_arguments(XrRbcStack *, RbcValueActivation *,
    XrRbcValueAccess, uint32_t source, RbcTaskArguments **output);

static void rbc_generator_dispatch(void *context) {
    XrRbcExecution *body = context;
    if (!body->consumed) {
        body->consumed = true;
        if (!xr_rbc_begin(body)) return;
    }
    xr_rbc_dispatch_task(body);
}
/* A body that returned, failed or was abandoned at a yield never runs again. */
static XrOsIoStatus rbc_generator_retire(RbcGenerator *generator) {
    XrRbcExecution *body = generator->body;
    generator->body = NULL;
    if (!body) return XR_OS_IO_OK;
    rbc_value_unwind_guarded_calls(&body->stack, NULL);
    XrOsIoStatus retired = xrt_value_root_drain(&body->values);
    rbc_task_drop(body);
    return retired;
}
static bool rbc_generator_resume(void *state, int64_t *element) {
    RbcGenerator *generator = state;
    if (!generator->body) {
        XrRbcExecution *owner = generator->owner;
        XrtScheduler *scheduler = xrt_execution_tasks();
        uint64_t bits[XRT_GENERATOR_ARGUMENTS];
        RbcTaskArguments *captured = generator->captured;
        if (!captured)
            for (uint32_t a = 0; a < generator->count; ++a)
                memcpy(&bits[a], &generator->arguments[a], sizeof(bits[a]));
        RbcPrepareRequest request = {.module=owner->module, .entry=generator->function,
            .arguments=captured ? NULL : bits, .task_arguments=captured,
            .argument_count=generator->count, .locations=owner->pending->locations,
            .shared_layout=owner->task_state ? owner->layout : NULL,
            .shared_state=xrt_native_task_is_main() ? owner->task_state : xrt_module_worker_view(owner->task_state),
            .literals=xrt_native_values_literals(scheduler->values), .monitoring_parent=scheduler->values,
            .worker_execution_id=scheduler->execution_id};
        XrRbcStatus prepared = rbc_prepare(&request, &generator->body);
        if (prepared != XR_RBC_OK) {
            (void)xrt_fail_managed(xrt_exec_current(),
                prepared == XR_RBC_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT, generator->source);
            return false;
        }
        /* The activation owns the capture until resume, failure or close retires it. */
        generator->body->task_arguments = captured;
        generator->captured = NULL;
        generator->body->stack.task_owner = owner;
        generator->body->stack.scheduler = scheduler;
        generator->body->stack.generator = true;
    }
    XrRbcExecution *body = generator->body;
    body->pending->status = XR_RBC_OK;
    XrtExecutionFailure failure = {0};
    bool ok = xrt_execution_task_step(&body->values, rbc_generator_dispatch, body, &failure);
    XrRbcStatus status = body->pending->status;
    if (ok && status == XR_RBC_GENERATOR_YIELD) {
        memcpy(element, &body->stack.generator_element, sizeof(*element));
        return true;
    }
    /* The body's end leaves the first failure pending for the pull. */
    XrOsIoStatus retired = rbc_generator_retire(generator);
    XrtExec *exec = xrt_exec_current();
    if (retired != XR_OS_IO_OK) {
        xrt_execution_failure_drop(&failure);
        (void)xrt_fail_status(exec, xrt_host_io_failure(retired), generator->source);
    } else if (!ok) (void)xrt_fail_rethrow_take(exec, &failure);
    else if (status != XR_RBC_OK)
        (void)xrt_fail_managed(exec, status == XR_RBC_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT,
            generator->source);
    return false;
}
static void rbc_generator_release(void *state) {
    RbcGenerator *generator = state;
    uint32_t source = generator->source;
    XrOsIoStatus retired = rbc_generator_retire(generator);
    rbc_task_args_drop(generator->captured);
    xrt_native_generator_frame_free(generator);
    if (retired != XR_OS_IO_OK) (void)xrt_fail_status(xrt_exec_current(), xrt_host_io_failure(retired), source);
}
static const XrtIteratorProducer rbc_generator_producer = {rbc_generator_resume, rbc_generator_release};

static bool rbc_generator_construct(XrRbcStack *stack, RbcValueActivation *activation, XrRbcValueAccess access,
    uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (!stack->task_owner || access.count > XRT_GENERATOR_ARGUMENTS)
        return xrt_fail_managed(exec, XRT_MANAGED_ARGUMENT, source) != XRT_STATUS_OK;
    const uint32_t *values = rbc_value_arguments(activation->code, access);
    bool typed = false;
    for (uint32_t p = 0; p < access.count; ++p)
        typed |= rbc_value_kind(stack->task_owner->module, activation->code, values[p]) == XRT_VALUE_STRING;
    RbcGenerator *generator = xrt_native_generator_frame_allocate(sizeof(*generator), source);
    if (!generator) return true;
    *generator = (RbcGenerator){.owner=stack->task_owner, .function=access.index, .count=access.count, .source=source};
    if (typed) {
        if (!stack->scheduler) stack->scheduler = xrt_execution_tasks();
        XrtManagedStatus status = rbc_capture_arguments(stack, activation, access, source, &generator->captured);
        if (status != XRT_MANAGED_OK) {
            xrt_native_generator_frame_free(generator);
            return xrt_fail_managed(exec, status, source) != XRT_STATUS_OK;
        }
    } else {
        for (uint32_t p = 0; p < access.count; ++p)
            memcpy(&generator->arguments[p], &rbc_value_register(stack, activation, values[p])->bits,
                sizeof(generator->arguments[p]));
    }
    XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
        rbc_value_home(activation->code, access.result)->first_owner);
    XR_CHECK(home, "a generator Iterator lands in a frame home");
    bool rune = stack->task_owner->module->functions[access.index].generator_element == XRT_VALUE_RUNE;
    xrt_managed_home_store(home, xrt_native_iterator_producer_new(rune, &rbc_generator_producer, generator, source));
    return exec->status != XRT_STATUS_OK;
}

/* The queue owns this capture until the first callback returns. A resumed
 * activation holds its own reference, including when its task handle is gone. */
static void rbc_task_args_drop(void *context) {
    RbcTaskArguments *args = context;
    if (!args || --args->references) return;
    for (uint32_t p = 0; p < args->count; ++p) {
        const RbcTaskArgument *arg = &rbc_task_args(args)[p];
        if (arg->task) {
            XrtManagedStatus status = xrt_sched_unwind_release(args->scheduler, xr_rbc_task(arg->bits));
            XR_CHECK(status == XRT_MANAGED_OK, "a Task argument releases the owner it retained");
        } else xrt_managed_drop(arg->owner);
    }
    xrt_managed_metadata_free(args->billing, args, args->bytes);
}

static XrtTaskStep rbc_start_owned_worker(void *context) {
    RbcTaskArguments *args = context;
    XrRbcExecution *root = args->root, *child = NULL;
    XrtScheduler *scheduler = xrt_execution_tasks();
    bool main_task = xrt_native_task_is_main();
    RbcPrepareRequest request = {.module=root->module, .entry=args->worker, .argument_count=args->count,
        .task_arguments=args, .locations=root->pending->locations, .shared_layout=root->task_state ? root->layout : NULL,
        .shared_state=main_task ? root->task_state : xrt_module_worker_view(root->task_state),
        .main_task_parent=main_task ? scheduler->values : NULL,
        .literals=xrt_native_values_literals(scheduler->values), .monitoring_parent=scheduler->values,
        .worker_execution_id=scheduler->execution_id};
    XrRbcStatus status = rbc_prepare(&request, &child);
    if (status != XR_RBC_OK) {
        (void)rbc_fail_managed(status == XR_RBC_OUT_OF_MEMORY ? XRT_MANAGED_OOM : XRT_MANAGED_ARGUMENT, args->source);
        return (XrtTaskStep){.failed=true};
    }
    ++args->references;
    child->task_arguments = args;
    child->stack.task_owner = root;
    child->stack.scheduler = scheduler;
    return rbc_worker_step(child, NULL);
}

static XrtManagedStatus rbc_capture_arguments(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source, RbcTaskArguments **output) {
    size_t count = access.count;
    if (count > (SIZE_MAX - sizeof(RbcTaskArguments)) / sizeof(RbcTaskArgument)) return XRT_MANAGED_OOM;
    size_t bytes = sizeof(RbcTaskArguments) + count * sizeof(RbcTaskArgument);
    const uint32_t *values = rbc_value_arguments(activation->code, access);
    for (uint32_t p = 0; p < count; ++p) {
        if (rbc_value_kind(stack->task_owner->module, activation->code, values[p]) != XRT_VALUE_FUNCTION) continue;
        if (bytes > SIZE_MAX - sizeof(XrtFunction)) return XRT_MANAGED_OVERFLOW;
        bytes += sizeof(XrtFunction);
    }
    void *block = NULL;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(stack->scheduler->values, &billing);
    if (status == XRT_MANAGED_OK) status = xrt_managed_metadata_allocate(billing, bytes, &block);
    if (status != XRT_MANAGED_OK) return status;
    RbcTaskArguments *args = block;
    const XrRbcValueCode *worker=xr_rbc_module_value_code(stack->task_owner->module,access.index);
    *args = (RbcTaskArguments){.root=stack->task_owner, .scheduler=stack->scheduler, .billing=billing, .count=0, .worker=access.index,
        .source=source, .references=1, .bytes=bytes, .error_type=worker ? worker->error_type : 0};
    XrtFunction *bindings = (XrtFunction *)(rbc_task_args(args) + count);
    for (uint32_t p = 0; p < count; ++p) {
        RbcTaskArgument *arg = &rbc_task_args(args)[p];
        *arg = (RbcTaskArgument){0};
        if (rbc_task_argument(args->root->module, activation->code, values[p])) {
            XrtPlace place;
            const XrtManagedHeader *header = NULL;
            XrtValueKind kind = rbc_value_kind(args->root->module, activation->code, values[p]);
            if (kind == XRT_VALUE_FUNCTION) {
                RbcOwnedFunction received = {0};
                RbcFunctionCall call = {0};
                status = rbc_value_function_read(args->root->module, stack, activation, values[p], bindings);
                if (status == XRT_MANAGED_OK) status = rbc_owned_function_borrow(bindings, &received);
                if (status == XRT_MANAGED_OK) status = rbc_value_function_target(args->root->module, stack,
                    bindings, rbc_value_signature(args->root->module, worker, worker->parameters[p]), &call);
                if (status == XRT_MANAGED_OK && (call.entry != received.entry ||
                    !rbc_worker_callback_entry(args->root->module, call.entry))) status = XRT_MANAGED_ARGUMENT;
                if (status == XRT_MANAGED_OK) {
                    header = bindings->owner;
                    arg->function = bindings++;
                    arg->callable = true;
                }
            } else if (kind == XRT_VALUE_STRING) {
                const XrtStringBacking *text = NULL;
                status = rbc_value_string_borrow(activation, values[p], &text);
                header = (const XrtManagedHeader *)text;
            } else {
                status = rbc_value_place(rbc_value_origin(activation, values[p]), 0, &place);
                if (status == XRT_MANAGED_OK) status = xrt_place_borrow(place, &header);
            }
            uint32_t net_storage = kind == XRT_VALUE_CLASS ? xrt_value_image_net_storage(
                xr_rbc_module_value_image(args->root->module), rbc_value_home(activation->code, values[p])->type) : 0;
            if (status == XRT_MANAGED_OK && (!header ||
                (kind == XRT_VALUE_CLASS &&
                 (net_storage ? net_storage != xrt_class_net_backing_storage(header) : !xrt_class_task_argument_backing(header))) ||
                (xrt_value_kind_is_atomic(kind) && !xrt_native_atomic_matches(header, kind)))) status = XRT_MANAGED_ARGUMENT;
            if (status == XRT_MANAGED_OK && !xrt_managed_retain((XrtManagedHeader *)header)) status = XRT_MANAGED_REFCOUNT;
            if (status != XRT_MANAGED_OK) {
                rbc_task_args_drop(args);
                return status;
            }
            if (net_storage) args->publishes_net_handle = true;
            arg->owner = (XrtManagedHeader *)header;
            arg->place = (XrtExternalOwner){.owner=&arg->owner, .busy=&arg->busy, .preflight=rbc_argument_readonly};
        } else {
            arg->bits = rbc_value_register(stack, activation, values[p])->bits;
            if (rbc_value_boolean(activation->code, values[p]) && arg->bits > 1u) {
                rbc_task_args_drop(args);
                return XRT_MANAGED_ARGUMENT;
            }
            /* The worker holds an owner of its own for its whole run. */
            const XrRbcFunction *receiver = &stack->task_owner->module->functions[access.index];
            if (receiver->register_kinds && p < receiver->register_count && xr_rbc_task_handle(receiver->register_kinds[p])) {
                status = xrt_sched_retain(stack->scheduler, xr_rbc_task(arg->bits));
                if (status != XRT_MANAGED_OK) {
                    rbc_task_args_drop(args);
                    return status;
                }
                arg->task = true;
            }
        }
        ++args->count;
    }
    *output = args;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_submit_owned_task(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source, XrtTaskScope *scope, XrtTaskHandle *empty) {
    if (!stack->scheduler) stack->scheduler = xrt_execution_tasks();
    XrtManagedStatus status=rbc_value_publish_worker_plans(stack->task_owner->module,stack);
    if (status != XRT_MANAGED_OK) return status;
    RbcTaskArguments *args = NULL;
    status = rbc_capture_arguments(stack, activation, access, source, &args);
    if (status != XRT_MANAGED_OK) return status;
    if (args->publishes_net_handle || stack->scheduler->requested_workers > 1) {
        XrtManagedPublication publication = {.billing=args->billing};
        for (uint32_t p = 0; p < args->count; ++p)
            (void)xrt_managed_publication_add(&publication, rbc_task_args(args)[p].owner);
        status = xrt_managed_publication_commit(&publication);
        if (status != XRT_MANAGED_OK) {
            rbc_task_args_drop(args);
            return status;
        }
    }
    const XrRbcFunction *callee = &stack->task_owner->module->functions[access.index];
    const char *name = callee->task_name_length ? callee->task_name : NULL;
    /* The scheduler reads a background or pinned spawn's marks from its source. */
    uint32_t site = source | ((access.window & XR_RBC_SPAWN_BACKGROUND) ? XRT_TASK_SITE_BACKGROUND : 0u) |
        ((access.window & XR_RBC_SPAWN_PINNED) ? XRT_TASK_SITE_PINNED : 0u) |
        ((access.window & XR_RBC_SPAWN_THREAD) ? XRT_TASK_SITE_THREAD : 0u);
    return (access.window & XR_RBC_SPAWN_MAIN) ? xrt_sched_spawn_main_owned(stack->scheduler, rbc_start_owned_worker,
        args, rbc_task_args_drop, access.index, site, name, callee->task_name_length, scope, empty) :
        xrt_sched_spawn_owned(stack->scheduler, rbc_start_owned_worker, args, rbc_task_args_drop,
            access.index, site, name, callee->task_name_length, scope, empty);
}

static void xr_rbc_stack_free(XrRbcStack *stack) {
    rbc_drop_waits(stack);
    if (stack->task_owners.slots != stack->inline_task_owners) xr_free(stack->task_owners.slots);
    while (stack->group) rbc_scope_pop(stack);
    rbc_value_unwind_guarded_calls(stack, NULL);
    rbc_drop_frame_tasks_after(stack, 0);
    xr_free(stack->frame_tasks);
    xrt_execution_failure_drop(&stack->pipe_call.original);
    xr_rbc_values_free(stack);
    xrt_managed_ops_drop(stack->owned_tls_context.ops);
    xrt_managed_ops_drop(stack->owned_net_listener.ops);
    xrt_managed_ops_drop(stack->owned_net_connection.ops);
    xrt_value_image_drop(&stack->plans);
    xr_free(stack->closure_scopes);
    xr_free(stack->spills);
    xr_free(stack->cells);
    xr_free(stack->frames);
    xr_free(stack->slots);
    xr_free(stack->module_accesses);
    *stack = (XrRbcStack) {0};
}

XR_FUNC void xr_rbc_execution_enable_try_trace(XrRbcExecution *execution) {
    if (execution && !execution->consumed) execution->pending->try_trace=true;
}

static void xr_rbc_try_trace(XrRbcExecution *execution,XrRbcOutcome *outcome) {
    const XrRbcStack *stack=&execution->stack;
    if (!outcome->try_trace || outcome->try_callers || stack->depth<2 ||
        stack->depth-1>SIZE_MAX/sizeof(*outcome->try_callers)) return;
    outcome->try_callers=xr_malloc((stack->depth-1)*sizeof(*outcome->try_callers));
    if (!outcome->try_callers) return;
    for (size_t child=stack->depth-1;child>0;--child) {
        const XrRbcFrame *caller=&stack->frames[child-1];
        const XrRbcFunction *function=&execution->module->functions[caller->function];
        /* A suspended caller's continuation is the word after its CALL.
         * The top fault uses the independent precise assertion location. */
        if (!caller->pc || caller->pc>function->code_count || !function->source_ids) continue;
        uint32_t source=function->source_ids[caller->pc-1];
        if (source) outcome->try_callers[outcome->try_caller_count++]=source;
    }
}

static void rbc_trace_line(const XrtSourceLocation *site) {
    if (!site) return;
    char point[32];
    int size = snprintf(point, sizeof(point), ":%u:%u\n", site->line, site->column);
    (void)xrt_io_write(2, "    at ", 7);
    (void)xrt_io_write(2, site->path, site->path_length);
    if (size > 0 && (size_t)size < sizeof(point)) (void)xrt_io_write(2, point, (size_t)size);
}
/* A try assertion that ends the program prints the opt-in trace the run
 * command prints for one that reaches the root, from the root's frames as
 * the fault left them. */
static void rbc_fatal_trace(void *context, const XrtExecutionFailure *failure) {
    XrRbcExecution *execution = context;
    XrRbcOutcome *outcome = execution->pending;
    if (failure->kind != XRT_FAILURE_TRY_ASSERT) return;
    xr_rbc_try_trace(execution, outcome);
    static const char heading[] = "Stack trace:\n";
    (void)xrt_io_write(2, heading, sizeof(heading) - 1);
    rbc_trace_line(xrt_try_assert_location(failure->detail.assertion));
    for (size_t i = 0; i < outcome->try_caller_count; ++i)
        rbc_trace_line(xrt_locations_get(outcome->locations, outcome->try_callers[i]));
}

typedef struct XrRbcHostedRoot {
    XrRbcExecution *execution;
    XrtHostLoop loop;
    XrtSynchronousRoot run_host;
    void *context;
} XrRbcHostedRoot;

static void rbc_hosted_root(void *context) {
    const XrRbcHostedRoot *host = context;
    xr_rbc_root(host->execution);
    if (host->execution->pending->status != XR_RBC_OK || xrt_exec_current()->status != XRT_STATUS_OK) return;
    if (xrt_main_install(&host->loop) != XRT_STATUS_OK) return;
    host->run_host(host->context);
    (void)xrt_main_uninstall();
}

typedef struct XrRbcRunHooks {
    const XrtHostExecutionControl *control;
    const XrtTestRetirementHook *retirement;
    XrtMetadataCloser test_close;
    XrRbcHostedRoot *host;
    XrtTestActionBudget test_budget;
    bool receives_temp, process_owned;
} XrRbcRunHooks;

static XrRbcOutcome *rbc_execution_run(XrRbcExecution *execution, XrRbcRunHooks hooks) {
    if (!execution || execution->consumed || (hooks.control && !hooks.control->current)) return NULL;
    execution->consumed = true;
    XrRbcOutcome *outcome = execution->pending;
    XrtExecutionStatus status;
    if (hooks.test_close) {
        status = xrt_run_embedded_test_action(outcome->locations, &outcome->failure,
            xr_rbc_root, execution, &execution->values, hooks.test_close, hooks.retirement, hooks.control,
            hooks.test_budget);
    } else if (hooks.process_owned) {
        status = xrt_run_process_owned(outcome->locations, &outcome->failure, xr_rbc_root, execution,
            &execution->values, hooks.receives_temp ? &outcome->temp : NULL);
    } else {
        XrtSynchronousRoot root = hooks.host ? rbc_hosted_root : xr_rbc_root;
        void *context = hooks.host ? (void *)hooks.host : execution;
        status = hooks.receives_temp ?
            xrt_run_embedded_receiving_temp(outcome->locations, &outcome->failure, root, context,
                &execution->values, &outcome->temp) :
            xrt_run_embedded_owned_controlled(outcome->locations, &outcome->failure, root, context,
                &execution->values, hooks.control);
    }
    if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_CLEANUP_DOUBLE)
        outcome->status = XR_RBC_CLEANUP_DOUBLE_FAILURE;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_OUTPUT)
        outcome->status = XR_RBC_OUTPUT_FAILURE;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_TYPED_PANIC)
        outcome->status = XR_RBC_TYPED_PANIC;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_NULL_UNWRAP)
        outcome->status = XR_RBC_NULL_UNWRAP;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_HOST_CLOCK)
        outcome->status = XR_RBC_HOST_CLOCK_FAILURE;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_VALUE)
        outcome->status = XR_RBC_VALUE_FAILURE;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_MESSAGE_PANIC)
        outcome->status = XR_RBC_MESSAGE_PANIC;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_TRY_ASSERT) {
        outcome->status = XR_RBC_TRY_ASSERT;
        xr_rbc_try_trace(execution,outcome);
    }
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_UNCAUGHT_ERROR)
        outcome->status = XR_RBC_UNCAUGHT_ERROR;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_TEMP)
        outcome->status = XR_RBC_TEMP_FAILURE;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_DEADLOCK)
        outcome->status = XR_RBC_DEADLOCK;
    else if (status == XRT_EXECUTION_FAILURE && outcome->failure.kind == XRT_FAILURE_TEST_TIMEOUT)
        outcome->status = XR_RBC_TEST_TIMEOUT;
    else {
        if (status != XRT_EXECUTION_COMPLETED) outcome->status = XR_RBC_INVALID;
        xrt_locations_release(outcome->locations);
        outcome->locations = NULL;
    }
    // The common boundary has restored its caller before reclaiming the sole
    // heap stack descriptor, including allocations made by skipped VM frames.
    xr_rbc_stack_free(&execution->stack);
    xrt_module_state_drop(&execution->state);
    execution->pending = NULL;
    return outcome;
}

XR_FUNC XrRbcOutcome *xr_rbc_execution_run(XrRbcExecution *execution) {
    return rbc_execution_run(execution, (XrRbcRunHooks){0});
}

XR_FUNC XrRbcOutcome *xr_rbc_execution_run_controlled(XrRbcExecution *execution,
    const XrtHostExecutionControl *control) {
    return rbc_execution_run(execution, (XrRbcRunHooks){.control=control});
}

XR_FUNC XrRbcOutcome *xr_rbc_execution_run_hosted(XrRbcExecution *execution, const XrtHostLoop *loop,
    XrtSynchronousRoot run_host, void *context, bool receives_temp) {
    if (!loop || !loop->post || !loop->quit || !run_host) return NULL;
    XrRbcHostedRoot host = {.execution=execution,.loop=*loop,.run_host=run_host,.context=context};
    return rbc_execution_run(execution, (XrRbcRunHooks){.host=&host,.receives_temp=receives_temp});
}

XR_FUNC XrRbcOutcome *xr_rbc_execution_run_receiving_temp(XrRbcExecution *execution) {
    return rbc_execution_run(execution, (XrRbcRunHooks){.receives_temp=true});
}

XR_FUNC XrRbcOutcome *xr_rbc_execution_run_process_owned(XrRbcExecution *execution, bool receives_temp) {
    return rbc_execution_run(execution, (XrRbcRunHooks){.receives_temp=receives_temp, .process_owned=true});
}

XR_FUNC XrRbcOutcome *xr_rbc_execution_run_test_action(XrRbcExecution *execution,
    const XrtTestRetirementHook *hook, XrtMetadataCloser close_metadata,
    const XrtHostExecutionControl *control, XrtTestActionBudget budget) {
    return close_metadata ? rbc_execution_run(execution,
        (XrRbcRunHooks){.control=control, .retirement=hook, .test_close=close_metadata, .test_budget=budget}) : NULL;
}

XR_FUNC bool xr_rbc_execution_root_retired(const XrRbcExecution *execution) {
    return execution && execution->consumed && xrt_value_root_empty(&execution->values);
}

static XrOsIoStatus rbc_execution_free(XrRbcExecution **execution, XrtMetadataCloser close_metadata) {
    if (!execution || !*execution) return XR_OS_IO_OK;
    XrRbcExecution *owned = *execution;
    for (XrRbcExecution *child; (child = atomic_load_explicit(&owned->retired_tasks, memory_order_acquire));) {
        XrRbcExecution *next = child->retired_next;
        XrOsIoStatus status = rbc_execution_free(&child, close_metadata);
        if (status != XR_OS_IO_OK) return status;
        atomic_store_explicit(&owned->retired_tasks, next, memory_order_relaxed);
    }
    owned->consumed = true;
    xr_rbc_stack_free(&owned->stack);
    rbc_task_args_drop(owned->task_arguments);
    owned->task_arguments = NULL;
    /* Frames may still hold the state's immortal objects, so the root
     * retires first. */
    XrOsIoStatus status = close_metadata ? xrt_value_root_drain_with(&owned->values, close_metadata) :
        xrt_value_root_drain(&owned->values);
    if (status != XR_OS_IO_OK) return status;
    xrt_module_state_drop(&owned->state);
    *execution = NULL;
    xr_free(owned->entries);
    xr_rbc_outcome_free(&owned->pending);
    xrt_module_layout_drop(&owned->layout);
    xrt_execution_failure_drop(&owned->scope_failure);
    xrt_managed_drop(owned->owned_function.owner);
    xr_rbc_owned_json_drop(&owned->json_input);
    if (owned->code_lease.owner) owned->code_lease.release(owned->code_lease.owner);
    xr_free(owned);
    return XR_OS_IO_OK;
}

XR_FUNC XrOsIoStatus xr_rbc_execution_free(XrRbcExecution **execution) {
    return rbc_execution_free(execution, NULL);
}

XR_FUNC XrOsIoStatus xr_rbc_test_action_free(XrRbcExecution **execution, XrtMetadataCloser close_metadata) {
    return rbc_execution_free(execution, close_metadata);
}

XR_FUNC XrRbcStatus xr_rbc_test_close_failure(XrOsIoStatus status, XrtLocationOwner *locations,
    XrRbcOutcome **output) {
    if (!output || *output || !locations || status == XR_OS_IO_OK) return XR_RBC_INVALID;
    XrRbcOutcome *outcome = xr_calloc(1, sizeof(*outcome));
    if (!outcome) return XR_RBC_OUT_OF_MEMORY;
    if (!xrt_locations_retain(locations)) {
        xr_free(outcome);
        return XR_RBC_VALUE_FAILURE;
    }
    outcome->locations = locations;
    outcome->status = XR_RBC_VALUE_FAILURE;
    outcome->failure = (XrtExecutionFailure){.kind=XRT_FAILURE_VALUE,
        .detail.value={.status=xrt_host_io_failure(status)}};
    *output = outcome;
    return outcome->status;
}

XR_FUNC XrRbcStatus xr_rbc_outcome_status(const XrRbcOutcome *outcome) {
    return outcome ? outcome->status : XR_RBC_INVALID;
}

XR_FUNC const XrtExecutionFailure *xr_rbc_outcome_cleanup_failure(const XrRbcOutcome *outcome,
    const XrtLocationOwner **locations) {
    if (!outcome || outcome->status != XR_RBC_CLEANUP_DOUBLE_FAILURE || !locations) return NULL;
    *locations = outcome->locations;
    return &outcome->failure;
}

XR_FUNC bool xr_rbc_outcome_bits(const XrRbcOutcome *outcome, uint64_t *output) {
    if (!outcome || outcome->status != XR_RBC_OK || !output || outcome->aggregate_bytes || outcome->json_value_result ||
        outcome->result_kind != XR_RBC_BITS) return false;
    *output = outcome->value.bits;
    return true;
}

XR_FUNC bool xr_rbc_outcome_take_json(XrRbcOutcome *outcome, XrRbcOwnedJson **empty) {
    if (!outcome || outcome->status != XR_RBC_OK || !outcome->json_result ||
        !outcome->json_result->plan || !empty || *empty)
        return false;
    *empty = outcome->json_result;
    outcome->json_result = NULL;
    return true;
}
XR_FUNC bool xr_rbc_outcome_aggregate(const XrRbcOutcome *outcome,
    XrPodType *type, const uint8_t **bytes) {
    if (!outcome || outcome->status != XR_RBC_OK || !outcome->aggregate_bytes || outcome->inline_type || !type || !bytes)
        return false;
    *type = outcome->aggregate_type;
    *bytes = outcome->aggregate_bytes;
    return true;
}
XR_FUNC bool xr_rbc_outcome_inline(const XrRbcOutcome *outcome,
    const XrtValueImage **image, uint32_t *type, const uint8_t **bytes) {
    if (!outcome || outcome->status != XR_RBC_OK || !outcome->inline_type || !image || !type || !bytes) return false;
    *image = outcome->inline_image;
    *type = outcome->inline_type;
    *bytes = outcome->aggregate_bytes;
    return true;
}
XR_FUNC bool xr_rbc_outcome_aggregate_type(const XrRbcOutcome *outcome,
    uint32_t ordinal, XrPodType *type) {
    if (!outcome || outcome->status != XR_RBC_OK || !type || ordinal >= outcome->aggregate_type_count) return false;
    *type = outcome->aggregate_types[ordinal];
    return true;
}

XR_FUNC bool xr_rbc_outcome_string(const XrRbcOutcome *outcome, const XrtManagedHeader **borrowed) {
    if (!outcome || outcome->status != XR_RBC_OK || outcome->result_kind != XR_RBC_STRING ||
        !outcome->value.string || !borrowed) return false;
    *borrowed = outcome->value.string;
    return true;
}
XR_FUNC bool xr_rbc_outcome_take_string(XrRbcOutcome *outcome, XrtManagedHeader **output) {
    if (!outcome || outcome->status != XR_RBC_OK || outcome->result_kind != XR_RBC_STRING ||
        !outcome->value.string || !output || *output) return false;
    *output = outcome->value.string;
    outcome->value.string = NULL;
    return true;
}
XR_FUNC bool xr_rbc_outcome_array(const XrRbcOutcome *outcome, const XrtManagedHeader **borrowed) {
    if (!outcome || outcome->status != XR_RBC_OK || !rbc_array_kind(outcome->result_kind) ||
        !outcome->value.array || !borrowed) return false;
    *borrowed = outcome->value.array;
    return true;
}
XR_FUNC bool xr_rbc_outcome_take_array(XrRbcOutcome *outcome, XrtManagedHeader **output) {
    if (!outcome || outcome->status != XR_RBC_OK || !rbc_array_kind(outcome->result_kind) ||
        !outcome->value.array || !output || *output) return false;
    *output = outcome->value.array; outcome->value.array = NULL;
    return true;
}
XR_FUNC bool xr_rbc_outcome_map(const XrRbcOutcome *outcome, const XrtManagedHeader **borrowed) {
    if (!outcome || outcome->status!=XR_RBC_OK || outcome->result_kind!=XR_RBC_MAP_STRING_I64 ||
        !outcome->value.string || !borrowed) return false;
    *borrowed=outcome->value.string; return true;
}
XR_FUNC bool xr_rbc_outcome_take_map(XrRbcOutcome *outcome, XrtManagedHeader **output) {
    if (!outcome || outcome->status!=XR_RBC_OK || outcome->result_kind!=XR_RBC_MAP_STRING_I64 ||
        !outcome->value.string || !output || *output) return false;
    *output=outcome->value.string; outcome->value.string=NULL; return true;
}
XR_FUNC bool xr_rbc_outcome_function(const XrRbcOutcome *outcome,const XrtFunction **borrowed) {
    if (!outcome || outcome->status!=XR_RBC_OK || outcome->result_kind!=XR_RBC_FUNCTION ||
        !outcome->function.entry || !outcome->function.owner || !borrowed) return false;
    *borrowed=&outcome->function;
    return true;
}
XR_FUNC bool xr_rbc_outcome_take_function(XrRbcOutcome *outcome,XrtFunction *empty) {
    const XrtFunction *borrowed=NULL;
    if (!empty || empty->entry || empty->environment || empty->owner ||
        !xr_rbc_outcome_function(outcome,&borrowed)) return false;
    *empty=*borrowed;
    outcome->function=(XrtFunction){0};
    return true;
}
XR_FUNC bool xr_rbc_outcome_value_failure(const XrRbcOutcome *outcome,
    XrXirValueStatus *status, uint32_t *source_id, const XrtLocationOwner **locations) {
    if (!outcome || outcome->status != XR_RBC_VALUE_FAILURE || !status || !source_id || !locations) return false;
    *status = outcome->failure.detail.value.status;
    *source_id = outcome->failure.detail.value.source_id;
    *locations = outcome->locations;
    return true;
}

XR_FUNC uint32_t xr_rbc_outcome_directory_close_source(const XrRbcOutcome *outcome) {
    return outcome && outcome->status == XR_RBC_VALUE_FAILURE ? outcome->failure.detail.value.directory_close_source_id : 0;
}

XR_FUNC bool xr_rbc_outcome_output_failure(const XrRbcOutcome *outcome,
    XrtOutputFailure *facts, const XrtLocationOwner **borrowed_locations) {
    if (!outcome || outcome->status != XR_RBC_OUTPUT_FAILURE || !facts || !borrowed_locations)
        return false;
    *facts = outcome->failure.detail.output;
    *borrowed_locations = outcome->locations;
    return true;
}

XR_FUNC bool xr_rbc_outcome_arithmetic_panic(const XrRbcOutcome *outcome,
    XrtArithmeticPanic *facts, const XrtLocationOwner **borrowed_locations) {
    if (!outcome || outcome->status != XR_RBC_TYPED_PANIC || !facts || !borrowed_locations)
        return false;
    *facts = outcome->failure.detail.panic;
    *borrowed_locations = outcome->locations;
    return true;
}

XR_FUNC bool xr_rbc_outcome_null_unwrap(const XrRbcOutcome *outcome,
    uint32_t *source_id, const XrtLocationOwner **borrowed_locations) {
    if (!outcome || outcome->status != XR_RBC_NULL_UNWRAP || !source_id || !borrowed_locations) return false;
    *source_id = outcome->failure.detail.panic.source_id;
    *borrowed_locations = outcome->locations;
    return true;
}

XR_FUNC bool xr_rbc_outcome_message_panic(const XrRbcOutcome *outcome, uint32_t *code,
    const char **bytes, size_t *length, uint32_t *source, const XrtLocationOwner **locations) {
    if (!outcome || outcome->status != XR_RBC_MESSAGE_PANIC || !code || !bytes || !length || !source || !locations ||
        outcome->failure.kind != XRT_FAILURE_MESSAGE_PANIC || !outcome->failure.detail.message.message) return false;
    const XrtStringBacking *message = (const XrtStringBacking *)outcome->failure.detail.message.message;
    *code = outcome->failure.detail.message.code;
    *source = outcome->failure.detail.message.source_id;
    *bytes = message->bytes;
    *length = message->length;
    *locations = outcome->locations;
    return true;
}

XR_FUNC bool xr_rbc_outcome_host_clock_failure(const XrRbcOutcome *outcome,
    XrtHostClockFailure *facts, const XrtLocationOwner **borrowed_locations) {
    if (!outcome || outcome->status != XR_RBC_HOST_CLOCK_FAILURE || !facts || !borrowed_locations)
        return false;
    *facts = outcome->failure.detail.clock;
    *borrowed_locations = outcome->locations;
    return true;
}

XR_FUNC const XrtTryAssertFailure *xr_rbc_outcome_try_assert(const XrRbcOutcome *outcome) {
    return outcome && outcome->status==XR_RBC_TRY_ASSERT ? outcome->failure.detail.assertion : NULL;
}

XR_FUNC const XrtErrorSnapshot *xr_rbc_outcome_uncaught_error(const XrRbcOutcome *outcome) {
    return outcome && outcome->status==XR_RBC_UNCAUGHT_ERROR ? outcome->failure.detail.error : NULL;
}

XR_FUNC const XrtDeadlockReport *xr_rbc_outcome_deadlock(const XrRbcOutcome *outcome) {
    return outcome && outcome->status==XR_RBC_DEADLOCK ? outcome->failure.detail.deadlock : NULL;
}

XR_FUNC const XrtSourceLocation *xr_rbc_outcome_test_timeout_location(const XrRbcOutcome *outcome) {
    return outcome && outcome->status == XR_RBC_TEST_TIMEOUT
        ? xrt_locations_get(outcome->locations, outcome->failure.detail.test_timeout_source) : NULL;
}

XR_FUNC size_t xr_rbc_outcome_try_trace_count(const XrRbcOutcome *outcome) {
    return xr_rbc_outcome_try_assert(outcome) && outcome->try_trace ? 1+outcome->try_caller_count : 0;
}

XR_FUNC const XrtSourceLocation *xr_rbc_outcome_try_trace_at(const XrRbcOutcome *outcome,size_t index) {
    if (index>=xr_rbc_outcome_try_trace_count(outcome)) return NULL;
    if (!index) return xrt_try_assert_location(outcome->failure.detail.assertion);
    return xrt_locations_get(outcome->locations,outcome->try_callers[index-1]);
}

XR_FUNC bool xr_rbc_outcome_take_temp(XrRbcOutcome *outcome, XrtTempFailure *empty) {
    return outcome && outcome->status == XR_RBC_TEMP_FAILURE &&
        xrt_temp_failure_take(&outcome->temp, empty);
}
XR_FUNC const XrtSourceLocation *xr_rbc_outcome_temp_location(const XrRbcOutcome *outcome) {
    return outcome && outcome->status == XR_RBC_TEMP_FAILURE ?
        xrt_locations_get(outcome->locations, outcome->temp.source_id) : NULL;
}

XR_FUNC bool xr_rbc_outcome_free(XrRbcOutcome **outcome) {
    if (!outcome || !*outcome) return true;
    XrRbcOutcome *owned = *outcome;
    if (owned->temp.owner) return false;
    xr_free(owned->try_callers);
    *outcome = NULL;
    xrt_execution_failure_drop(&owned->failure);
    xr_free(owned->aggregate_bytes);
    xr_free(owned->aggregate_types);
    xr_rbc_owned_json_drop(&owned->json_result);
    if (owned->inline_code.owner) owned->inline_code.release(owned->inline_code.owner);
    xrt_managed_drop(owned->capture_owner);
    if (owned->result_kind == XR_RBC_STRING || owned->result_kind == XR_RBC_MAP_STRING_I64 || owned->result_kind == XR_RBC_SET_I64 ||
        rbc_array_kind(owned->result_kind)) xrt_managed_drop(owned->value.string);
    xrt_managed_drop(owned->function.owner);
    xrt_locations_release(owned->locations);
    xr_free(owned);
    return true;
}

XR_FUNC const char *xr_rbc_dispatch_name(void) {
#if defined(__clang__) || defined(__GNUC__)
    return "computed-goto";
#else
    return "switch";
#endif
}

#include "xrbc_ctfe.inc.c"
