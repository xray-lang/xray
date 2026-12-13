/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_value_execute.inc.c - Actual typed values in stable activation homes
 *
 * KEY CONCEPT:
 *   Activations borrow code and normalized formal places. Their frames own
 *   every real reference; movable banks contain only scalar or POD transport.
 */
#include "xray_native_task_array.h"
#include "runtime/native/xnative_string_backing_ops.h"
#include "runtime/native/xnative_array_ops.h"
#include "runtime/native/xnative_host_environment.h"
#include "runtime/native/xnative_map_backing.h"
#include "runtime/native/xnative_set_backing.h"
#include "runtime/native/xnative_values.h"
#include "xray_native_values.h"

typedef struct RbcValueActivation RbcValueActivation;
static bool rbc_generator_construct(XrRbcStack *, RbcValueActivation *, XrRbcValueAccess, uint32_t source);
static XrtManagedStatus rbc_submit_owned_task(XrRbcStack *, RbcValueActivation *, XrRbcValueAccess,
    uint32_t source, XrtTaskScope *, XrtTaskHandle *empty);
typedef struct RbcValueOrigin { RbcValueActivation *activation; uint32_t value; } RbcValueOrigin;
typedef struct RbcValuePayload {
    uint8_t *address;
    const XrLirHomeBytes *spans;
    size_t span_count, size;
    XrPodType packed;
    bool lanes;
} RbcValuePayload;
typedef struct RbcValuePublication {
    RbcValuePayload destination, clear;
    const uint8_t *snapshot;
} RbcValuePublication;
typedef struct RbcMapParameter {
    const uint8_t *address; /* Actual owner field, never a cached backing. */
} RbcMapParameter;
typedef union RbcParameterStorage {
    RbcMapParameter map;
    XrtFunction function;
    XrtManagedHeader *cell;
} RbcParameterStorage;
XR_STATIC_ASSERT(sizeof(RbcParameterStorage) == sizeof(XrtFunction),
    "Map parameter addresses reuse the existing capture storage");
/* The caller's owner field behind a borrowed formal, recorded by an owner
 * call; empty for an activation entered any other way. */
typedef struct RbcFormalOwner {
    const XrtManagedFrameLocations *locations;
    size_t slot;
} RbcFormalOwner;
/* Only xr_rbc_dispatch_task handles this private interpreter return. */
static const XrRbcStatus rbc_guarded_dispatch_needed = (XrRbcStatus)(XR_RBC_CLEANUP_DOUBLE_FAILURE + 1);

typedef struct RbcGuardedCall {
    XrtManagedHeader *release;
    XrtManagedFrame *boundary;
    XrtClassI64Borrow integer;
    XrtProtectedI64Write write;
} RbcGuardedCall;

static bool rbc_guard_armed(const RbcGuardedCall *guard) {
    return guard && (guard->release || guard->integer.owner || guard->write.owner);
}

static int64_t *rbc_guard_i64_address(const RbcGuardedCall *guard) {
    if (!guard) return NULL;
    if (guard->integer.owner) return guard->integer.field;
    return guard->write.owner ? guard->write.value : NULL;
}

static void rbc_guard_finish(RbcGuardedCall *guard, bool failed) {
    if (guard->integer.owner) xrt_class_i64_borrow_end(&guard->integer);
    if (guard->write.owner) xrt_protected_i64_end_write(&guard->write);
    if (guard->release) {
        if (failed) xrt_atomic_guard_release(guard->release, 0);
        xrt_managed_drop(guard->release);
        guard->release = NULL;
    }
}

struct RbcValueActivation {
    XrtChannelSendFailure send_failure;
    RbcValueActivation *previous;
    /* The selected edge may move owners before publishing the awaited owner. */
    XrtManagedHeader *awaited_owner;
    XrtTaskResultKind awaited_kind;
    const XrRbcValueCode *code;
    const XrtValueImage *image;
    uint32_t function;
    bool atomic_retry;
    uint64_t atomic_observed;
    size_t depth, bytes;
    XrtManagedFrame *frame;
    uint8_t *payload;
    XrtManagedFrameLocations frame_locations;
    RbcValueOrigin *parameters;
    const uint8_t **borrowed_parameters;
    RbcParameterStorage *parameter_storage;
    RbcFormalOwner *formal_owners;
    RbcTaskArgument *task_arguments;
    XrtPlaceEdge *edges;
    RbcValuePublication *publications;
    uint8_t *snapshots;
    size_t edge_capacity, publication_capacity, snapshot_capacity, publication_count;
    bool owned_code; /* Only a genuine immutable code owner supplies sealed plans. */
    bool backings_ready; /* Set only after this execution's complete backing setup succeeds. */
    bool receiving_call;
    /* Compiler-owned code with resolved owner plans and, when it owns any
     * slot, an entered Frame: the inline owner reads need nothing else. */
    bool inline_owner_reads;
    /* The execution's borrowed literal Strings by module literal index. */
    XrtManagedHeader **literals;
    uint32_t invoke_error, invoke_status;
    const XrLirHomeCall *receiving_slice_call;
    RbcGuardedCall *guard;
};
/* Store a producer's new owner into one of this activation's owner fields;
 * the field's previous owner retires. A rejected producer leaves it as is. */
static XrtManagedStatus rbc_value_store_owner(RbcValueActivation *activation, size_t slot,
    XrtManagedStatus status, XrtManagedHeader *made) {
    XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations, slot);
    if (status == XRT_MANAGED_OK && !home) status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(made);
        return status;
    }
    xrt_managed_home_store(home, made);
    return XRT_MANAGED_OK;
}
/* Store a one-owner Nullable producer's result, where NULL is None, into the
 * value's canonical Nullable home: its tag and its owner field. */
static XrtManagedStatus rbc_value_store_nullable(RbcValueActivation *activation, const XrLirValueHome *home,
    XrtManagedStatus status, XrtManagedHeader *made) {
    XrtManagedHeader **owner = status == XRT_MANAGED_OK ?
        xrt_managed_frame_local_owner(&activation->frame_locations, home->first_owner) : NULL;
    XrtHostNullableOwner *value = owner ? (XrtHostNullableOwner *)(void *)
        ((unsigned char *)activation->frame_locations.payload + home->offset) : NULL;
    if (status == XRT_MANAGED_OK && (!value || &value->owner != owner)) status = XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(made);
        return status;
    }
    xrt_managed_home_replace(owner, made);
    value->present = made != NULL;
    return XRT_MANAGED_OK;
}
/* An activation's metadata layout depends only on its immutable value code,
 * value image and code owner, so an execution computes it once per function. */
typedef struct RbcValueLayout {
    size_t bytes, leaves, rows, snapshots, snapshot_alignment, payload_alignment;
    bool guarded_call;
} RbcValueLayout;
/* A returning activation leaves its block here, still billed, for the next
 * call of the same function; deeper recursion allocates as before. */
/* Per function of the running module: its activation layout, one retired
 * activation to reuse, and the module facts every activation records. */
typedef struct RbcValueFunctionCache {
    RbcValueLayout layout;
    RbcValueActivation *spare;
    const XrtValueImage *image;
    bool ready, owned_code;
} RbcValueFunctionCache;
struct XrRbcValueRuntime {
    XrtBillingOwner *billing;
    XrtManagedRoot *root;
    /* The module's literals borrowed from the execution's literal table, by
     * module literal index, empty until first use; the table outlives them. */
    XrtManagedHeader **literals;
    uint32_t literal_count;
    RbcValueActivation *top;
    RbcValueFunctionCache *functions;
    uint32_t function_count;
    XrtCaptureType **environments;
    uint32_t environment_count;
    XrtBoundClass buffer_storage, buffer_pointer, readonly_pointer;
};
static void rbc_value_environment_set_drop(XrRbcValueRuntime *runtime) {
    for (uint32_t n=0;n<runtime->environment_count;++n) xrt_capture_type_drop(&runtime->environments[n]);
    if (runtime->environments) xrt_managed_metadata_free(runtime->billing,runtime->environments,
        (size_t)runtime->environment_count*sizeof(*runtime->environments));
    runtime->environments=NULL; runtime->environment_count=0;
}
/* Every child shares its execution's nominal plans. Rebinding the same
 * image for a child would create a distinct class identity for its arguments. */
static XrRbcStack *rbc_value_plan_owner(XrRbcStack *stack) {
    return stack->task_owner ? &stack->task_owner->stack : stack;
}
static XrtManagedStatus rbc_value_plan_set(const XrRbcModule *module, XrRbcStack *stack) {
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    if (stack->layout)
        return module->state_spec && module->state_spec->values == image ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    if (rbc_value_plan_owner(stack)->plans) return XRT_MANAGED_OK;
    /* A sealed value image can be owned by code with no callable entries. */
    const XrRbcCodeOwner *code = xr_rbc_module_code_owner(module);
    if (!code || !image || !image->type_count || !stack->task_owner || rbc_value_plan_owner(stack)!=stack)
        return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing=NULL;
    XrtManagedStatus status=xrt_native_values_prepare(&stack->task_owner->values,&billing);
    if (status!=XRT_MANAGED_OK) return status;
    return xrt_value_image_bind(billing,image,
        (XrtManagedLease){(void *)code,xr_rbc_code_owner_retain,xr_rbc_code_owner_release},&stack->plans);
}
/* Publish once on the root before any guest worker can run. Workers only
 * read the set, including when a worker is the first user of a nominal value. */
static XrtManagedStatus rbc_value_publish_worker_plans(const XrRbcModule *module,XrRbcStack *stack) {
    XrRbcStack *owner=rbc_value_plan_owner(stack);
    if (owner->worker_plans_ready) return XRT_MANAGED_OK;
    if (owner!=stack) return XRT_MANAGED_ARGUMENT;
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    if (!owner->layout && image && image->type_count && xr_rbc_module_code_owner(module)) {
        XrtManagedStatus status=rbc_value_plan_set(module,owner);
        if (status!=XRT_MANAGED_OK) return status;
    }
    owner->worker_plans_ready=true;
    return XRT_MANAGED_OK;
}
/* The execution's plan of an image type: the module State's own plans when
 * the program has State, otherwise its image plans. Plans named in a sealed
 * frame spec belong to compilation and are never used. */
static XrtManagedStatus rbc_value_image_plan(const XrRbcModule *module, XrRbcStack *stack, uint32_t type,
    const XrtValuePlan **plan) {
    XrtManagedStatus status=rbc_value_plan_set(module,stack);
    if (status!=XRT_MANAGED_OK) return status;
    return stack->layout ? xrt_module_layout_plan(stack->layout,type,plan) :
        xrt_value_image_get(rbc_value_plan_owner(stack)->plans,type,plan);
}
enum { RBC_VALUE_HOMES_INLINE = 16 };
/* Enter a frame whose value homes retire through the execution's plans. */
static XrtManagedStatus rbc_value_frame_enter(const XrRbcModule *module, XrRbcStack *stack, XrtManagedRoot *root,
    const XrLirValueHomes *homes, XrtManagedFrameLocations *output) {
    size_t count=homes->frame.value_home_count;
    if (!count) return xrt_managed_frame_enter_locations(root,&homes->frame,output);
    if (!homes->value_home_types || !homes->frame.value_homes) return XRT_MANAGED_ARGUMENT;
    XrtManagedValueHome inline_rows[RBC_VALUE_HOMES_INLINE], *rows=inline_rows;
    if (count>RBC_VALUE_HOMES_INLINE) {
        if (count>SIZE_MAX/sizeof(*rows)) return XRT_MANAGED_OVERFLOW;
        rows=xr_malloc(count*sizeof(*rows));
        if (!rows) return XRT_MANAGED_OOM;
    }
    XrtManagedStatus status=XRT_MANAGED_OK;
    for (size_t i=0;status==XRT_MANAGED_OK && i<count;++i) {
        const XrtValuePlan *plan=NULL;
        status=rbc_value_image_plan(module,stack,homes->value_home_types[i],&plan);
        rows[i]=(XrtManagedValueHome){homes->frame.value_homes[i].offset,homes->frame.value_homes[i].size,plan};
    }
    XrtManagedFrameSpec spec=homes->frame;
    spec.value_homes=rows;
    spec.value_drop=xrt_value_home_drop;
    /* The frame copies its rows, so they need not outlive entry. */
    if (status==XRT_MANAGED_OK) status=xrt_managed_frame_enter_locations(root,&spec,output);
    if (rows!=inline_rows) xr_free(rows);
    return status;
}
static XrtManagedStatus rbc_value_environments(const XrRbcModule *module, XrRbcStack *stack) {
    XrRbcValueRuntime *runtime=stack->values;
    if (runtime->environments) return XRT_MANAGED_OK;
    const XrtValueImage *image=xr_rbc_module_value_image(module);
    const XrRbcCodeOwner *code=xr_rbc_code_owner_borrow((XrtManagedLease){module->code_lease.owner,
        module->code_lease.retain,module->code_lease.release});
    if (!code || !image || !image->type_count) return XRT_MANAGED_ARGUMENT;
    size_t count=image->type_count;
    if (count>SIZE_MAX/sizeof(*runtime->environments)) return XRT_MANAGED_OVERFLOW;
    XrtManagedStatus status = rbc_value_plan_set(module,stack);
    void *storage=NULL;
    if (status==XRT_MANAGED_OK) status=xrt_managed_metadata_allocate(runtime->billing,
        (size_t)image->type_count*sizeof(*runtime->environments),&storage);
    if (status==XRT_MANAGED_OK) {
        runtime->environments=storage; runtime->environment_count=image->type_count;
        for (uint32_t n=0;n<image->type_count;++n) runtime->environments[n]=NULL;
    }
    for (uint32_t n=0;status==XRT_MANAGED_OK && n<image->type_count;++n) {
        if (image->types[n].kind!=XRT_VALUE_ENVIRONMENT && image->types[n].kind!=XRT_VALUE_CELL) continue;
        const XrtValuePlan *plan=NULL;
        status=stack->layout ? xrt_module_layout_plan(stack->layout,n+1,&plan) : xrt_value_image_get(rbc_value_plan_owner(stack)->plans,n+1,&plan);
        if (status==XRT_MANAGED_OK) status=xrt_capture_type_new(runtime->billing,plan,&runtime->environments[n]);
    }
    if (status!=XRT_MANAGED_OK) rbc_value_environment_set_drop(runtime);
    return status;
}
static bool rbc_value_extent(size_t *bytes, size_t count, size_t stride) {
    if (*bytes > SIZE_MAX - 7u) return false;
    *bytes = (*bytes + 7u) & ~(size_t)7u;
    if (count && stride > (SIZE_MAX - *bytes) / count) return false;
    *bytes += count * stride;
    return true;
}
static XrtManagedStatus rbc_value_runtime(XrRbcStack *stack, uint32_t source) {
    if (stack->values) return XRT_MANAGED_OK;
    XrtBillingOwner *billing = NULL;
    XrtManagedStatus status = xrt_native_values_prepare(xrt_value_root_current(source),&billing);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_billing_owner_retain(billing)) return XRT_MANAGED_REFCOUNT;
    void *memory = NULL;
    status = xrt_managed_metadata_allocate(billing,sizeof(XrRbcValueRuntime),&memory);
    if (status != XRT_MANAGED_OK) { xrt_billing_owner_drop(billing); return status; }
    XrRbcValueRuntime *runtime = memory;
    *runtime = (XrRbcValueRuntime){.billing=billing};
    stack->values = runtime;
    return XRT_MANAGED_OK;
}
static bool rbc_value_capacities(const XrRbcValueCode *code, const XrtValueImage *image,
    size_t *leaves, size_t *rows, size_t *snapshots, size_t *alignment, bool *guarded_call) {
    *alignment = 8;
    *leaves = 0; *rows = 1; *snapshots = 8;
    const XrLirValueHomes *homes = code->homes;
    if (homes) for (size_t v = 1; v <= (size_t)homes->value_count; ++v) {
        const XrLirValueHome *home = &homes->values[v];
        if (home->owner_count > *leaves) *leaves = home->owner_count;
        if (home->size > *snapshots) *snapshots = home->size;
        if (image && home->type && home->type <= image->type_count) {
            const XrtValueImageType *type = &image->types[home->type - 1];
            if ((type->kind == XRT_VALUE_RECORD || type->kind == XRT_VALUE_TUPLE) && type->alignment > *alignment)
                *alignment = type->alignment;
        }
    }
    for (size_t n = 0; n < code->access_count; ++n) {
        XrRbcValueAccess access = code->accesses[n];
        *guarded_call |= access.operation == XR_RBC_VALUE_GUARDED_I64_READ_CALL ||
            access.operation == XR_RBC_VALUE_GUARDED_I64_CALL || access.operation == XR_RBC_VALUE_GUARDED_UNIT_CALL ||
            access.operation == XR_RBC_VALUE_CLASS_I64_REF_CALL || access.operation == XR_RBC_VALUE_PROTECTED_I64_CALL ||
            access.operation == XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE;
        if (access.operation == XR_RBC_VALUE_CHECKED_TASK_AGGREGATE) {
            size_t count = access.source;
            if (count > SIZE_MAX / sizeof(XrtTaskHandle)) return false;
            size_t bytes = count * sizeof(XrtTaskHandle);
            if (bytes > *snapshots) *snapshots = bytes;
        }
        if (access.operation == XR_RBC_VALUE_CLASS_NEW || access.operation == XR_RBC_VALUE_CHECKED_CAPTURE_NEW) {
            const XrLirValueHome *home=rbc_value_home(code,access.result);
            if (!image || !image->types || !home || !home->type || home->type>image->type_count) return false;
            const XrtValueImageType *type=&image->types[home->type-1];
            if (type->kind!=XRT_VALUE_CLASS || !type->element || type->element>=home->type) return false;
            const XrtValueImageType *row = &image->types[type->element-1];
            if (row->alignment > *alignment) *alignment = row->alignment;
            size_t bytes = row->size;
            if (bytes>*snapshots) *snapshots=bytes;
        }
        if (access.operation == XR_RBC_VALUE_MAP_LITERAL) {
            size_t count = access.count;
            size_t stride = sizeof(XrtMapStringLiteralInput) > sizeof(XrtMapLiteralInput) ?
                sizeof(XrtMapStringLiteralInput) : sizeof(XrtMapLiteralInput);
            if (sizeof(XrtMapJsonValueInput) > stride) stride = sizeof(XrtMapJsonValueInput);
            if (sizeof(XrtMapRecordValueInput) > stride) stride = sizeof(XrtMapRecordValueInput);
            if (count > SIZE_MAX / stride) return false;
            size_t bytes = count * stride;
            if (bytes > *snapshots) *snapshots = bytes;
        }
        if (access.operation==XR_RBC_VALUE_FUNCTION_NEW) {
            size_t bytes=0;
            for (uint32_t p=0;p<access.count;++p) {
                const XrLirValueHome *home=rbc_value_home(code,code->arguments[access.first+p]);
                size_t size=home && home->type ? home->size : 8;
                if (bytes>SIZE_MAX-size) return false;
                bytes+=size;
            }
            if (bytes>*snapshots) *snapshots=bytes;
        }
        if ((access.operation==XR_RBC_VALUE_ARRAY && access.index==XR_LIR_ARRAY_OP_NEW) ||
            (access.operation==XR_RBC_VALUE_MAP && access.index==XR_LIR_MAP_OP_NEW)) {
            size_t count=access.count, stride=8;
            const XrLirValueHome *home=rbc_value_home(code,access.result);
            if (access.operation==XR_RBC_VALUE_ARRAY && image && image->types &&
                home && home->type && home->type<=image->type_count) {
                const XrtValueImageType *array=&image->types[home->type-1];
                if (array->kind==XRT_VALUE_ARRAY_INLINE) {
                    if (!array->element || (array->element >= home->type &&
                        !xrt_value_image_recursive_array_pair(image, home->type - 1))) return false;
                    const XrtValueImageType *element = &image->types[array->element-1];
                    if (element->alignment > *alignment) *alignment = element->alignment;
                    stride = element->size;
                }
            }
            if (!stride || count>SIZE_MAX/stride) return false;
            if (count*stride>*snapshots) *snapshots=count*stride;
        }
        if (access.operation==XR_RBC_VALUE_CALL || access.operation==XR_RBC_VALUE_INVOKE ||
            access.operation==XR_RBC_VALUE_CHECKED_PIPE_CALL ||
            access.operation==XR_RBC_VALUE_INVOKE_INDIRECT || access.operation==XR_RBC_VALUE_FUNCTION_CALL) {
            uint32_t count = access.operation == XR_RBC_VALUE_CHECKED_PIPE_CALL ? access.source : access.count;
            size_t bytes=0;
            for (uint32_t p=0;p<count;++p) {
                const XrLirValueHome *home=rbc_value_home(code,code->arguments[access.first+p]);
                size_t size=home && home->owner_count ? 0 : home && home->type ? home->size : 8;
                if (bytes>SIZE_MAX-size) return false;
                bytes+=size;
            }
            if (count>*rows) *rows=count;
            if (bytes>*snapshots) *snapshots=bytes;
            continue;
        }
        if (access.operation != XR_RBC_VALUE_EDGE) continue;
        size_t count = 0, bytes = 0;
        for (uint32_t p = 0; p < access.count; ++p) {
            uint32_t target = code->arguments[access.first + (size_t)p * 2 + 1];
            const XrLirValueHome *home = rbc_value_home(code,target);
            size_t size = home && home->type ? home->size : 8;
            size_t owners=home ? home->owner_count : 0;
            if (home && home->view_workspace) {
                if (owners==SIZE_MAX) return false;
                ++owners;
            }
            if (bytes > SIZE_MAX - size || count > SIZE_MAX - owners) return false;
            bytes += size; count += owners;
        }
        if (count > *leaves) *leaves = count;
        if (access.count > *rows) *rows = access.count;
        if (bytes > *snapshots) *snapshots = bytes;
    }
    return true;
}
static XrRbcStatus rbc_value_preparation_failure(XrtManagedStatus status, uint32_t source,
    XrtManagedStatus *checked) {
    if (!checked) return rbc_fail_managed(status,source);
    *checked = status;
    return XR_RBC_OK;
}

static XrtManagedStatus rbc_value_layout(const XrRbcValueCode *code,
    const XrtValueImage *image, RbcValueLayout *output) {
    RbcValueLayout layout = {.bytes = sizeof(RbcValueActivation)};
    /* An inline record home keeps its declared alignment, so the one payload
     * region reserves the padding its own rounding may consume. */
    layout.payload_alignment = code->homes && code->homes->frame.payload_alignment ?
        code->homes->frame.payload_alignment : 1;
    if (layout.payload_alignment & (layout.payload_alignment - 1)) return XRT_MANAGED_OVERFLOW;
    size_t payload_bytes = code->homes && !code->homes->owned_frame_needed ?
        code->homes->frame.payload_size : 0;
    if (payload_bytes && !rbc_value_extent(&payload_bytes,layout.payload_alignment - 1,1))
        return XRT_MANAGED_OVERFLOW;
    if (!rbc_value_capacities(code,image,&layout.leaves,&layout.rows,&layout.snapshots,&layout.snapshot_alignment,
            &layout.guarded_call) ||
        (layout.guarded_call && !rbc_value_extent(&layout.bytes, 1, sizeof(RbcGuardedCall))) ||
        layout.snapshots > SIZE_MAX - (layout.snapshot_alignment - 8) ||
        !rbc_value_extent(&layout.bytes,code->parameter_count,sizeof(RbcValueOrigin)) ||
        !rbc_value_extent(&layout.bytes,code->parameter_count,sizeof(const uint8_t *)) ||
        !rbc_value_extent(&layout.bytes,code->parameter_count,sizeof(RbcParameterStorage)) ||
        !rbc_value_extent(&layout.bytes,code->parameter_count,sizeof(RbcFormalOwner)) ||
        !rbc_value_extent(&layout.bytes,layout.leaves,sizeof(XrtPlaceEdge)) ||
        !rbc_value_extent(&layout.bytes,layout.rows,sizeof(RbcValuePublication)) ||
        !rbc_value_extent(&layout.bytes,layout.snapshots + layout.snapshot_alignment - 8,1) ||
        !rbc_value_extent(&layout.bytes,payload_bytes,1))
        return XRT_MANAGED_OVERFLOW;
    *output = layout;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_function_cache(XrRbcValueRuntime *runtime, const XrRbcModule *module,
    uint32_t function, RbcValueFunctionCache **output) {
    if (!runtime->functions) {
        if (!module->function_count || module->function_count > UINT32_MAX ||
            module->function_count > SIZE_MAX / sizeof(*runtime->functions)) return XRT_MANAGED_OVERFLOW;
        void *memory = NULL;
        XrtManagedStatus status = xrt_managed_metadata_allocate(runtime->billing,
            module->function_count * sizeof(*runtime->functions),&memory);
        if (status != XRT_MANAGED_OK) return status;
        memset(memory,0,module->function_count * sizeof(*runtime->functions));
        runtime->functions = memory;
        runtime->function_count = (uint32_t)module->function_count;
        /* Activations keep this array's address, so it is made once, before any. */
        if (module->literal_count) {
            if (module->literal_count > UINT32_MAX || module->literal_count > SIZE_MAX / sizeof(*runtime->literals))
                return XRT_MANAGED_OVERFLOW;
            void *literals = NULL;
            status = xrt_managed_metadata_allocate(runtime->billing,
                module->literal_count * sizeof(*runtime->literals),&literals);
            if (status != XRT_MANAGED_OK) return status;
            memset(literals,0,module->literal_count * sizeof(*runtime->literals));
            runtime->literals = literals;
            runtime->literal_count = (uint32_t)module->literal_count;
        }
    }
    if (function >= runtime->function_count) return XRT_MANAGED_ARGUMENT;
    *output = &runtime->functions[function];
    return XRT_MANAGED_OK;
}
static XR_AINLINE void rbc_value_retire_activation(XrRbcValueRuntime *runtime, RbcValueActivation *activation) {
    if (activation->awaited_owner) {
        xrt_managed_drop(activation->awaited_owner);
        activation->awaited_owner = NULL;
    }
    activation->awaited_kind = XRT_TASK_VALUE;
    RbcValueFunctionCache *cache = runtime->functions && activation->function < runtime->function_count ?
        &runtime->functions[activation->function] : NULL;
    if (cache && cache->ready && !cache->spare && cache->layout.bytes == activation->bytes) {
        cache->spare = activation;
        return;
    }
    xrt_managed_metadata_free(runtime->billing,activation,activation->bytes);
}
/* A retired activation of the same function keeps its layout and the
 * addresses of all its parts; reusing it restarts only per-call state, an
 * inline payload and the formals. The Frame, if any, is entered afterwards. */
static XR_AINLINE void rbc_value_activation_restart(RbcValueActivation *activation, RbcValueActivation *previous,
    size_t depth, bool formals) {
    activation->previous = previous;
    activation->depth = depth;
    activation->frame = NULL;
    activation->frame_locations = (XrtManagedFrameLocations){0};
    activation->task_arguments = NULL;
    activation->publication_count = 0;
    activation->backings_ready = activation->receiving_call = activation->inline_owner_reads = false;
    activation->invoke_error = activation->invoke_status = 0;
    activation->receiving_slice_call = NULL;
    XR_DCHECK(!rbc_guard_armed(activation->guard),
        "reused activations own no guarded invocation");
    activation->payload = NULL;
    for (uint32_t p = 0; formals && p < activation->code->parameter_count; ++p) {
        activation->parameters[p] = (RbcValueOrigin){0};
        activation->borrowed_parameters[p] = NULL;
        memset(&activation->parameter_storage[p], 0, sizeof(activation->parameter_storage[p]));
        activation->formal_owners[p] = (RbcFormalOwner){0};
    }
}
static XrRbcStatus rbc_values_enter_frame(const XrRbcModule *, XrRbcStack *, XrRbcValueRuntime *,
    const XrRbcValueCode *, RbcValueActivation *, uint32_t, uint32_t, XrtManagedStatus *);
static XrRbcStatus rbc_values_prepare(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t function, uint32_t source, XrtManagedStatus *checked) {
    const XrRbcValueCode *code = xr_rbc_module_value_code(module,function);
    if (!code) return XR_RBC_OK;
    if (!stack->depth || function >= module->function_count || stack->frames[stack->depth - 1].function != function)
        return XR_RBC_INVALID;
    if (checked && code->string_binding_setup)
        return XR_RBC_INVALID;
    if (code->directory_frame_source) source = code->directory_frame_source;
    else if (code->process_constructor_source) source = code->process_constructor_source;
    XrtManagedStatus status = rbc_value_runtime(stack,source);
    if (status != XRT_MANAGED_OK) return rbc_value_preparation_failure(status,source,checked);
    XrRbcValueRuntime *runtime = stack->values;
    if (runtime->top && runtime->top->depth == stack->depth) return XR_RBC_INVALID;
    RbcValueFunctionCache *cache = runtime->functions && function < runtime->function_count ?
        &runtime->functions[function] : NULL;
    if (!cache) {
        status = rbc_value_function_cache(runtime,module,function,&cache);
        if (status != XRT_MANAGED_OK) return rbc_value_preparation_failure(status,source,checked);
    }
    if (!cache->ready) {
        cache->image = xr_rbc_module_value_image(module);
        cache->owned_code = xr_rbc_module_code_owner(module) != NULL;
        status = rbc_value_layout(code,cache->image,&cache->layout);
        if (status != XRT_MANAGED_OK) return rbc_value_preparation_failure(status,source,checked);
        cache->ready = true;
    }
    const XrtValueImage *image = cache->image;
    const RbcValueLayout layout = cache->layout;
    size_t bytes = layout.bytes, leaves = layout.leaves, rows = layout.rows, snapshots = layout.snapshots;
    size_t snapshot_alignment = layout.snapshot_alignment;
    size_t payload_alignment = layout.payload_alignment;
    void *memory = cache->spare;
    cache->spare = NULL;
    RbcValueActivation *activation = memory;
    if (activation) {
        /* An inline payload keeps its address and restarts empty. */
        void *payload = activation->payload;
        rbc_value_activation_restart(activation,runtime->top,stack->depth,true);
        if (code->homes && !code->homes->owned_frame_needed && code->homes->frame.payload_size) {
            activation->payload = payload;
            memset(payload,0,code->homes->frame.payload_size);
        }
        return rbc_values_enter_frame(module,stack,runtime,code,activation,function,source,checked);
    }
    status = xrt_managed_metadata_allocate(runtime->billing,bytes,&memory);
    if (status != XRT_MANAGED_OK) return rbc_value_preparation_failure(status,source,checked);
    activation = memory;
    *activation = (RbcValueActivation){.previous=runtime->top,.code=code,.image=image,
        .function=function,.depth=stack->depth,
        .bytes=bytes,.edge_capacity=leaves,.publication_capacity=rows,.snapshot_capacity=snapshots,
        .owned_code=cache->owned_code,.literals=runtime->literals};
    size_t offset = sizeof(*activation);
#define RBC_VALUE_PART(field,n,t) do { offset=(offset+7u)&~(size_t)7u; \
    activation->field=(t *)((uint8_t *)memory+offset); offset+=(n)*sizeof(t); } while(0)
    if (layout.guarded_call) {
        RBC_VALUE_PART(guard, 1, RbcGuardedCall);
        *activation->guard = (RbcGuardedCall){0};
    }
    RBC_VALUE_PART(parameters,code->parameter_count,RbcValueOrigin);
    RBC_VALUE_PART(borrowed_parameters,code->parameter_count,const uint8_t *);
    RBC_VALUE_PART(parameter_storage,code->parameter_count,RbcParameterStorage);
    RBC_VALUE_PART(formal_owners,code->parameter_count,RbcFormalOwner);
    RBC_VALUE_PART(edges,leaves,XrtPlaceEdge);
    RBC_VALUE_PART(publications,rows,RbcValuePublication);
    uintptr_t snapshot_start = (uintptr_t)memory + offset;
    offset += (-snapshot_start) & (snapshot_alignment - 1);
    activation->snapshots = (uint8_t *)memory + offset;
    offset += snapshots;
    if (code->homes && !code->homes->owned_frame_needed && code->homes->frame.payload_size) {
        /* The one inline payload region starts on its own alignment, not the
         * eight-byte part alignment used by the metadata around it. The block
         * itself only promises the fundamental alignment, so the offset follows
         * the allocated address and the reserved padding covers that shift. */
        uintptr_t start = (uintptr_t)memory + offset;
        offset += (payload_alignment - start % payload_alignment) % payload_alignment;
        activation->payload = (uint8_t *)memory + offset;
        offset += code->homes->frame.payload_size;
        memset(activation->payload,0,code->homes->frame.payload_size);
    }
#undef RBC_VALUE_PART
    /* The four parameter parts are adjacent and all start empty. */
    if (code->parameter_count)
        memset(activation->parameters,0,(size_t)((uint8_t *)(activation->formal_owners + code->parameter_count) -
            (uint8_t *)activation->parameters));
    return rbc_values_enter_frame(module,stack,runtime,code,activation,function,source,checked);
}
/* Publishes a prepared activation and enters its aggregate bank and Frame. */
static XrRbcStatus rbc_values_enter_frame(const XrRbcModule *module, XrRbcStack *stack, XrRbcValueRuntime *runtime,
    const XrRbcValueCode *code, RbcValueActivation *activation, uint32_t function, uint32_t source,
    XrtManagedStatus *checked) {
    XrtManagedStatus status = XRT_MANAGED_OK;
    size_t bytes = activation->bytes;
    if (!checked) runtime->top = activation;
    const XrRbcFunction *physical=&module->functions[function];
    if ((physical->aggregate_size || physical->environment_size) && !xr_rbc_aggregate_reserve(stack,&stack->frames[stack->depth-1],physical)) {
        if (checked) {
            xrt_managed_metadata_free(runtime->billing,activation,bytes);
            return rbc_value_preparation_failure(XRT_MANAGED_OOM,source,checked);
        }
        return XR_RBC_OUT_OF_MEMORY;
    }
    if (code->homes && code->homes->owned_frame_needed) {
        if (checked) {
            XrtManagedRoot *root = NULL;
            status = xrt_native_managed_root_checked(&root);
            if (status == XRT_MANAGED_OK) runtime->root = root;
        } else if (!runtime->root) {
            runtime->root = xrt_native_managed_root(source);
            if (!runtime->root) return rbc_failure_pending;
        }
        if (status == XRT_MANAGED_OK)
            status = rbc_value_frame_enter(module,stack,runtime->root,code->homes,&activation->frame_locations);
        if (status != XRT_MANAGED_OK) {
            if (checked) xrt_managed_metadata_free(runtime->billing,activation,bytes);
            return rbc_value_preparation_failure(status,source,checked);
        }
        activation->frame = activation->frame_locations.frame;
        activation->payload = activation->frame_locations.payload;
        activation->inline_owner_reads = activation->owned_code && code->owner_plans && activation->payload;
    } else activation->inline_owner_reads = activation->owned_code && code->owner_plans;
    if (code->string_binding_setup && xrt_native_string_binding_prepare(source)) return rbc_failure_pending;
    if (checked) runtime->top = activation;
    return XR_RBC_OK;
}
static XrRbcStatus xr_rbc_values_begin(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t function, uint32_t source) {
    return rbc_values_prepare(module,stack,function,source,NULL);
}
static void xr_rbc_values_free(XrRbcStack *stack) {
    XrRbcValueRuntime *runtime = stack->values;
    if (!runtime) return;
    stack->values = NULL;
    XrtBillingOwner *billing = runtime->billing;
    while (runtime->top) {
        RbcValueActivation *activation = runtime->top;
        runtime->top = activation->previous;
        if (activation->awaited_owner) xrt_managed_drop(activation->awaited_owner);
        xrt_managed_metadata_free(billing,activation,activation->bytes);
    }
    for (uint32_t n = 0; runtime->functions && n < runtime->function_count; ++n)
        if (runtime->functions[n].spare)
            xrt_managed_metadata_free(billing,runtime->functions[n].spare,runtime->functions[n].layout.bytes);
    if (runtime->functions)
        xrt_managed_metadata_free(billing,runtime->functions,(size_t)runtime->function_count * sizeof(*runtime->functions));
    if (runtime->literals)
        xrt_managed_metadata_free(billing,runtime->literals,(size_t)runtime->literal_count * sizeof(*runtime->literals));
    rbc_value_environment_set_drop(runtime);
    xrt_managed_ops_drop(runtime->buffer_storage.ops);
    xrt_managed_ops_drop(runtime->buffer_pointer.ops);
    xrt_managed_ops_drop(runtime->readonly_pointer.ops);
    xrt_managed_metadata_free(billing,runtime,sizeof(*runtime));
    xrt_billing_owner_drop(billing);
}
/* A field borrowed from a sum: a non-Fn value with a source, held as the
 * address of the field's bytes in a bits register. */
static bool rbc_value_field_address(const RbcValueActivation *activation, uint32_t value) {
    const XrLirValueHome *home=rbc_value_home(activation->code,value);
    return home && home->borrow_source && home->type && home->type<=activation->image->type_count &&
        activation->image->types[home->type-1].kind!=XRT_VALUE_FUNCTION &&
        activation->code->locations[value].kind==XR_RBC_VALUE_REGISTER;
}
static RbcValueOrigin rbc_value_origin(RbcValueActivation *activation, uint32_t value) {
    while (activation) {
        const XrLirHomeBinding *binding=rbc_value_binding(activation->code,value);
        if (binding && binding->kind==XR_LIR_HOME_BINDING_CELL_BORROW) { value=binding->source; continue; }
        uint32_t parameter=binding && binding->kind==XR_LIR_HOME_BINDING_PARAMETER ? binding->parameter : 0;
        const XrLirValueHome *home=rbc_value_home(activation->code,value);
        /* A borrowed Fn reads through its source; a field borrowed from a sum
         * holds its own address and is read where it is. */
        if (home && home->borrow_source && !rbc_value_field_address(activation,value)) { value=home->borrow_source; continue; }
        if (!parameter && home && home->parameter &&
            (home->owner_count || activation->code->locations[value].kind==XR_RBC_VALUE_NOWHERE)) parameter=home->parameter;
        if (!parameter) return (RbcValueOrigin){activation,value};
        if (parameter>activation->code->parameter_count) return (RbcValueOrigin){0};
        if (activation->borrowed_parameters[parameter-1]) return (RbcValueOrigin){activation,value};
        RbcValueOrigin origin=activation->parameters[parameter-1];
        activation=origin.activation; value=origin.value;
    }
    return (RbcValueOrigin){0};
}
static XrRbcRegister *rbc_value_scalar_place(XrRbcStack *stack, const XrRbcFrame *frame,
    const XrRbcValueCode *code, uint32_t value) {
    if (!rbc_value_id(code,value)) return NULL;
    XrRbcValueLocation location = code->locations[value];
    return location.kind == XR_RBC_VALUE_REGISTER ? &stack->slots[frame->base + location.index] :
        location.kind == XR_RBC_VALUE_SPILL ? &stack->spills[frame->spill_base + location.index] : NULL;
}
static XrRbcRegister *rbc_value_register(XrRbcStack *stack, RbcValueActivation *activation, uint32_t value) {
    return activation ? rbc_value_scalar_place(stack,&stack->frames[activation->depth - 1],activation->code,value) : NULL;
}
static XrtManagedStatus rbc_value_place(RbcValueOrigin origin, size_t leaf, XrtPlace *out) {
    if (!origin.activation) return XRT_MANAGED_ARGUMENT;
    const XrLirValueHome *home=rbc_value_home(origin.activation->code,origin.value);
    const XrtValueImage *image=origin.activation->image;
    if (!home || !image || !home->type || home->type>image->type_count) return XRT_MANAGED_ARGUMENT;
    XrtValueKind kind=image->types[home->type-1].kind;
    XrtPlaceNull nulls = kind == XRT_VALUE_STRING || xrt_value_kind_is_array(kind) ||
        kind == XRT_VALUE_MAP_STRING_I64 || kind == XRT_VALUE_MAP_STRING_STRING || kind == XRT_VALUE_MAP_STRING_BOOL ||
        kind == XRT_VALUE_MAP_STRING_F64 ||
        kind == XRT_VALUE_MAP_STRING_JSON_SCALAR || kind == XRT_VALUE_MAP_STRING_RECORD ||
        kind == XRT_VALUE_SET_I64 || kind == XRT_VALUE_CLASS ?
        XRT_PLACE_NONNULL : XRT_PLACE_NULLABLE;
    if (home->parameter && home->parameter <= origin.activation->code->parameter_count &&
        origin.activation->task_arguments && !leaf &&
        origin.activation->task_arguments[home->parameter-1].owner) {
        *out=(XrtPlace){.external=&origin.activation->task_arguments[home->parameter-1].place,.nulls=nulls};
        return XRT_MANAGED_OK;
    }
    const XrRbcHomeLocation location = {origin.activation->code->homes,origin.activation->frame,origin.value};
    /* An owned activation entered its Frame from exactly this sealed layout,
     * so a local home's slot is its layout ordinal plus the leaf. The full
     * resolution below re-derives the same slot from the live Frame. */
    const XrtManagedFrameLocations *frame = &origin.activation->frame_locations;
    size_t first = home->first_owner;
    if (origin.activation->owned_code && frame->frame && frame->frame == origin.activation->frame &&
        !home->parameter && home->offset != SIZE_MAX &&
        leaf < home->owner_count && first < frame->slot_count && leaf < frame->slot_count - first) {
        *out = (XrtPlace){.frame = frame->frame, .slot = first + leaf, .nulls = nulls};
#if XR_DCHECK_IS_ON()
        XrtPlace resolved;
        XR_DCHECK(xr_rbc_value_home_place(location,leaf,nulls,&resolved) == XRT_MANAGED_OK &&
            resolved.frame == out->frame && resolved.slot == out->slot && !resolved.external,
            "an owned local home resolves to its sealed layout slot");
#endif
        return XRT_MANAGED_OK;
    }
    return xr_rbc_value_home_place(location,leaf,nulls,out);
}
/* The real Frame view already binds the sealed home to its payload. Reading
 * a committed local Header calls no provider and cannot run guest code. */
static XrtManagedStatus rbc_value_borrow_header(RbcValueOrigin origin, const XrLirValueHome *home,
    const XrtManagedHeader **output) {
    RbcValueActivation *activation = origin.activation;
    if (home && home->parameter && home->parameter <= activation->code->parameter_count &&
        activation->borrowed_parameters[home->parameter - 1] &&
        home->type && home->type <= activation->image->type_count &&
        activation->image->types[home->type - 1].kind == XRT_VALUE_ATOMIC_I64) {
        memcpy(output, activation->borrowed_parameters[home->parameter - 1], sizeof(*output));
        return *output ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    }
    if (home && activation->owned_code && activation->frame && !home->parameter &&
        home->owner_count == 1 && home->first_owner < activation->frame_locations.slot_count) {
        const XrtManagedFrameLocations *locations = &activation->frame_locations;
        const XrtManagedSlot *slot = &locations->slots[home->first_owner];
        XR_DCHECK(locations->frame == activation->frame && locations->payload == activation->payload &&
            slot->owner_offset == home->offset && slot->owner_offset != SIZE_MAX,
            "the owned Header borrow uses its real Frame payload");
        XrtManagedHeader *header = *(XrtManagedHeader **)(activation->payload + slot->owner_offset);
        if (!header) return XRT_MANAGED_ARGUMENT;
        *output = header;
        return XRT_MANAGED_OK;
    }
    XrtPlace place;
    XrtManagedStatus status = rbc_value_place(origin, 0, &place);
    if (status != XRT_MANAGED_OK) return status;
    place.nulls = XRT_PLACE_NONNULL;
    return xrt_place_borrow(place, output);
}
/* A borrowed literal read after its definition ran: the value runtime
 * remembered the execution's String for it then. */
static XrtManagedStatus rbc_value_literal_read(const RbcValueActivation *activation, uint32_t value,
    const XrtManagedHeader **out) {
    uint32_t literal = rbc_value_literal_index(activation->code, value);
    const XrtManagedHeader *string = literal && activation->literals ? activation->literals[literal - 1] : NULL;
    if (!string) return XRT_MANAGED_ARGUMENT;
    *out = string;
    return XRT_MANAGED_OK;
}
/* A borrowed literal's String: the execution's literal table keeps it, and
 * the value runtime remembers it by module literal index after first use. */
static XrtManagedStatus rbc_value_literal_find(const XrRbcModule *module, RbcValueActivation *activation,
    uint32_t value, uint32_t source, const XrtManagedHeader **out) {
    uint32_t literal = rbc_value_literal_index(activation->code, value);
    if (!literal || literal > module->literal_count || !activation->literals) return XRT_MANAGED_ARGUMENT;
    XrtManagedHeader **cached = &activation->literals[literal - 1];
    if (!*cached) {
        XrRbcLiteral bytes = module->literals[literal - 1];
        XrtManagedStatus status = xrt_native_literal_find(xrt_value_root_current(source), module->literals,
            (uint32_t)module->literal_count, literal, bytes.bytes, bytes.length, cached);
        if (status != XRT_MANAGED_OK) return status;
    }
    *out = *cached;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_string_borrow(RbcValueActivation *activation, uint32_t value,
    const XrtStringBacking **out) {
    RbcValueOrigin origin = rbc_value_origin(activation,value);
    const XrLirValueHome *home=origin.activation ? rbc_value_home(origin.activation->code,origin.value) : NULL;
    if (home && home->parameter && home->parameter<=origin.activation->code->parameter_count &&
        origin.activation->borrowed_parameters[home->parameter-1]) {
        const XrtStringBacking *borrowed=NULL;
        memcpy(&borrowed,origin.activation->borrowed_parameters[home->parameter-1],sizeof(borrowed));
        if (!borrowed) return XRT_MANAGED_ARGUMENT;
        *out=borrowed; return XRT_MANAGED_OK;
    }
    const XrtManagedHeader *header = NULL;
    XrtManagedStatus status = home && home->literal_borrow ?
        rbc_value_literal_read(origin.activation, origin.value, &header) :
        rbc_value_borrow_header(origin, home, &header);
    if (status == XRT_MANAGED_OK && !header) return XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) *out=(const XrtStringBacking *)header;
    return status;
}
static XrtManagedStatus rbc_value_map_borrow(const XrRbcModule *module,RbcValueActivation *activation,
    uint32_t value,const XrtMapBacking **output) {
    RbcValueOrigin origin=rbc_value_origin(activation,value);
    const XrLirValueHome *home=origin.activation ? rbc_value_home(origin.activation->code,origin.value) : NULL;
    if (home && home->parameter &&
        home->parameter<=origin.activation->code->parameter_count &&
        origin.activation->borrowed_parameters[home->parameter-1] &&
        xr_rbc_module_code_owner(module) &&
        rbc_value_map(module,origin.activation->code,origin.value,false)) {
        const XrtMapBacking *map=NULL;
        memcpy(&map,origin.activation->borrowed_parameters[home->parameter-1],sizeof(map));
        if (!map) return XRT_MANAGED_ARGUMENT;
        *output=map; return XRT_MANAGED_OK;
    }
    const XrtManagedHeader *header=NULL;
    XrtManagedStatus status=rbc_value_borrow_header(origin,home,&header);
    if (status==XRT_MANAGED_OK) *output=(const XrtMapBacking *)header;
    return status;
}
/* Call admission has already proved the typed actual. The caller stays
 * alive while its stable managed Frame or the invocation's Env is borrowed. */
static RbcMapParameter rbc_map_parameter_source(const XrRbcModule *module, RbcValueOrigin origin) {
    RbcValueActivation *owner = origin.activation;
    if (!owner || !owner->owned_code || !rbc_value_map(module, owner->code, origin.value, false))
        return (RbcMapParameter){0};
    uint32_t formal = rbc_map_formal(owner->code, origin.value);
    if (formal != UINT32_MAX)
        return owner->parameter_storage[formal].map; /* Normalized Env capture. */

    const XrtManagedFrameLocations *locations = &owner->frame_locations;
    uint32_t slot = rbc_local_borrow_slot(owner->code->homes, origin.value);
    if (!slot || !locations->frame || slot > locations->slot_count) return (RbcMapParameter){0};
    const XrtManagedSlot *actual = &locations->slots[slot - 1];
    if (actual->owner_offset == SIZE_MAX) return (RbcMapParameter){0};
    return (RbcMapParameter){.address=(const uint8_t *)locations->payload + actual->owner_offset};
}

static XrtManagedStatus rbc_value_set_borrow(const XrRbcModule *module,RbcValueActivation *activation,
    uint32_t value,const XrtSetBacking **output) {
    RbcValueOrigin origin=rbc_value_origin(activation,value);
    const XrLirValueHome *home=origin.activation ? rbc_value_home(origin.activation->code,origin.value) : NULL;
    if (!origin.activation || !rbc_value_set(module,origin.activation->code,origin.value,false)) return XRT_MANAGED_ARGUMENT;
    if (home->parameter && home->parameter<=origin.activation->code->parameter_count &&
        origin.activation->borrowed_parameters[home->parameter-1]) {
        const XrtSetBacking *set=NULL;
        memcpy(&set,origin.activation->borrowed_parameters[home->parameter-1],sizeof(set));
        if (!set) return XRT_MANAGED_ARGUMENT;
        *output=set; return XRT_MANAGED_OK;
    }
    const XrtManagedHeader *header=NULL;
    XrtManagedStatus status=rbc_value_borrow_header(origin,home,&header);
    if (status==XRT_MANAGED_OK) *output=(const XrtSetBacking *)header;
    return status;
}
static XrtManagedStatus rbc_value_payload(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueOrigin origin, RbcValuePayload *output) {
    if (!origin.activation) return XRT_MANAGED_ARGUMENT;
    RbcValueActivation *activation=origin.activation;
    const XrLirValueHome *home=rbc_value_home(activation->code,origin.value);
    if (!home || !home->type) {
        XrRbcRegister *scalar=rbc_value_register(stack,activation,origin.value);
        static const XrLirHomeBytes span={0,8};
        if (!scalar) return XRT_MANAGED_ARGUMENT;
        *output=(RbcValuePayload){.address=(uint8_t *)&scalar->bits,.spans=&span,.span_count=1,.size=8};
        return XRT_MANAGED_OK;
    }
    *output=(RbcValuePayload){.size=home->size,.spans=home->byte_count ? activation->code->homes->bytes+home->first_bytes : NULL,
        .span_count=home->byte_count};
    if (home->parameter && home->parameter<=activation->code->parameter_count &&
        activation->borrowed_parameters[home->parameter-1]) {
        output->address=(uint8_t *)activation->borrowed_parameters[home->parameter-1];
        return XRT_MANAGED_OK;
    }
    if (home->borrow_source && rbc_value_field_address(activation,origin.value)) {
        XrRbcRegister *field=rbc_value_register(stack,activation,origin.value);
        if (!field || !field->bits) return XRT_MANAGED_ARGUMENT;
        output->address=(uint8_t *)(uintptr_t)field->bits;
        return XRT_MANAGED_OK;
    }
    if (home->owner_count || activation->code->locations[origin.value].kind==XR_RBC_VALUE_NOWHERE) {
        if (!activation->payload || home->offset==SIZE_MAX) return XRT_MANAGED_ARGUMENT;
        output->address=activation->payload+home->offset;
    } else {
        XrRbcValueLocation location=activation->code->locations[origin.value];
        if (location.kind != XR_RBC_VALUE_AGGREGATE) return XRT_MANAGED_ARGUMENT;
        const XrRbcFunction *function=&module->functions[activation->function];
        XrRbcAggregateValue value=function->aggregate_values[location.index];
        output->packed=module->aggregate_types[value.type];
        output->lanes=output->packed.kind==XR_POD_FIXED_INT && output->packed.count<=XR_RBC_AGGREGATE_INLINE_SCALARS;
        output->address=xr_rbc_aggregate_value(stack,&stack->frames[activation->depth-1],value);
    }
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_cell_borrow(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,uint32_t value,XrtManagedHeader **output) {
    RbcValuePayload payload;
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,value),&payload);
    if (status!=XRT_MANAGED_OK) return status;
    if (payload.size!=sizeof(*output) || payload.lanes) return XRT_MANAGED_ARGUMENT;
    memcpy(output,payload.address,sizeof(*output));
    return *output ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
}

static XrtManagedStatus rbc_process_owner(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t operand, bool optional, const XrtManagedHeader **output) {
    RbcValuePayload value;
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, operand), &value);
    if (status != XRT_MANAGED_OK) return status;
    if (!optional) {
        if (value.size != sizeof(*output) || value.lanes) return XRT_MANAGED_ARGUMENT;
        memcpy(output, value.address, sizeof(*output));
        return *output ? XRT_MANAGED_OK : XRT_MANAGED_ARGUMENT;
    }
    if (value.size != sizeof(XrtHostNullableOwner) || value.lanes) return XRT_MANAGED_ARGUMENT;
    XrtHostNullableOwner nullable;
    memcpy(&nullable, value.address, sizeof(nullable));
    if (nullable.present > 1 || (nullable.owner != NULL) != (nullable.present != 0))
        return XRT_MANAGED_ARGUMENT;
    *output = nullable.owner;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_process_spawn(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    const uint32_t *operands = activation->code->arguments + access.first;
    XrtNativeProcessArguments input = {0};
    const XrtManagedHeader **owners[] = {&input.program, &input.arguments, &input.cwd,
        &input.environment_keys, &input.environment_values};
    for (uint32_t p = 0; p < sizeof(owners) / sizeof(*owners); ++p) {
        XrtManagedStatus status = rbc_process_owner(module, stack, activation, operands[p], p >= 2, owners[p]);
        if (status != XRT_MANAGED_OK) return status;
    }
    const XrRbcFunction *function = &module->functions[activation->function];
    XrRbcFrame *frame = &stack->frames[activation->depth - 1];
    XrPodLayout scalar;
    XR_CHECK(xr_pod_scalar_layout(XR_POD_I64, &scalar), "i64 has a fixed physical layout");
    for (uint32_t p = 0; p < 3; ++p) {
        XrRbcValueLocation location = activation->code->locations[operands[p + 5]];
        const uint8_t *token = xr_rbc_aggregate_value(stack, frame, function->aggregate_values[location.index]);
        if (token[0] > 1) return XRT_MANAGED_ARGUMENT;
        input.redirected[p] = token[0] != 0;
        if (input.redirected[p]) memcpy(&input.tokens[p], token + scalar.alignment, sizeof(input.tokens[p]));
    }
    const XrRbcRegister *detached = rbc_value_register(stack, activation, operands[8]);
    XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
    if (!detached || !output || detached->bits > 1) return XRT_MANAGED_ARGUMENT;
    input.detached = detached->bits != 0;
    output->bits = (uint64_t)xrt_native_process_spawn(&input, source);
    return XRT_MANAGED_OK;
}
#include "xrbc_value_slice_boundary.inc.c"
static void rbc_value_publication(void *context) {
    RbcValueActivation *activation=context;
    for (size_t p=0;p<activation->publication_count;++p) {
        RbcValuePayload *clear=&activation->publications[p].clear;
        for (size_t b=0;b<clear->span_count;++b)
            memset(clear->address+clear->spans[b].offset,0,clear->spans[b].size);
    }
    for (size_t p=0;p<activation->publication_count;++p) {
        RbcValuePublication *row=&activation->publications[p];
        if (row->destination.lanes) xr_rbc_aggregate_unpack(row->destination.packed,row->snapshot,row->destination.address);
        else for (size_t b=0;b<row->destination.span_count;++b) {
            XrLirHomeBytes span=row->destination.spans[b];
            memcpy(row->destination.address+span.offset,row->snapshot+span.offset,span.size);
        }
    }
}
static XrtManagedStatus rbc_value_snapshot(RbcValueActivation *scratch, RbcValuePayload destination,
    RbcValuePayload source, bool clear, size_t *bytes) {
    if (scratch->publication_count>=scratch->publication_capacity || destination.size!=source.size ||
        *bytes>scratch->snapshot_capacity || source.size>scratch->snapshot_capacity-*bytes) return XRT_MANAGED_ARGUMENT;
    uint8_t *snapshot=scratch->snapshots+*bytes;
    if (source.lanes) xr_rbc_aggregate_pack(source.packed,source.address,snapshot);
    else if (source.size) memcpy(snapshot,source.address,source.size);
    scratch->publications[scratch->publication_count++]=(RbcValuePublication){destination,
        clear ? source : (RbcValuePayload){0},snapshot};
    *bytes+=source.size;
    return XRT_MANAGED_OK;
}
typedef struct RbcValueEdgeBuilder {
    const XrRbcModule *module;
    XrRbcStack *stack;
    RbcValueActivation *activation;
    size_t owners,bytes;
    /* Logical scratch bounds include owner-only pairs; actual publications
     * contain only rows that still need their non-owner bytes transported. */
    size_t rows;
} RbcValueEdgeBuilder;
static XrtManagedStatus rbc_value_edge_pair(RbcValueEdgeBuilder *builder, uint32_t source, uint32_t target,
    XrLirOwnershipTransferMode transfer,const XrLirHomeTransfer *loan) {
    RbcValueActivation *activation=builder->activation;
    const XrRbcValueCode *code=activation->code;
    RbcValueOrigin from=rbc_value_origin(activation,source),to={activation,target};
    const XrLirValueHome *home=rbc_value_home(code,target);
    const XrLirValueHome *source_home=rbc_value_home(code,source);
    if (transfer!=XR_LIR_OWNERSHIP_TRANSFER_NONE && transfer!=XR_LIR_OWNERSHIP_TRANSFER_BORROW && transfer!=XR_LIR_OWNERSHIP_TRANSFER_COPY &&
        transfer!=XR_LIR_OWNERSHIP_TRANSFER_MOVE) return XRT_MANAGED_ARGUMENT;
    if (loan && loan->target_workspace) {
        const XrLirHomeWorkspace *source_workspace=rbc_value_slice_workspace(code,loan->source_workspace);
        const XrLirHomeWorkspace *target_workspace=rbc_value_slice_workspace(code,loan->target_workspace);
        const XrLirHomeWorkspace *stage=loan->source_storage==XR_LIR_SLICE_STORAGE_BORROWED_FORMAL ?
            rbc_value_slice_stage(code,*loan) : NULL;
        if ((!source_workspace && !stage) || !target_workspace || loan->hold_transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_COPY ||
            builder->owners>=activation->edge_capacity || (!stage && from.activation!=activation)) return XRT_MANAGED_ARGUMENT;
        activation->edges[builder->owners++]=(XrtPlaceEdge){
            .destination={.frame=activation->frame,.slot=target_workspace->first_owner,.nulls=XRT_PLACE_NULLABLE},
            .source={.frame=activation->frame,.slot=stage ? stage->first_owner : source_workspace->first_owner,.nulls=XRT_PLACE_NONNULL},
            .transfer=stage ? XRT_PLACE_TRANSFER_MOVE : XRT_PLACE_TRANSFER_COPY};
    }
    if (home && home->owner_count) {
        const XrLirHomeWorkspace *stage=loan && loan->borrowed_owner_workspace!=SIZE_MAX ?
            rbc_value_borrow_stage(code,*loan) : NULL;
        if (!source_home || (source_home->parameter && !stage) || builder->owners>activation->edge_capacity ||
            home->owner_count>activation->edge_capacity-builder->owners) return XRT_MANAGED_ARGUMENT;
        for (size_t leaf=0;leaf<home->owner_count;++leaf) {
            XrtPlaceEdge *edge=&activation->edges[builder->owners++];
            if (transfer!=XR_LIR_OWNERSHIP_TRANSFER_COPY && transfer!=XR_LIR_OWNERSHIP_TRANSFER_MOVE)
                return XRT_MANAGED_ARGUMENT;
            edge->transfer=!stage && transfer==XR_LIR_OWNERSHIP_TRANSFER_COPY ? XRT_PLACE_TRANSFER_COPY : XRT_PLACE_TRANSFER_MOVE;
            XrtManagedStatus status=rbc_value_place(to,leaf,&edge->destination);
            if (status==XRT_MANAGED_OK) {
                if (stage) edge->source=(XrtPlace){.frame=activation->frame,.slot=stage->first_owner,.nulls=XRT_PLACE_NONNULL};
                else status=rbc_value_place(from,leaf,&edge->source);
            }
            if (status!=XRT_MANAGED_OK) return status;
        }
    }
    if (home && source_home && from.activation==activation && from.value==source && activation->payload &&
        home->owner_count==1 && source_home->owner_count==1 && home->type==source_home->type &&
        home->size==sizeof(XrtManagedHeader *) && source_home->size==home->size &&
        !home->byte_count && !source_home->byte_count && !home->parameter && !source_home->parameter &&
        home->transport==XR_LIR_CALLABLE_TRANSPORT_NONE && source_home->transport==XR_LIR_CALLABLE_TRANSPORT_NONE &&
        !home->borrow_source && !source_home->borrow_source && !home->view_workspace && !source_home->view_workspace &&
        loan && loan->borrowed_owner_workspace==SIZE_MAX && !loan->source_workspace && !loan->target_workspace &&
        loan->hold_transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_NONE && loan->source_storage==XR_LIR_SLICE_STORAGE_NONE) {
        /* The owner transaction transports the complete representation. Keep
         * logical scratch bounds without materializing an empty byte publication. */
        if (builder->rows>=activation->publication_capacity || builder->bytes>activation->snapshot_capacity ||
            home->size>activation->snapshot_capacity-builder->bytes) return XRT_MANAGED_ARGUMENT;
        ++builder->rows; builder->bytes+=home->size;
        return XRT_MANAGED_OK;
    }
    RbcValuePayload destination,source_payload;
    XrtManagedStatus status=rbc_value_payload(builder->module,builder->stack,to,&destination);
    if (status==XRT_MANAGED_OK) status=rbc_value_payload(builder->module,builder->stack,from,&source_payload);
    if (status==XRT_MANAGED_OK && builder->rows>=activation->publication_capacity) return XRT_MANAGED_ARGUMENT;
    if (status==XRT_MANAGED_OK) status=rbc_value_snapshot(activation,destination,source_payload,
        home && home->owner_count && transfer==XR_LIR_OWNERSHIP_TRANSFER_MOVE,&builder->bytes);
    if (status==XRT_MANAGED_OK) ++builder->rows;
    return status;
}
static void rbc_value_edge_unstage(RbcValueActivation *activation,const XrLirHomeEdge *edge,size_t prepared) {
    while (prepared) {
        XrLirHomeTransfer transfer=activation->code->homes->transfers[edge->first+--prepared];
        if (transfer.borrowed_owner_workspace==SIZE_MAX) continue;
        const XrLirHomeWorkspace *stage=rbc_value_borrow_stage(activation->code,transfer);
        XR_CHECK(stage && xrt_managed_slot_drop(activation->frame,stage->first_owner)==XRT_MANAGED_OK,
            "an edge retires only borrowed owners it staged in real homes");
    }
}
static XrtManagedStatus rbc_value_edge_stage(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,const XrLirHomeEdge *edge,size_t *prepared) {
    for (size_t p=0;p<edge->count;++p) {
        XrLirHomeTransfer transfer=activation->code->homes->transfers[edge->first+p];
        if (transfer.borrowed_owner_workspace!=SIZE_MAX) {
            const XrLirHomeWorkspace *stage=rbc_value_borrow_stage(activation->code,transfer);
            if (!stage) return XRT_MANAGED_ARGUMENT;
            XrtManagedHeader *previous=NULL;
            XrtManagedStatus status=xrt_managed_slot_borrow(activation->frame,stage->first_owner,&previous);
            if (status!=XRT_MANAGED_OK || previous) return status!=XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT;
            XrtManagedHeader *cell=NULL;
            status=rbc_value_borrow_stage_owner(module,stack,activation,transfer,&cell);
            if (status!=XRT_MANAGED_OK) return status;
            if (!xrt_managed_retain(cell)) return XRT_MANAGED_REFCOUNT;
            status=xrt_managed_slot_replace(activation->frame,stage->first_owner,&cell);
            xrt_managed_drop(cell);
            if (status!=XRT_MANAGED_OK) return status;
        }
        *prepared=p+1;
    }
    return XRT_MANAGED_OK;
}

/* This edge moves one complete Header and otherwise transports raw scalar
 * bits. Snapshot all changed destinations before publishing any of them. */
static XR_NOINLINE bool rbc_value_snapshot_edge_scalars(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t owner_target, size_t *count) {
    size_t scalars = access.count - 1;
    if (scalars > activation->publication_capacity ||
        scalars > activation->snapshot_capacity / sizeof(uint64_t)) return false;
    const uint32_t *pairs = rbc_value_arguments(activation->code, access);
    for (uint32_t p = 0; p < access.count; ++p, pairs += 2) {
        if (pairs[1] == owner_target) continue;
        RbcValueOrigin origin = rbc_value_origin(activation, pairs[0]);
        XrRbcRegister *from = rbc_value_register(stack, origin.activation, origin.value);
        XrRbcRegister *to = rbc_value_register(stack, activation, pairs[1]);
        if (!from || !to) return false;
        if (from == to) continue;
        activation->publications[*count].destination.address = (uint8_t *)&to->bits;
        memcpy(activation->snapshots + *count * sizeof(uint64_t), &from->bits, sizeof(uint64_t));
        ++*count;
    }
    return true;
}

static bool rbc_value_edge_move_header(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, const XrLirHomeEdge *edge) {
    if (!access.count || !activation->frame) return false;
    const XrRbcValueCode *code = activation->code;
    const XrLirValueHomes *homes = code->homes;
    XrLirHomeTransfer transfer = homes->transfers[edge->first];
    const XrLirValueHome *from = &homes->values[transfer.source], *to = &homes->values[transfer.target];
    XrRbcRegister *scalar = NULL;
    const uint32_t *pair = NULL;
    uint64_t bits = 0;
    if (access.count == 2) {
        pair = rbc_value_arguments(code, access);
        if (pair[1] == transfer.target) pair += 2;
        RbcValueOrigin origin = rbc_value_origin(activation, pair[0]);
        if (origin.activation != activation || origin.value != pair[0]) return false;
        XrRbcRegister *input = rbc_value_register(stack, activation, pair[0]);
        scalar = rbc_value_register(stack, activation, pair[1]);
        if (!input || !scalar) return false;
        memcpy(&bits, input, sizeof(bits));
    }
    XR_DCHECK(activation->frame_locations.frame == activation->frame &&
        activation->frame_locations.payload == activation->payload &&
        activation->frame_locations.slot_count == homes->frame.slot_count &&
        activation->frame_locations.slots[from->first_owner].owner_offset == from->offset &&
        activation->frame_locations.slots[to->first_owner].owner_offset == to->offset,
        "the admitted move uses the actual Frame fields of its common plan");
    XrtManagedHeader **source = (XrtManagedHeader **)(activation->payload + from->offset);
    XrtManagedHeader **destination = (XrtManagedHeader **)(activation->payload + to->offset);
    /* One executor owns this Frame. Nothing observes it, fails or calls back
     * between this check and the move. The general transaction handles an
     * occupied destination. */
    if (!*source || *destination) return false;
    size_t moves = 0;
    if (access.count > 2 && !rbc_value_snapshot_edge_scalars(stack, activation, access, transfer.target, &moves))
        return false;
    *destination = *source;
    *source = NULL;
    if (scalar) scalar->bits = bits;
    for (size_t n = 0; n < moves; ++n)
        memcpy(activation->publications[n].destination.address,
            activation->snapshots + n * sizeof(uint64_t), sizeof(uint64_t));
    return true;
}
/* The value-home row of an owned value whose owners its sum tag selects, or
 * of its temporary; NULL for every other value. */
static const XrtManagedValueHome *rbc_value_row(const XrRbcValueCode *code, uint32_t value, bool temporary) {
    const XrLirValueHome *home=rbc_value_home(code,value);
    uint32_t row=home ? (temporary ? home->temporary_value_home : home->value_home) : 0;
    return row ? &code->homes->frame.value_homes[row-1] : NULL;
}
/* Stage one edge transfer of such a value in its target's temporary row: a
 * move empties the source, a copy from a borrowed formal retains every owner.
 * Every transfer stages before any publishes, so swaps stay correct, and a
 * value a failure leaves staged sits in a row that leave and drain retire. */
static XrtManagedStatus rbc_value_dynamic_stage(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrLirHomeTransfer transfer) {
    const XrtManagedValueHome *temporary=rbc_value_row(activation->code,transfer.target,true);
    if (!temporary || !activation->payload) return XRT_MANAGED_ARGUMENT;
    RbcValuePayload source;
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,transfer.source),&source);
    if (status!=XRT_MANAGED_OK) return status;
    if (source.size!=temporary->size) return XRT_MANAGED_ARGUMENT;
    const XrtValuePlan *plan=NULL;
    status=rbc_value_image_plan(module,stack,rbc_value_home(activation->code,transfer.target)->type,&plan);
    if (status!=XRT_MANAGED_OK) return status;
    uint8_t *staged=activation->payload+temporary->offset;
    return transfer.transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_MOVE ?
        xrt_value_move_empty(plan,source.address,staged) : xrt_value_copy_empty(plan,source.address,staged);
}
static void rbc_value_dynamic_publish(const XrRbcModule *module, XrRbcStack *stack, RbcValueActivation *activation,
    const XrLirHomeEdge *edge) {
    for (size_t p=0;p<edge->count;++p) {
        XrLirHomeTransfer transfer=activation->code->homes->transfers[edge->first+p];
        const XrtManagedValueHome *row=rbc_value_row(activation->code,transfer.target,false);
        if (!row) continue;
        const XrtManagedValueHome *temporary=rbc_value_row(activation->code,transfer.target,true);
        const XrtValuePlan *plan=NULL;
        XR_CHECK(rbc_value_image_plan(module,stack,rbc_value_home(activation->code,transfer.target)->type,&plan)==
            XRT_MANAGED_OK, "a staged value's type has the plan it staged with");
        XR_CHECK(temporary && xrt_value_move_empty(plan,activation->payload+temporary->offset,
            activation->payload+row->offset)==XRT_MANAGED_OK, "a staged value publishes into its empty row");
    }
}
static XrtManagedStatus rbc_value_edge(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    const XrRbcValueCode *code=activation->code;
    RbcValueEdgeBuilder builder={.module=module,.stack=stack,.activation=activation};
    activation->publication_count=0;
    const XrLirHomeEdge *selected=NULL; size_t prepared=0;
    bool staged=false;
    XrtManagedStatus status=XRT_MANAGED_OK;
    if (access.index!=UINT32_MAX) {
        selected=&code->homes->edges[access.index];
        if (activation->owned_code && selected->direct_header_move &&
            rbc_value_edge_move_header(stack, activation, access, selected)) return XRT_MANAGED_OK;
        status=rbc_value_edge_stage(module,stack,activation,selected,&prepared);
        for (size_t p=0;status==XRT_MANAGED_OK && p<selected->count;++p) {
            XrLirHomeTransfer transfer=code->homes->transfers[selected->first+p];
            if (rbc_value_row(code,transfer.target,false)) {
                staged=true;
                status=rbc_value_dynamic_stage(module,stack,activation,transfer);
            } else status=rbc_value_edge_pair(&builder,transfer.source,transfer.target,transfer.transfer_mode,&transfer);
        }
    }
    for (uint32_t p=0;status==XRT_MANAGED_OK && p<access.count;++p) {
        uint32_t source=code->arguments[access.first+(size_t)p*2],target=code->arguments[access.first+(size_t)p*2+1];
        const XrLirValueHome *home=rbc_value_home(code,target);
        if (home && home->type) continue;
        status=rbc_value_edge_pair(&builder,source,target,XR_LIR_OWNERSHIP_TRANSFER_BORROW,NULL);
    }
    const XrtPlacePublication publication={rbc_value_publication,activation};
    if (status==XRT_MANAGED_OK) status=xrt_place_edge_transfer(activation->edges,builder.owners,&publication);
    if (status==XRT_MANAGED_OK && staged) rbc_value_dynamic_publish(module,stack,activation,selected);
    if (selected) rbc_value_edge_unstage(activation,selected,prepared);
    return status;
}

static XrtManagedStatus rbc_value_dynamic_replace(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueOrigin destination, void *address, const void *source, bool copy) {
    RbcValueActivation *activation = destination.activation;
    const XrLirValueHome *home = rbc_value_home(activation->code, destination.value);
    const XrtValuePlan *plan = NULL;
    XrtManagedStatus status = rbc_value_image_plan(module, stack, home->type, &plan);
    if (status != XRT_MANAGED_OK) return status;
    if (!source) {
        xrt_value_drop(plan, address);
        return XRT_MANAGED_OK;
    }
    const XrtManagedValueHome *temporary = rbc_value_row(activation->code, destination.value, true);
    if (!temporary || !activation->payload) return XRT_MANAGED_ARGUMENT;
    void *staged = activation->payload + temporary->offset;
    status = copy ? xrt_value_copy_empty(plan, source, staged) :
        xrt_value_move_empty(plan, (void *)source, staged);
    if (status != XRT_MANAGED_OK) return status;
    xrt_value_drop(plan, address);
    return xrt_value_move_empty(plan, staged, address);
}

static XrtManagedStatus rbc_value_inline_replace(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueOrigin destination,const void *borrowed_source) {
    if (!destination.activation) return XRT_MANAGED_ARGUMENT;
    RbcValueActivation *activation=destination.activation;
    const XrLirValueHome *home=rbc_value_home(activation->code,destination.value);
    if (!home || !home->type || home->parameter || home->type>activation->image->type_count) return XRT_MANAGED_ARGUMENT;
    const XrtValueImageType *type=&activation->image->types[home->type-1];
    RbcValuePayload payload;
    XrtManagedStatus status=rbc_value_payload(module,stack,destination,&payload);
    if (status!=XRT_MANAGED_OK) return status;
    if (payload.lanes) {
        /* A record field holds packed bytes, but a small fixed array's spill
         * home holds each element in a separate register-width slot. */
        if (borrowed_source) xr_rbc_aggregate_unpack(payload.packed,borrowed_source,payload.address);
        else memset(payload.address,0,(size_t)payload.packed.count*sizeof(uint64_t));
        return XRT_MANAGED_OK;
    }
    if (home->value_home)
        return rbc_value_dynamic_replace(module, stack, destination, payload.address, borrowed_source, true);
    XrtInlineValueSpec spec={type->size,type->alignment,home->owner_count ? activation->image->owned_offsets+type->first_owned : NULL,home->owner_count};
    XrtInlineValueHome storage={.value=payload.address};
    if (home->owner_count) {
        if (!activation->payload) return XRT_MANAGED_ARGUMENT;
        storage.frame=activation->frame; storage.first_owner=home->first_owner;
    }
    return xrt_inline_value_replace(&storage,&spec,borrowed_source);
}
static XrtManagedStatus rbc_value_replace(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *scratch, RbcValueOrigin destination, RbcValueOrigin source, bool copy) {
    const XrLirValueHome *home=rbc_value_home(destination.activation->code,destination.value);
    const XrLirValueHome *from=rbc_value_home(source.activation->code,source.value);
    if (!home || !from || home->type!=from->type || home->owner_count>scratch->edge_capacity) return XRT_MANAGED_ARGUMENT;
    scratch->publication_count=0;
    RbcValuePayload output,input; size_t bytes=0;
    XrtManagedStatus status=rbc_value_payload(module,stack,destination,&output);
    if (status==XRT_MANAGED_OK) status=rbc_value_payload(module,stack,source,&input);
    if (status==XRT_MANAGED_OK) status=rbc_value_snapshot(scratch,output,input,!copy,&bytes);
    if (status!=XRT_MANAGED_OK) return status;
    const XrtPlacePublication publication={rbc_value_publication,scratch};
    if (copy && rbc_value_inline(module,destination.activation->code,destination.value,true))
        return rbc_value_inline_replace(module,stack,destination,input.address);
    if (home->value_home)
        return rbc_value_dynamic_replace(module, stack, destination, output.address, input.address, copy);
    /* Captured headers are borrowed directly from the environment. They have
     * no frame slot to copy from, so retain through the destination home. */
    if (copy && from->parameter &&
        from->parameter<=source.activation->code->parameter_count &&
        source.activation->borrowed_parameters[from->parameter-1] &&
        xr_rbc_module_code_owner(module) &&
        ((rbc_value_map(module,source.activation->code,source.value,false) &&
          rbc_value_map(module,destination.activation->code,destination.value,true)) ||
         (rbc_value_string(module,source.activation->code,source.value,false) &&
          rbc_value_string(module,destination.activation->code,destination.value,true))))
        return rbc_value_inline_replace(module,stack,destination,input.address);
    if (copy) {
        if (home->owner_count!=1) return XRT_MANAGED_ARGUMENT;
        XrtPlace to,from_place;
        status=rbc_value_place(destination,0,&to);
        if (status==XRT_MANAGED_OK) status=rbc_value_place(source,0,&from_place);
        return status==XRT_MANAGED_OK ? xrt_place_copy_replace(to,from_place,&publication) : status;
    }
    for (size_t leaf=0;leaf<home->owner_count;++leaf) {
        XrtPlaceEdge *edge=&scratch->edges[leaf];
        edge->transfer=XRT_PLACE_TRANSFER_MOVE;
        status=rbc_value_place(destination,leaf,&edge->destination);
        if (status==XRT_MANAGED_OK) status=rbc_value_place(source,leaf,&edge->source);
        if (status!=XRT_MANAGED_OK) return status;
    }
    return xrt_place_edge_transfer(scratch->edges,home->owner_count,&publication);
}
/* The execution keeps one String per module literal: a borrowed literal
 * remembers it, and an owned literal's home takes one more reference. */
static XrtManagedStatus rbc_value_literal_factory(const XrRbcModule *module, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source, const XrLirValueHome *home) {
    if (access.index>=module->literal_count) return XRT_MANAGED_ARGUMENT;
    if (home->literal_borrow) {
        const XrtManagedHeader *string=NULL;
        return rbc_value_literal_find(module,activation,access.result,source,&string);
    }
    XrRbcLiteral literal=module->literals[access.index];
    XrtManagedHeader *kept=NULL;
    XrtManagedStatus status=xrt_native_literal_acquire(xrt_value_root_current(source),module->literals,
        (uint32_t)module->literal_count,access.index+1,literal.bytes,literal.length,&kept);
    return rbc_value_store_owner(activation,home->first_owner,status,kept);
}
static XrtManagedStatus rbc_value_factory(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    if (access.operation==XR_RBC_VALUE_STRING_LITERAL)
        return rbc_value_literal_factory(module,activation,access,source,home);
    const XrtBackingTypes *types=NULL;
    XrtManagedStatus status=xrt_native_values_backings(xrt_value_root_current(source),&types);
    if (status!=XRT_MANAGED_OK) return status;
    const XrtStringBacking *left=NULL,*right=NULL;
    XrtManagedHeader *made=NULL;
    if (access.operation==XR_RBC_VALUE_STRING_CONCAT) {
        status=rbc_value_string_borrow(activation,access.source,&left);
        if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&right);
        if (status==XRT_MANAGED_OK) status=xrt_string_backing_concat_create(types,left,right,0,&made);
    } else {
        XrRbcRegister *input=rbc_value_register(stack,activation,access.source);
        if (!input) return XRT_MANAGED_ARGUMENT;
        if (access.operation==XR_RBC_VALUE_STRING_I64) {
            int64_t integer; memcpy(&integer,&input->bits,sizeof(integer));
            status=xrt_string_backing_i64_create(types,integer,&made);
        } else if (access.operation == XR_RBC_VALUE_STRING_RUNE) {
            if (input->bits > UINT32_MAX) return XRT_MANAGED_ARGUMENT;
            status = xrt_string_backing_rune_create(types, (uint32_t)input->bits, &made);
        } else status=xrt_string_backing_f64_create(types,input->bits,&made);
    }
    return rbc_value_store_owner(activation,home->first_owner,status,made);
}
/* A PRINT line with a String operand: Strings lend their bytes from their
 * homes, scalars are formatted from their registers or spill slots. */
static XrtManagedStatus rbc_value_print(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source) {
    const uint32_t *line = activation->code->arguments + access.first;
    RbcPrintLine print;
    if (!rbc_print_open(&print, access.count)) return XRT_MANAGED_OOM;
    XrtManagedStatus status = XRT_MANAGED_OK;
    for (uint32_t p = 0; status == XRT_MANAGED_OK && p < access.count; ++p) {
        uint32_t kind = line[access.count + p];
        if (kind == XR_RBC_PRINT_STRING) {
            const XrtStringBacking *string = NULL;
            status = rbc_value_string_borrow(activation, line[p], &string);
            if (status == XRT_MANAGED_OK) print.pieces[p] = (XrtPrintPiece){string->bytes, string->length};
        } else {
            const XrRbcRegister *input = rbc_value_register(stack, activation, line[p]);
            if (!input) status = XRT_MANAGED_ARGUMENT;
            else print.pieces[p] = rbc_print_scalar(print.text[p], kind, input->bits, source);
        }
    }
    /* A line that failed to print leaves its failure pending, which the
     * caller reads. */
    if (status == XRT_MANAGED_OK) (void)rbc_print_close(&print, access.count, source);
    else if (print.pieces != print.inline_pieces) xr_free(print.pieces);
    return status;
}
static XrtManagedStatus rbc_value_string_append(RbcValueActivation *activation,
    XrRbcValueAccess access,uint32_t source) {
    const XrtStringBacking *suffix=NULL;
    XrtManagedStatus status=rbc_value_string_borrow(activation,access.other,&suffix);
    if (status!=XRT_MANAGED_OK) return status;
    const XrLirValueHome *from=rbc_value_home(activation->code,access.source),
        *to=rbc_value_home(activation->code,access.result);
    XrtManagedHeader **left=xrt_managed_frame_local_owner(&activation->frame_locations,from->first_owner),
        **result=xrt_managed_frame_local_owner(&activation->frame_locations,to->first_owner);
    if (!left || !result || left == result || !*left) return XRT_MANAGED_ARGUMENT;
    XrtExec *exec=xrt_exec_current();
    XrtManagedHeader *made=xrt_native_string_append_owned(exec,left,suffix,source);
    xrt_managed_home_finish_move(result,left,made);
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_function_state(const XrRbcModule *,XrRbcStack *,RbcValueActivation *,XrRbcValueAccess);
static XrtManagedStatus rbc_value_state(const XrRbcModule *module,XrRbcStack *stack,RbcValueActivation *activation,
    XrRbcValueAccess access) {
    XrRbcRegister *operand=rbc_value_register(stack,activation,access.source);
    if (!operand) return XRT_MANAGED_ARGUMENT;
    if (access.operation==XR_RBC_VALUE_STATE_GROUP_INITIALIZE) {
        RbcValuePayload payload;
        XrtManagedStatus status = rbc_value_payload(module,stack,rbc_value_origin(activation,access.other),&payload);
        if (status != XRT_MANAGED_OK) return status;
        const XrLirValueHome *home = rbc_value_home(activation->code,access.other);
        const XrtValueImageType *type = &activation->image->types[home->type - 1];
        if (type->owned_count)
            return xrt_module_initialize_channel_pair(operand->state, access.index, payload.address, payload.size);
        return xrt_module_initialize_scalar_group(operand->state,access.index,(uint32_t)type->field_count,
            payload.address,payload.size);
    }
    if (access.operation==XR_RBC_VALUE_STATE_READ || access.operation==XR_RBC_VALUE_STATE_WRITE) {
        uint32_t value=access.operation==XR_RBC_VALUE_STATE_READ ? access.result : access.other;
        const XrLirValueHome *home=rbc_value_home(activation->code,value);
        if (!operand->state_ref || !home || !home->type || home->type>activation->image->type_count ||
            operand->state_ref->kind!=activation->image->types[home->type-1].kind ||
            operand->state_ref->type!=home->type) return XRT_MANAGED_ARGUMENT;
        /* Both backends check readiness before any read or write, so an
         * initializer reaching a later value reports the same panic. */
        if (!xrt_module_reference_ready(operand->state_ref->reference)) return XRT_MANAGED_UNINITIALIZED;
    }
    uint32_t inline_value_id=access.operation==XR_RBC_VALUE_STATE_READ ? access.result : access.other;
    if (rbc_value_function(module,activation->code,inline_value_id,false))
        return rbc_value_function_state(module,stack,activation,access);
    if (access.operation==XR_RBC_VALUE_STATE_READ && rbc_value_inline(module,activation->code,access.result,true)) {
        const void *borrow=NULL;
        XrtManagedStatus status=xrt_module_borrow(operand->state_ref->reference,&borrow);
        return status==XRT_MANAGED_OK ? rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},borrow) : status;
    }
    if (access.operation==XR_RBC_VALUE_STATE_READ) {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        if (home->module_array_slot) {
            const XrtModuleAccess *slot = &stack->module_accesses[(size_t)(home->module_array_slot - 1) * 2 + 1];
            XrRbcRegister *borrow = rbc_value_register(stack, activation, access.result);
            if (!borrow || operand->state_ref != slot) return XRT_MANAGED_ARGUMENT;
            memcpy(&borrow->array, slot->payload, sizeof(borrow->array));
            return XRT_MANAGED_OK;
        }
        XrtExternalOwner external;
        XrtManagedStatus status=xrt_module_external_owner(operand->state_ref->reference,0,&external);
        XrtPlace destination;
        if (status==XRT_MANAGED_OK) status=rbc_value_place((RbcValueOrigin){activation,access.result},0,&destination);
        return status==XRT_MANAGED_OK ? xrt_place_copy_replace(destination,
            (XrtPlace){.external=&external,.nulls=XRT_PLACE_NONNULL},NULL) : status;
    }
    RbcValuePayload inline_input={0};
    bool inline_value=rbc_value_inline(module,activation->code,access.other,false);
    XrtManagedStatus status=XRT_MANAGED_OK;
    XrtPlace place; const XrtManagedHeader *header=NULL;
    if (inline_value) status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.other),&inline_input);
    else if (rbc_value_map(module,activation->code,access.other,false)) {
        const XrtMapBacking *map=NULL;
        status=rbc_value_map_borrow(module,activation,access.other,&map);
        header=(const XrtManagedHeader *)map;
    } else {
        status=rbc_value_place(rbc_value_origin(activation,access.other),0,&place);
        if (status==XRT_MANAGED_OK) status=xrt_place_borrow(place,&header);
    }
    if (status!=XRT_MANAGED_OK) return status;
    XrtManagedHeader *borrow=(XrtManagedHeader *)header;
    const void *value=inline_value ? (const void *)inline_input.address : (const void *)&borrow;
    if (access.operation==XR_RBC_VALUE_STATE_WRITE) return xrt_module_replace(operand->state_ref->reference,value);
    if (access.operation==XR_RBC_VALUE_STATE_INITIALIZE) return xrt_module_initialize(operand->state,access.index,value);
    XrtModuleRef *created=NULL;
    status=xrt_module_construct(operand->state,access.index,value,&created);
    if (status==XRT_MANAGED_OK) {
        XrtModuleAccess *cache=&stack->module_accesses[(size_t)access.index*2];
        status=xrt_module_reference_access(created,cache);
        XrRbcRegister *result=rbc_value_register(stack,activation,access.result);
        if (status==XRT_MANAGED_OK && !result) status=XRT_MANAGED_ARGUMENT;
        if (status==XRT_MANAGED_OK) result->state_ref=cache;
    }
    return status;
}
#include "xrbc_value_callable_execute.inc.c"
static XrtManagedStatus rbc_parallel_range(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    const uint32_t *args, uint32_t result, uint32_t source);
static XrtManagedStatus rbc_parallel_plan_range(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    const uint32_t *args, uint32_t result, uint32_t source);
static XrtManagedStatus rbc_parallel_plan_reduce(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    const uint32_t *args, uint32_t result, XrPodScalar scalar, uint32_t source);
static XrtManagedStatus rbc_parallel_plan_map(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    const uint32_t *args, uint32_t result, uint32_t source);
static XrtManagedStatus rbc_parallel_map_into(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    const uint32_t *args, uint32_t source);
static XrtManagedStatus rbc_parallel_reduce(const XrRbcModule *, XrRbcStack *, RbcValueActivation *,
    const uint32_t *args, uint32_t result, XrPodScalar scalar, uint32_t source);
/* Every typed call enters its callee the same way once its arguments are
 * captured: the caller resumes at pc, and the callee frame, banks and
 * activation are created at base. */
static XrRbcStatus rbc_value_enter(const XrRbcModule *module, XrRbcStack *stack, uint32_t function,
    size_t base, uint32_t destination, size_t pc, uint32_t source) {
    size_t parent = stack->depth - 1;
    const XrRbcFunction *callee = &module->functions[function];
    stack->frames[parent].pc = pc;
    size_t cell_base = stack->cell_count, spill_base = stack->spill_count;
    stack->frames[stack->depth++] = (XrRbcFrame){function, 0, base, destination, 0, cell_base, 0, 0, spill_base, 0};
    xr_rbc_cells_begin(stack, cell_base, callee->cell_count);
    xr_rbc_entry_clear(stack->slots + base, &stack->entries[function]);
    stack->cell_count += callee->cell_count; stack->spill_count += callee->spill_count;
    if (callee->aggregate_size && !xr_rbc_aggregate_reserve(stack, &stack->frames[parent + 1], callee))
        return XR_RBC_OUT_OF_MEMORY;
    return xr_rbc_values_begin(module, stack, function, source);
}
/* The checked callee borrows one Class and returns into the caller's
 * status register. Its disjoint register window is reserved before its
 * activation or borrowed formal is published. */
static XrRbcStatus rbc_value_checked_direct_call(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, XrRbcValueAccess access, size_t pc, uint32_t source) {
    size_t parent = stack->depth - 1;
    const XrRbcFunction *owner = &module->functions[stack->frames[parent].function];
    const XrRbcFunction *callee = &module->functions[access.index];
    size_t caller_base = stack->frames[parent].base;
    RbcValueOrigin receiver = rbc_value_origin(caller, access.source);
    XrtManagedStatus preparation = XRT_MANAGED_OOM;
    XrRbcStatus result = XR_RBC_OK;
    if (caller_base <= SIZE_MAX - owner->register_count) {
        size_t base = caller_base + owner->register_count;
        if (base <= SIZE_MAX - callee->register_count && stack->depth < SIZE_MAX &&
            !rbc_stack_fits(base + callee->register_count, stack->depth + 1))
            preparation = XRT_MANAGED_LIMIT;
        else if (xr_rbc_call_reserve(module, stack, base, callee)) {
            /* Admission excludes cell, spill, environment and aggregate
             * storage from this callee. Failure leaves each bank unchanged. */
            stack->frames[stack->depth++] = (XrRbcFrame){access.index, 0, base, access.window, 0,
                stack->cell_count, 0, 0, stack->spill_count, 0};
            xr_rbc_entry_clear(stack->slots + base, &stack->entries[access.index]);
            preparation = XRT_MANAGED_OK;
            result = rbc_values_prepare(module, stack, access.index, source, &preparation);
            if (result == XR_RBC_OK && preparation == XRT_MANAGED_OK) {
                stack->values->top->parameters[0] = receiver;
                stack->frames[parent].pc = pc;
                return XR_RBC_OK;
            }
            stack->frames[--stack->depth] = (XrRbcFrame){0};
        }
    }
    if (result != XR_RBC_OK) return result;
    stack->slots[caller_base + access.window].bits = xrt_native_managed_call_status(preparation, 0);
    stack->frames[parent].pc = pc;
    return XR_RBC_OK;
}

/* An owner call whose callee has a retired activation enters it without the
 * generic preparation: the register frame is pushed, the activation keeps its
 * layout and part addresses, and only per-call state and formals restart.
 * Callees with aggregate or environment banks, inline payloads or a
 * directory frame take the generic entry. Neither path delivers formals
 * until the Frame and any String binding setup are complete. */
static XR_AINLINE XrRbcStatus rbc_value_owner_enter(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t function, size_t base, uint32_t destination, size_t pc, uint32_t source, RbcValueActivation **child) {
    XrRbcValueRuntime *runtime = stack->values;
    RbcValueFunctionCache *cache = function < runtime->function_count ? &runtime->functions[function] : NULL;
    RbcValueActivation *activation = cache ? cache->spare : NULL;
    const XrRbcFunction *callee = &module->functions[function];
    const XrRbcValueCode *code = activation ? activation->code : NULL;
    const XrLirValueHomes *homes = code ? code->homes : NULL;
    bool frame = homes && homes->owned_frame_needed;
    if (!activation || callee->aggregate_size || callee->environment_size ||
        code->directory_frame_source || (frame && !runtime->root) || (homes && !frame && homes->frame.payload_size)) {
        XrRbcStatus entered = rbc_value_enter(module, stack, function, base, destination, pc, source);
        if (entered != XR_RBC_OK) return entered;
        *child = stack->values->top;
        (*child)->receiving_call = true;
        return XR_RBC_OK;
    }
    stack->frames[stack->depth - 1].pc = pc;
    size_t cell_base = stack->cell_count, spill_base = stack->spill_count;
    stack->frames[stack->depth++] = (XrRbcFrame){function, 0, base, destination, 0, cell_base, 0, 0, spill_base, 0};
    xr_rbc_cells_begin(stack, cell_base, callee->cell_count);
    xr_rbc_entry_clear(stack->slots + base, &stack->entries[function]);
    stack->cell_count += callee->cell_count; stack->spill_count += callee->spill_count;
    cache->spare = NULL;
    /* The owner call writes every formal part itself. */
    rbc_value_activation_restart(activation, runtime->top, stack->depth, false);
    activation->receiving_call = true;
    runtime->top = activation;
    if (frame) {
        XrtManagedStatus status = rbc_value_frame_enter(module, stack, runtime->root, homes, &activation->frame_locations);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        activation->frame = activation->frame_locations.frame;
        activation->payload = activation->frame_locations.payload;
    }
    activation->inline_owner_reads = activation->owned_code && code->owner_plans && (!frame || activation->payload);
    if (code->string_binding_setup && xrt_native_string_binding_prepare(source)) return rbc_failure_pending;
    *child = activation;
    return XR_RBC_OK;
}
/* Every typed return leaves its activation the same way once its result is
 * delivered: Frame, invoke status, activation and banks. */
static XR_AINLINE XrRbcStatus rbc_value_leave(XrRbcStack *stack, RbcValueActivation *activation, const XrRbcFrame *frame,
    bool failed, uint32_t source) {
    if (activation->frame) {
        XrtManagedStatus status = xrt_managed_frame_leave(stack->values->root, activation->frame);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    }
    if (activation->invoke_error) {
        size_t base = stack->frames[stack->depth - 2].base;
        stack->slots[base + activation->invoke_status].bits = failed ? 1u : 0u;
    }
    RbcValueActivation *caller = activation->previous;
    if (caller && caller == stack->pipe_call.caller && !stack->pipe_call.unwinding) {
        XR_CHECK(xrt_managed_frame_boundary(stack->values->root) == stack->pipe_call.boundary,
            "a returning Pipe call retires its own managed frames");
        stack->pipe_call.caller = NULL;
    }
    if (caller && rbc_guard_armed(caller->guard) &&
        caller->depth == stack->depth - 1) {
        XR_CHECK(xrt_managed_frame_boundary(stack->values->root) == caller->guard->boundary,
            "a returning callback retires its own managed frames");
        rbc_guard_finish(caller->guard, failed);
        --stack->guarded_calls;
    }
    stack->values->top = caller;
    rbc_value_retire_activation(stack->values, activation);
    rbc_drop_frame_tasks_after(stack, stack->depth - 1);
    stack->cell_count = frame->cell_base; stack->spill_count = frame->spill_base; --stack->depth;
    return XR_RBC_OK;
}
/* A landing call runs its callee on the argument inside the call's own result
 * home, so the argument first moves there unless both already share a slot. */
static XrtManagedStatus rbc_value_landing_argument(RbcValueActivation *caller, XrRbcValueAccess access,
    uint32_t landing) {
    if (landing > access.count) return XRT_MANAGED_ARGUMENT;
    uint32_t from = caller->code->arguments[access.first + landing - 1];
    const XrLirValueHome *argument = rbc_value_home(caller->code, from);
    const XrLirValueHome *result = rbc_value_home(caller->code, access.result);
    if (!argument || !result || argument->parameter || result->parameter || argument->owner_count != 1 ||
        result->owner_count != 1 || argument->first_owner == SIZE_MAX || result->first_owner == SIZE_MAX)
        return XRT_MANAGED_ARGUMENT;
    if (argument->first_owner == result->first_owner) return XRT_MANAGED_OK;
    XrtPlace to = {0}, origin = {0};
    XrtManagedStatus status = rbc_value_place((RbcValueOrigin){caller, access.result}, 0, &to);
    if (status == XRT_MANAGED_OK) status = rbc_value_place((RbcValueOrigin){caller, from}, 0, &origin);
    return status == XRT_MANAGED_OK ? xrt_place_move_replace(to, origin, NULL) : status;
}

static XrtManagedStatus rbc_value_i64_ref_storage(const XrRbcModule *, XrRbcStack *, RbcValueOrigin, void **);

static const XrRbcValueAccess *rbc_pipe_cleanup_access(const XrRbcFunction *target,
    const XrRbcValueCode *code, uint32_t pc) {
    if (pc >= target->code_count) return NULL;
    uint32_t word = target->code[pc], index = word >> 16;
    return xr_rbc_word_op(word) == XR_RBC_VALUE_ACCESS && index < code->access_count ? &code->accesses[index] : NULL;
}

/* A verified capture closer performs only scalar reads and one Root action.
 * Its failure path already has an original cause, so entering a heap-backed
 * value activation would introduce a new and unnecessary failure point. */
static uint32_t rbc_pipe_cleanup_source(const XrRbcModule *module, const XrRbcFunction *target,
    const XrRbcValueCode *code, bool references[2]) {
    if (!target->cleanup_only || !code || code->parameter_count != 2 || !code->parameters ||
        !code->accesses || !target->code || !target->source_ids || target->source_id_count != target->code_count)
        return 0;
    uint32_t ends[2], pc = 0;
    for (uint32_t p = 0; p < 2; ++p) {
        uint32_t formal = code->parameters[p];
        references[p] = rbc_value_i64_ref(module, code, formal);
        ends[p] = formal;
        if (references[p]) {
            const XrRbcValueAccess *read = rbc_pipe_cleanup_access(target, code, pc++);
            if (!read || read->operation != XR_RBC_VALUE_BINDING_READ || read->source != formal) return 0;
            ends[p] = read->result;
        } else if (!rbc_value_scalar(code, target, formal, XR_RBC_BITS)) return 0;
    }
    const XrRbcValueAccess *close = rbc_pipe_cleanup_access(target, code, pc);
    if (!close || close->operation != XR_RBC_VALUE_HOST_PIPE_CLEANUP_CLOSE || close->source != ends[0] ||
        close->other != ends[1] || target->code_count != pc + 2) return 0;
    uint32_t word = target->code[pc + 1], result = word >> 16;
    if (xr_rbc_word_op(word) == XR_RBC_OWNER_RETURN) {
        if (result >= code->access_count || code->accesses[result].operation != XR_RBC_VALUE_RETURN ||
            code->accesses[result].source) return 0;
    } else if (xr_rbc_word_op(word) != XR_RBC_RET0) return 0;
    return target->source_ids[pc];
}

static XrRbcStatus rbc_pipe_cleanup_call(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, XrRbcValueAccess access, const bool references[2], uint32_t source) {
    const uint32_t *arguments = rbc_value_arguments(caller->code, access);
    if (!arguments || access.count != 2) return XR_RBC_INVALID;
    int64_t ends[2];
    for (uint32_t p = 0; p < 2; ++p) {
        RbcValueOrigin origin = rbc_value_origin(caller, arguments[p]);
        const void *storage;
        if (references[p]) {
            void *binding = NULL;
            XrtManagedStatus status = rbc_value_i64_ref_storage(module, stack, origin, &binding);
            if (status == XRT_MANAGED_ARGUMENT) return XR_RBC_INVALID;
            if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
            storage = binding;
        } else {
            const XrRbcRegister *value = rbc_value_register(stack, origin.activation, origin.value);
            storage = value ? &value->bits : NULL;
        }
        if (!storage) return XR_RBC_INVALID;
        memcpy(&ends[p], storage, sizeof(ends[p]));
    }
    return xrt_native_exec_pipe_cleanup_close(ends[0], ends[1], source) == XRT_STATUS_OK ?
        XR_RBC_OK : rbc_failure_pending;
}

static XrRbcStatus rbc_value_call(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, XrRbcValueAccess access, size_t pc, uint32_t source) {
    size_t parent=stack->depth-1;
    XrRbcFrame *frame=&stack->frames[parent];
    bool indirect_invoke=access.operation==XR_RBC_VALUE_INVOKE_INDIRECT;
    bool indirect=access.operation==XR_RBC_VALUE_FUNCTION_CALL || indirect_invoke;
    bool invoke=access.operation==XR_RBC_VALUE_INVOKE || indirect_invoke;
    uint32_t callable=access.source, expected_error=0;
    if (indirect_invoke) {
        callable=caller->code->arguments[access.first++];
        --access.count;
    }
    /* Keep setup evidence across known guest calls, but do not carry it
     * through a callable boundary whose external lifetime is not assumed. */
    if (indirect) for (RbcValueActivation *a=caller;a;a=a->previous) a->backings_ready=false;
    RbcFunctionCall invoked={0};
    if (indirect) {
        XrtFunction binding;
        XrtManagedStatus status=rbc_value_function_read(module,stack,caller,callable,&binding);
        if (status==XRT_MANAGED_OK) status=rbc_value_function_target(module,stack,&binding,access.index,&invoked);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        if (invoked.entry->kind==XR_RBC_CALLABLE_ENTRY_ASSERT_CONDITION) {
            if (invoke) return XR_RBC_INVALID;
            const uint32_t *arguments=rbc_value_arguments(caller->code,access);
            XrRbcRegister *condition=rbc_value_register(stack,caller,arguments[0]);
            const XrtStringBacking *message=NULL;
            status=rbc_value_string_borrow(caller,arguments[1],&message);
            if (status==XRT_MANAGED_OK && (!condition || condition->bits>1)) status=XRT_MANAGED_ARGUMENT;
            if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
            { if (xrt_assert_check(xrt_exec_current(), (uint8_t)condition->bits,message,source)) return rbc_failure_pending; }
            stack->frames[parent].pc=pc;
            return XR_RBC_OK;
        }
        expected_error=module->callable_types[access.index-1].error_type;
        if (invoke != (expected_error!=0)) return XR_RBC_INVALID;
        access.index=invoked.entry->physical_function;
    }
    const XrRbcFunction *callee=&module->functions[access.index];
    const XrRbcValueCode *receiving=xr_rbc_module_value_code(module,access.index);
    if (!indirect && !invoke && callee->cleanup_only) {
        bool references[2];
        uint32_t close = rbc_pipe_cleanup_source(module, callee, receiving, references);
        if (close) {
            frame->pc = pc;
            return rbc_pipe_cleanup_call(module, stack, caller, access, references, close);
        }
    }
    if (indirect_invoke && (!receiving || receiving->error_type!=expected_error)) return XR_RBC_INVALID;
    uint32_t captures=indirect ? callee->capture_count : 0;
    for (uint32_t p=0;receiving && p<access.count;++p) {
        uint32_t to=receiving->parameters[captures+p];
        if (!rbc_value_function(module,receiving,to,false)) continue;
        XrtFunction binding; RbcFunctionCall argument;
        XrtManagedStatus status=rbc_value_function_read(module,stack,caller,caller->code->arguments[access.first+p],&binding);
        if (status==XRT_MANAGED_OK) status=rbc_value_function_target(module,stack,&binding,
            rbc_value_signature(module,receiving,to),&argument);
        bool escaping=false;
        if (indirect) escaping=module->callable_types[callee->callable-1].parameters[p].escaping;
        else if (module->function_callable_parameters) {
            XrRbcFunctionCallableParameters parameters=module->function_callable_parameters[access.index];
            for (uint32_t n=0;n<parameters.count;++n)
                if (parameters.rows[n].parameter==p) escaping=parameters.rows[n].contract.escaping;
        }
        if (status==XRT_MANAGED_OK && escaping && !binding.owner) status=XRT_MANAGED_ARGUMENT;
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    }
    if (access.count > caller->publication_capacity) return XR_RBC_INVALID;
    size_t window=indirect ? module->functions[frame->function].register_count : (size_t)access.window+1;
    if (frame->base>SIZE_MAX-window) return XR_RBC_OUT_OF_MEMORY;
    size_t base=frame->base+window;
    if (!xr_rbc_call_reserve(module,stack,base,callee)) return XR_RBC_OUT_OF_MEMORY;
    /* Reserve may move either bank. Snapshot every non-owner argument before
     * entry initialization or overlapping call-window writes touch a source. */
    size_t captured=0;
    for (uint32_t p=0;p<access.count;++p) {
        uint32_t value=caller->code->arguments[access.first+p];
        const XrLirValueHome *home=rbc_value_home(caller->code,value);
        caller->publications[p]=(RbcValuePublication){0};
        if ((home && home->owner_count) || (rbc_value_binding(caller->code,value) &&
                !rbc_value_binding_state_cap(caller->code,value)) || rbc_value_inline(module,caller->code,value,false) ||
            rbc_value_slice(module,caller->code,value)) continue;
        RbcValuePayload payload;
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(caller,value),&payload);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        if (captured>caller->snapshot_capacity || payload.size>caller->snapshot_capacity-captured) return XR_RBC_INVALID;
        uint8_t *snapshot=caller->snapshots+captured;
        if (payload.lanes) xr_rbc_aggregate_pack(payload.packed,payload.address,snapshot);
        else if (payload.size) memcpy(snapshot,payload.address,payload.size);
        caller->publications[p].snapshot=snapshot;
        caller->publications[p].destination.size=payload.size;
        captured+=payload.size;
    }
    uint32_t landing=!indirect && receiving && receiving->homes ? receiving->homes->landing_parameter : 0;
    if (landing) {
        XrtManagedStatus status=rbc_value_landing_argument(caller,access,landing);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    }
    XrRbcStatus result=rbc_value_enter(module,stack,access.index,base,receiving ? access.result : access.window,pc,source);
    if (result!=XR_RBC_OK) return result;
    RbcValueActivation *child=receiving ? stack->values->top : NULL;
    if (child) {
        child->receiving_call=true;
        if (invoke) {
            child->invoke_error=access.other;
            child->invoke_status=access.window;
        } else if (!indirect && access.other) {
            child->receiving_slice_call=rbc_value_slice_call(module,caller->code,receiving,access);
            if (!child->receiving_slice_call) return XR_RBC_INVALID;
        }
    }
    if (indirect) {
        if (!child || child->code->parameter_count!=captures+access.count+callee->state_capture) return XR_RBC_INVALID;
        XrtManagedStatus status=rbc_value_function_captures(module,stack,child,&invoked);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    }
    for (uint32_t p=0;p<access.count;++p) {
        uint32_t from=caller->code->arguments[access.first+p];
        if (receiving) {
            uint32_t parameter=captures+p;
            uint32_t to=receiving->parameters[parameter];
            const XrLirValueHome *formal=rbc_value_home(receiving,to);
            const XrLirHomeBinding *binding=rbc_value_binding(receiving,to);
            if (rbc_value_i64_ref(module,receiving,to)) {
                RbcValueOrigin origin=rbc_value_origin(caller,from);
                if (!origin.activation || binding->parameter!=parameter+1) return XR_RBC_INVALID;
                child->parameters[parameter]=origin; continue;
            }
            if (binding && !rbc_value_binding_state_cap(receiving,to)) {
                const XrLirHomeBinding *actual=rbc_value_binding(caller->code,from);
                if (!actual || actual->type!=binding->type || binding->parameter!=parameter+1) return XR_RBC_INVALID;
                RbcValueOrigin origin = rbc_value_origin(caller, from);
                if (invoke && caller->image->types[binding->type - 1].kind == XRT_VALUE_STRING &&
                    (origin.activation != caller || origin.value != actual->source)) return XR_RBC_INVALID;
                child->parameters[parameter] = origin;
                continue;
            }
            if (formal && formal->type) {
                if (!rbc_value_formal_accepts(module,receiving,to,caller->code,from) ||
                    formal->parameter!=parameter+1) return XR_RBC_INVALID;
                if (formal->owner_count || rbc_value_inline(module,receiving,to,false) || rbc_value_slice(module,receiving,to)) {
                    RbcValueOrigin origin = parameter + 1 == landing ? (RbcValueOrigin){caller, access.result} :
                        rbc_value_origin(caller, from);
                    child->parameters[parameter] = origin;
                    if (receiving->map_formal_reads && child->owned_code && formal->owner_count &&
                        child->image->types[formal->type - 1].kind == XRT_VALUE_MAP_STRING_I64)
                        child->parameter_storage[parameter].map = rbc_map_parameter_source(module, origin);
                    continue;
                }
                /* POD formal locations have their own ordinary by-value bank. */
                XrRbcValueLocation location=receiving->locations[to];
                if (location.kind!=XR_RBC_VALUE_AGGREGATE) return XR_RBC_INVALID;
                const XrRbcAggregateValue value=callee->aggregate_values[location.index];
                uint8_t *output=xr_rbc_aggregate_value(stack,&stack->frames[parent+1],value);
                xr_rbc_aggregate_unpack(module->aggregate_types[value.type],caller->publications[p].snapshot,output);
                continue;
            }
            XrRbcRegister *output=rbc_value_register(stack,child,to);
            if (!output || caller->publications[p].destination.size!=8) return XR_RBC_INVALID;
            memcpy(&output->bits,caller->publications[p].snapshot,8);
        } else {
            if (caller->publications[p].destination.size!=8) return XR_RBC_INVALID;
            memcpy(&stack->slots[base+p].bits,caller->publications[p].snapshot,8);
        }
    }
    return xr_rbc_callable_arguments_valid(module,callee,stack->slots+base) ? XR_RBC_OK : XR_RBC_INVALID;
}
/* Arms the caller's guard with the receiver's release slot; a failure is
 * recorded and returned as the pending status. */
static XrRbcStatus rbc_value_arm_class_release(XrRbcStack *stack, RbcValueActivation *caller, uint32_t operand,
    uint32_t nested, uint32_t field, bool counted, uint32_t source) {
    const XrLirValueHome *home = rbc_value_home(caller->code, operand);
    const XrtManagedHeader *receiver = NULL;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = rbc_value_borrow_header(rbc_value_origin(caller, operand), home, &receiver);
    if (status == XRT_MANAGED_OK)
        status = stack->layout ? xrt_module_layout_class(stack->layout, home->type, &binding) :
            xrt_value_image_class(rbc_value_plan_owner(stack)->plans, home->type, &binding);
    XrtManagedHeader *release = NULL;
    if (status == XRT_MANAGED_OK)
        status = xrt_class_atomic_release_borrow(receiver, binding.plan, nested, field, counted, &release);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    if (!xrt_managed_retain(release)) {
        xrt_atomic_guard_release(release, source);
        return rbc_fail_managed(XRT_MANAGED_REFCOUNT, source);
    }
    caller->guard->boundary = xrt_managed_frame_boundary(stack->values->root);
    caller->guard->release = release;
    ++stack->guarded_calls;
    return XR_RBC_OK;
}

static XrRbcStatus rbc_value_call_i64_reference(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, XrRbcValueAccess access, size_t pc, uint32_t source) {
    XrRbcFrame *frame = &stack->frames[stack->depth - 1];
    if (!stack->guarded_dispatch && !module->recovers) {
        frame->pc = pc - 1;
        return rbc_guarded_dispatch_needed;
    }
    XR_CHECK(caller->guard && !rbc_guard_armed(caller->guard),
        "the caller owns its exclusive synchronous reference invocation");
    bool guarded = access.operation == XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE;
    bool protected = guarded || access.operation == XR_RBC_VALUE_PROTECTED_I64_CALL;
    if (guarded) {
        XrRbcStatus armed = rbc_value_arm_class_release(stack, caller, access.other, access.window, access.count,
            false, source);
        if (armed != XR_RBC_OK) return armed;
    }
    uint32_t target = access.index, operand = access.source;
    if (protected) {
        XrtFunction binding;
        RbcFunctionCall invoked = {0};
        XrtManagedStatus status = rbc_value_function_read(module, stack, caller, access.source, &binding);
        if (status == XRT_MANAGED_OK) status = rbc_value_function_target(module, stack, &binding, access.index, &invoked);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        if (invoked.entry->kind != XR_RBC_CALLABLE_ENTRY_CODE) return rbc_fail_managed(XRT_MANAGED_ARGUMENT, source);
        target = invoked.entry->physical_function;
        operand = access.other;
        if (module->functions[target].capture_count || module->functions[target].state_capture)
            return rbc_fail_managed(XRT_MANAGED_ARGUMENT, source);
    }
    size_t count = module->functions[frame->function].register_count;
    if (frame->base > SIZE_MAX - count) return rbc_fail_managed(XRT_MANAGED_OOM, source);
    size_t base = frame->base + count;
    if (!xr_rbc_call_reserve(module, stack, base, &module->functions[target])) return rbc_fail_managed(XRT_MANAGED_OOM, source);
    const XrLirValueHome *home = rbc_value_home(caller->code, operand);
    const XrtManagedHeader *receiver = NULL;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = rbc_value_borrow_header(rbc_value_origin(caller, operand), home, &receiver);
    if (status == XRT_MANAGED_OK && (!protected || guarded))
        status = stack->layout ? xrt_module_layout_class(stack->layout, home->type, &binding) :
            xrt_value_image_class(rbc_value_plan_owner(stack)->plans, home->type, &binding);
    if (status == XRT_MANAGED_OK && protected) {
        XrtManagedHeader *slot = guarded ? NULL : (XrtManagedHeader *)receiver;
        if (guarded) status = xrt_class_protected_slot_borrow(receiver, binding.plan, access.first, &slot);
        if (status == XRT_MANAGED_OK) status = xrt_protected_i64_begin_write(slot, &caller->guard->write);
    } else if (status == XRT_MANAGED_OK)
        status = xrt_class_i64_borrow_begin(&(XrtClassFieldAccess){(XrtManagedHeader *)receiver, binding.plan, access.first},
            &caller->guard->integer);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    if (!guarded) {
        caller->guard->boundary = xrt_managed_frame_boundary(stack->values->root);
        ++stack->guarded_calls;
    }
    XrRbcStatus entered = rbc_value_enter(module, stack, target, base, access.result, pc, source);
    if (entered == XR_RBC_OUT_OF_MEMORY) return rbc_fail_managed(XRT_MANAGED_OOM, source);
    if (entered != XR_RBC_OK) return entered;
    RbcValueActivation *child = stack->values->top;
    child->receiving_call = true;
    child->borrowed_parameters[0] = (const uint8_t *)rbc_guard_i64_address(caller->guard);
    return XR_RBC_OK;
}

static XrRbcStatus rbc_value_guarded_unit_call(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, const XrRbcValueAccess *access, size_t pc, uint32_t source) {
    if (!stack->guarded_dispatch && !module->recovers) {
        stack->frames[stack->depth - 1].pc = pc - 1;
        return rbc_guarded_dispatch_needed;
    }
    XR_CHECK(caller->guard && !caller->guard->release, "the caller only marks its current invocation");
    XrRbcStatus armed = rbc_value_arm_class_release(stack, caller, access->other, access->count, access->first,
        access->operation == XR_RBC_VALUE_GUARDED_I64_READ_CALL, source);
    if (armed != XR_RBC_OK) return armed;
    XrRbcValueAccess invocation = {.operation=XR_RBC_VALUE_FUNCTION_CALL,
        .source=access->source,.index=access->index,.result=access->result,.first=access->window,
        .count=access->operation == XR_RBC_VALUE_GUARDED_UNIT_CALL ? 0u : 1u};
    XrRbcStatus invoked = rbc_value_call(module, stack, caller, invocation, pc, source);
    if (invoked == XR_RBC_OUT_OF_MEMORY) return rbc_fail_managed(XRT_MANAGED_OOM, source);
    if (invoked == XR_RBC_OK && stack->depth != caller->depth + 1)
        return rbc_fail_managed(XRT_MANAGED_ARGUMENT, source);
    return invoked;
}

static XrRbcStatus rbc_value_checked_pipe_call(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, XrRbcValueAccess access, size_t pc, uint32_t source) {
    XrRbcFrame *frame = &stack->frames[stack->depth - 1];
    if (!stack->guarded_dispatch) {
        frame->pc = pc - 1;
        return rbc_guarded_dispatch_needed;
    }
    if (stack->pipe_call.caller) return XR_RBC_INVALID;
    stack->pipe_call.caller = caller;
    stack->pipe_call.boundary = xrt_managed_frame_boundary(stack->values->root);
    stack->pipe_call.window = access.window;
    stack->slots[frame->base + access.window].bits = 0;
    frame->pc = pc;
    XrRbcValueAccess call = {.operation=XR_RBC_VALUE_CALL, .index=access.index,
        .window=access.window, .result=access.result, .first=access.first,
        .count=access.source};
    XrRbcStatus invoked = rbc_value_call(module, stack, caller, call, pc, source);
    if (invoked == XR_RBC_OUT_OF_MEMORY) return rbc_fail_managed(XRT_MANAGED_OOM, source);
    return invoked;
}

/* Retire the call's managed frames before their VM homes. The borrowed caller
 * keeps its frame, register window and call progress. */
static void rbc_value_unwind_to_caller(XrRbcStack *stack, RbcValueActivation *caller,
    XrtManagedFrame *boundary) {
    XrRbcValueRuntime *runtime = stack->values;
    XR_CHECK(xrt_managed_frame_unwind(runtime->root, boundary) == XRT_MANAGED_OK,
        "a failed call only unwinds its own managed frames");
    while (runtime->top != caller) {
        RbcValueActivation *child = runtime->top;
        runtime->top = child->previous;
        xrt_managed_drop(child->awaited_owner);
        xrt_managed_metadata_free(runtime->billing, child, child->bytes);
    }
    if (stack->depth > caller->depth) {
        rbc_drop_frame_tasks_after(stack, caller->depth);
        const XrRbcFrame *first_child = &stack->frames[caller->depth];
        stack->depth = caller->depth;
        stack->cell_count = first_child->cell_base;
        stack->spill_count = first_child->spill_base;
    }
    while (stack->closure_scope_count && stack->closure_scopes[stack->closure_scope_count - 1].depth > caller->depth)
        --stack->closure_scope_count;
}

/* A scalar callback or a call that failed before entering its callee has
 * no typed callee return to retire the mark. The guard belongs to this
 * landing only when the caller itself is the current register frame. */
static void rbc_guard_failed_at_landing(XrRbcStack *stack) {
    RbcValueActivation *caller = stack->values->top;
    if (!caller || caller->depth != stack->depth || !rbc_guard_armed(caller->guard)) return;
    XR_CHECK(xrt_managed_frame_boundary(stack->values->root) == caller->guard->boundary,
        "a failed callback leaves only its caller's managed frames");
    rbc_guard_finish(caller->guard, true);
    --stack->guarded_calls;
}

/* Only retire guards whose invocation is leaving. A recovering outer call
 * keeps its own activation and any guards held further up that stack. */
static void rbc_value_unwind_guarded_calls(XrRbcStack *stack, const RbcValueActivation *landing) {
    if (!stack->guarded_calls) return;
    for (RbcValueActivation *caller = stack->values->top;
         caller && caller != landing && stack->guarded_calls; caller = caller->previous) {
        RbcGuardedCall *guard = caller->guard;
        if (!rbc_guard_armed(guard)) continue;
        rbc_value_unwind_to_caller(stack, caller, guard->boundary);
        rbc_guard_finish(guard, true);
        --stack->guarded_calls;
    }
    XR_CHECK(landing || !stack->guarded_calls, "every armed guarded invocation has an activation");
}

static void rbc_task_error_tag(uint8_t *address,size_t width,uint32_t ordinal) {
    if (width==1) *address=(uint8_t)ordinal;
    else if (width==2) {
        uint16_t tag=(uint16_t)ordinal;
        memcpy(address,&tag,sizeof(tag));
    } else if (width==4) memcpy(address,&ordinal,sizeof(ordinal));
}
/* The awaited task is done. A business error it returned goes to the error
 * edge's home as its variant's tag, and the window tells the branch. */
static XrtManagedStatus rbc_value_task_error(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access) {
    XrRbcRegister *handle=rbc_value_register(stack,activation,access.source);
    if (!handle) return XRT_MANAGED_ARGUMENT;
    XrtTaskResult result={0};
    bool ready=false;
    XrtManagedStatus status=xrt_sched_poll(stack->scheduler,xr_rbc_task(handle->bits),&ready,&result);
    if (status!=XRT_MANAGED_OK || !ready) return status!=XRT_MANAGED_OK ? status : XRT_MANAGED_ARGUMENT;
    bool failed=result.kind==XRT_TASK_ERROR && !result.failure;
    stack->slots[stack->frames[activation->depth-1].base+access.window].bits=failed;
    if (!failed) return XRT_MANAGED_OK;
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    const XrtValueImageType *error=home ? &activation->image->types[home->type-1] : NULL;
    if (!error || result.value<0 || (uint64_t)result.value>=error->variant_count) return XRT_MANAGED_ARGUMENT;
    RbcValuePayload output={0};
    status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.result),&output);
    if (status!=XRT_MANAGED_OK) return status;
    if (!output.address || output.lanes || output.size!=error->size) return XRT_MANAGED_ARGUMENT;
    memset(output.address,0,output.size);
    rbc_task_error_tag(output.address,error->sum_tag_size,(uint32_t)result.value);
    return XRT_MANAGED_OK;
}
/* The join left the first member business error's ordinal plus one, or
 * zero, in the window. Rebuild the error and leave whether there is one. */
static XrtManagedStatus rbc_value_scope_error(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access) {
    XrRbcRegister *window=&stack->slots[stack->frames[activation->depth-1].base+access.window];
    uint64_t reported=window->bits;
    if (!reported) return XRT_MANAGED_OK;
    window->bits=1;
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    const XrtValueImageType *error=home ? &activation->image->types[home->type-1] : NULL;
    if (!error || reported-1u>=error->variant_count) return XRT_MANAGED_ARGUMENT;
    RbcValuePayload output={0};
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.result),&output);
    if (status!=XRT_MANAGED_OK) return status;
    if (!output.address || output.lanes || output.size!=error->size) return XRT_MANAGED_ARGUMENT;
    memset(output.address,0,output.size);
    rbc_task_error_tag(output.address,error->sum_tag_size,(uint32_t)(reported-1u));
    return XRT_MANAGED_OK;
}
/* Rebuild the fieldless error an observed TaskResult Error field holds. */
static XrtManagedStatus rbc_value_task_error_exact(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    const XrtManagedHeader *owner=NULL;
    XrtManagedStatus status=rbc_value_borrow_header(rbc_value_origin(activation,access.source),
        rbc_value_home(activation->code,access.source),&owner);
    if (status!=XRT_MANAGED_OK) return status;
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    const XrtValueImageType *error=home ? &activation->image->types[home->type-1] : NULL;
    if (!error) return XRT_MANAGED_ARGUMENT;
    uint32_t ordinal=xrt_native_task_error_ordinal(owner,(uint32_t)error->variant_count,source);
    RbcValuePayload output={0};
    status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.result),&output);
    if (status!=XRT_MANAGED_OK) return status;
    if (!output.address || output.lanes || output.size!=error->size) return XRT_MANAGED_ARGUMENT;
    memset(output.address,0,output.size);
    rbc_task_error_tag(output.address,error->sum_tag_size,ordinal);
    return XRT_MANAGED_OK;
}
static uint32_t rbc_value_sum_ordinal(const uint8_t *address,size_t width) {
    if (width==1) return *address;
    if (width==2) {
        uint16_t tag;
        memcpy(&tag,address,sizeof(tag));
        return tag;
    }
    uint32_t tag=0;
    if (width==4) memcpy(&tag,address,sizeof(tag));
    return tag;
}

static XrRbcStatus rbc_worker_error_return(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,const XrRbcFrame *frame,uint32_t source) {
    const XrLirValueHome *home=rbc_value_home(activation->code,access.source);
    if (!stack->worker_error_type || !home || home->type!=stack->worker_error_type) return XR_RBC_INVALID;
    const XrtValueImageType *error=&activation->image->types[home->type-1];
    RbcValuePayload payload={0};
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.source),&payload);
    if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    if (!payload.address || payload.lanes || payload.size!=error->size) return XR_RBC_INVALID;
    uint32_t ordinal=rbc_value_sum_ordinal(payload.address,error->sum_tag_size);
    if (ordinal>=error->variant_count) return XR_RBC_INVALID;
    stack->worker_error_ordinal=ordinal;
    stack->worker_failed=true;
    stack->slots[0]=(XrRbcRegister){0};
    return rbc_value_leave(stack,activation,frame,true,source);
}

static XrtManagedStatus rbc_value_json_outcome(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value) {
    XrRbcOwnedJson *result = stack->json_result;
    const XrLirValueHome *home = rbc_value_home(activation->code, value);
    if (!home || result->plan || home->type != result->type ||
        result->type != activation->code->homes->result_type || home->landing)
        return XRT_MANAGED_ARGUMENT;
    RbcValuePayload payload;
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, value), &payload);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValuePlan *plan = NULL;
    status = rbc_value_image_plan(module, stack, result->type, &plan);
    if (status != XRT_MANAGED_OK) return status;
    if (!xrt_value_plan_retain((XrtValuePlan *)plan)) return XRT_MANAGED_REFCOUNT;
    status = xrt_value_copy_empty(plan, payload.address, rbc_owned_json_bytes(result));
    if (status != XRT_MANAGED_OK) xrt_value_plan_drop((XrtValuePlan *)plan);
    else {
        result->plan = (XrtValuePlan *)plan;
        stack->slots[0] = (XrRbcRegister){0};
    }
    return status;
}

static XrRbcStatus rbc_value_return(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    size_t depth=stack->depth;
    XrRbcFrame frame=stack->frames[depth-1];
    bool failed=access.operation==XR_RBC_VALUE_RETURN_ERROR;
    bool worker_error=failed && depth==1 && stack->worker_error_type && !activation->invoke_error;
    if (failed && !worker_error && (!activation->invoke_error || depth<2)) return XR_RBC_INVALID;
    if (failed) frame.destination=activation->invoke_error;
    XrRbcStatus result=xr_rbc_closure_scope_return(module,stack,NULL,0,source);
    if (result!=XR_RBC_OK) return result;
    if (worker_error) return rbc_worker_error_return(module,stack,activation,access,&frame,source);
    const XrLirValueHome *home=rbc_value_home(activation->code,access.source);
    XrtManagedStatus status=XRT_MANAGED_OK;
    if (depth == 1 && stack->capture_result) {
        if (!home || home->landing || home->owner_count != 1 || !stack->value_result || *stack->value_result ||
            !xrt_value_image_capture_result(activation->image, home->type) ||
            home->type != activation->code->homes->result_type) return XR_RBC_INVALID;
        RbcValuePayload payload;
        status = rbc_value_payload(module, stack, rbc_value_origin(activation, access.source), &payload);
        if (status == XRT_MANAGED_OK) {
            XrtHostNullableOwner optional;
            if (payload.size != sizeof(optional)) return XR_RBC_INVALID;
            memcpy(&optional, payload.address, sizeof(optional));
            if (optional.present > 1 || (optional.present != 0) != (optional.owner != NULL)) return XR_RBC_INVALID;
            if (optional.present)
                status = xrt_managed_slot_take(activation->frame, home->first_owner, stack->value_result);
        }
    } else if (depth == 1 && stack->json_result) {
        status = rbc_value_json_outcome(module, stack, activation, access.source);
    } else if (rbc_value_slice(module,activation->code,access.source)) {
        status=rbc_value_slice_return(module,stack,activation,access);
    } else if (rbc_value_function(module,activation->code,access.source,false)) {
        status=rbc_value_function_return(module,stack,activation,access);
    } else if (rbc_value_cell(module,activation->code,access.source,false)) {
        const XrLirHomeEvent *event=rbc_value_event(activation->code,access.index,XR_LIR_OWNERSHIP_RETURN_TRANSFER);
        RbcValueActivation *caller=activation->previous;
        if (!event || depth<=1 || !activation->receiving_call || !caller || caller->depth!=depth-1 ||
            (event->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_COPY && event->transfer_mode!=XR_LIR_OWNERSHIP_TRANSFER_MOVE))
            return XR_RBC_INVALID;
        status=rbc_value_replace(module,stack,activation,(RbcValueOrigin){caller,frame.destination},
            rbc_value_origin(activation,access.source),event->transfer_mode==XR_LIR_OWNERSHIP_TRANSFER_COPY);
    } else if (home && home->landing) {
        /* The landing chain returns where its call placed it. */
        if (depth<=1 || !activation->receiving_call || !activation->previous ||
            activation->previous->depth!=depth-1) return XR_RBC_INVALID;
    } else if (home && (home->owner_count || rbc_value_inline(module,activation->code,access.source,false))) {
        RbcValueOrigin from=rbc_value_origin(activation,access.source);
        if (depth>1) {
            if (!activation->receiving_call) return XR_RBC_INVALID;
            RbcValueActivation *caller=activation->previous;
            if (!caller || caller->depth!=depth-1) return XR_RBC_INVALID;
            status=rbc_value_replace(module,stack,activation,(RbcValueOrigin){caller,frame.destination},from,home->parameter!=0);
        } else {
            if (rbc_value_inline(module,activation->code,access.source,false)) {
                if (!stack->aggregate_result || !rbc_inline_tuple_result(activation->image,home->type) ||
                    home->type != activation->code->homes->result_type) return XR_RBC_INVALID;
                RbcValuePayload payload;
                status = rbc_value_payload(module,stack,from,&payload);
                if (status == XRT_MANAGED_OK) {
                    memcpy(stack->aggregate_result,payload.address,payload.size);
                    stack->slots[0] = (XrRbcRegister){0};
                }
            } else {
                if (home->parameter || home->owner_count!=1 || !stack->value_result || *stack->value_result)
                    return XR_RBC_INVALID;
                status=xrt_managed_slot_take(activation->frame,home->first_owner,stack->value_result);
            }
        }
    } else if (home && home->type) {
        RbcValuePayload input;
        status=rbc_value_payload(module,stack,(RbcValueOrigin){activation,access.source},&input);
        if (status!=XRT_MANAGED_OK) return XR_RBC_INVALID;
        XrRbcAggregateLayout physical;
        if (!xr_rbc_aggregate_layout(input.packed,&physical)) return XR_RBC_INVALID;
        if (depth>1) {
            uint8_t *output=NULL;
            if (activation->receiving_call) {
                RbcValueActivation *caller=activation->previous; RbcValuePayload destination;
                if (!caller || caller->depth!=depth-1 || rbc_value_payload(module,stack,
                    (RbcValueOrigin){caller,frame.destination},&destination)!=XRT_MANAGED_OK || destination.size!=input.size)
                    return XR_RBC_INVALID;
                output=destination.address;
            } else {
                const XrRbcFrame *caller=&stack->frames[depth-2];
                const XrRbcFunction *receiver=&module->functions[caller->function];
                if (frame.destination>=receiver->aggregate_value_count) return XR_RBC_INVALID;
                output=xr_rbc_aggregate_value(stack,caller,receiver->aggregate_values[frame.destination]);
            }
            memmove(output,input.address,physical.size);
        } else {
            if (!stack->aggregate_result) return XR_RBC_INVALID;
            xr_rbc_aggregate_pack(input.packed,input.address,stack->aggregate_result);
            stack->slots[0]=(XrRbcRegister){0};
        }
    } else {
        uint64_t bits=0;
        if (access.source) {
            XrRbcRegister *input=rbc_value_register(stack,activation,access.source);
            if (!input) return XR_RBC_INVALID;
            bits=input->bits;
        }
        const XrRbcFunction *function=&module->functions[frame.function];
        if (function->callable && !xr_rbc_callable_scalar_valid(
                module->callable_types[function->callable-1].result,bits)) return XR_RBC_INVALID;
        if (depth>1) {
            if (activation->receiving_call) {
                RbcValueActivation *caller=activation->previous;
                XrRbcRegister *output=caller ? rbc_value_register(stack,caller,frame.destination) : NULL;
                if (!output && access.source) return XR_RBC_INVALID;
                if (output) output->bits=bits;
            } else stack->slots[stack->frames[depth-2].base+frame.destination].bits=bits;
        } else stack->slots[0].bits=bits;
    }
    if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    return rbc_value_leave(stack,activation,&frame,failed,source);
}
/* No owner or scalar result exists when the host reports a failure.
 * The dispatch tail reads the pending status before the managed result. */
static XrtManagedStatus rbc_host_file_failure(XrOsIoStatus status, uint32_t source) {
    (void)xrt_fail_value(xrt_exec_current(), (XrtValueFailure){.status=xrt_host_io_failure(status), .source_id=source});
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_host_file_write(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, XrtBoundClass binding, const XrtManagedHeader *file, XrRbcRegister *output,
    uint32_t source) {
    XrNativeHostShape shape = xr_native_host_shape(access.index);
    const XrtManagedHeader *data = NULL;
    XrtManagedStatus status;
    if (shape == XR_NATIVE_HOST_FILE_WRITE_STRING) {
        const XrtStringBacking *text = NULL;
        status = rbc_value_string_borrow(activation, access.other, &text);
        data = (const XrtManagedHeader *)text;
    } else {
        RbcValueOrigin origin = rbc_value_origin(activation, access.other);
        const XrLirValueHome *home = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
        status = rbc_value_borrow_header(origin, home, &data);
    }
    if (status != XRT_MANAGED_OK) return status;
    XrRbcRegister *input = rbc_value_register(stack, activation, activation->code->arguments[access.first]);
    if (!input) return XRT_MANAGED_ARGUMENT;
    int64_t offset, count;
    memcpy(&offset, &input->bits, sizeof(offset));
    XrtHostFileWriteInput write_input = {file, data, offset};
    XrOsIoStatus host = xrt_host_file_write(binding, shape, write_input, &count, source);
    if (host != XR_OS_IO_OK) return rbc_host_file_failure(host, source);
    output->bits = (uint64_t)count;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_host_optional_string_query(RbcValueActivation *activation, XrRbcValueAccess access,
    uint32_t source) {
    const XrtStringBacking *name = NULL;
    if (access.source) {
        XrtManagedStatus status = rbc_value_string_borrow(activation, access.source, &name);
        if (status != XRT_MANAGED_OK) return status;
    }
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    XrtNativeHostStringLookup call = {activation->image, home->type, (const XrtManagedHeader *)name};
    XrtManagedHeader *made = xrt_native_host_optional_string_query(access.index, &call, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
    return rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, made);
}

/* Class identity rows must be resolved through the same plan authority that
 * created the instance: a module-state layout or the program value image. */
typedef struct XrRbcValueClassResolver { XrRbcStack *stack; } XrRbcValueClassResolver;
static XrtManagedStatus rbc_value_class_binding(const XrRbcValueClassResolver *resolver,
    uint32_t id, XrtBoundClass *binding) {
    return resolver->stack->layout ?
        xrt_module_layout_class(resolver->stack->layout, id, binding) :
        xrt_value_image_class(rbc_value_plan_owner(resolver->stack)->plans, id, binding);
}
static XrtManagedStatus rbc_error_sum_plan(const void *context, uint32_t id, const XrtValuePlan **empty) {
    const XrRbcValueClassResolver *resolver = context;
    return resolver->stack->layout ? xrt_module_layout_plan(resolver->stack->layout, id, empty) :
        xrt_value_image_get(rbc_value_plan_owner(resolver->stack)->plans, id, empty);
}
static XrtManagedStatus rbc_error_class_plan(const void *context,uint32_t id,const XrtValuePlan **empty) {
    XrtBoundClass binding={0};
    XrtManagedStatus status=rbc_value_class_binding(context,id,&binding);
    if (status==XRT_MANAGED_OK) *empty=binding.plan;
    return status;
}
/* A worker inherits its module's exact Class plan, while its resource
 * allocations belong to the worker's own value budget. Rebind only the
 * canonical Net storage allocator and retain that binding until retirement. */
static XrtManagedStatus rbc_value_net_binding(const XrRbcValueClassResolver *resolver,
    uint32_t type, uint32_t storage, XrtBoundClass *owned, XrtBoundClass *binding) {
    XrtManagedStatus status = rbc_value_class_binding(resolver, type, binding);
    if (status != XRT_MANAGED_OK) return status;
    XrtValuePlanSpec spec;
    if (xrt_value_plan_view(binding->plan, &spec) != XRT_MANAGED_OK ||
        spec.kind != XRT_VALUE_CLASS || spec.class_storage != storage)
        return XRT_MANAGED_ARGUMENT;
    XrtBillingOwner *billing = NULL;
    status = xrt_native_values_prepare(xrt_value_root_active(), &billing);
    if (status != XRT_MANAGED_OK || binding->ops->billing == billing) return status;
    if (!owned->ops) {
        status = storage == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE ?
            xrt_tls_context_bind(billing, binding->plan, &owned->ops) :
            xrt_class_backing_bind(billing, binding->plan, &owned->ops);
        if (status != XRT_MANAGED_OK) return status;
        owned->plan = binding->plan;
    }
    if (owned->plan != binding->plan || owned->ops->billing != billing)
        return XRT_MANAGED_ARGUMENT;
    *binding = *owned;
    return XRT_MANAGED_OK;
}

/* Workers share semantic plans with the execution. Resource allocations and
 * their checked Frame homes still belong to the currently running actor. */
static XrtManagedStatus rbc_value_buffer_binding(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t type, XrtBoundClass *binding) {
    XrRbcValueClassResolver classes = {.stack=stack};
    XrtManagedStatus status = rbc_value_class_binding(&classes, type, binding);
    if (status != XRT_MANAGED_OK || binding->ops->billing == stack->values->billing) return status;
    const XrtValueImage *image = xr_rbc_module_value_image(module);
    XrtBoundClass *local = NULL;
    uint32_t storage = image->types[type - 1].class_storage;
    if (storage == XR_NATIVE_DECLARATION_BUFFER_STORAGE) local = &stack->values->buffer_storage;
    if (storage == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR) local = &stack->values->buffer_pointer;
    if (storage == XR_NATIVE_DECLARATION_BUFFER_PTR) local = &stack->values->readonly_pointer;
    if (!local) return XRT_MANAGED_ARGUMENT;
    if (local->ops) {
        if (local->plan != binding->plan) return XRT_MANAGED_ARGUMENT;
    } else {
        status = xrt_class_backing_bind(stack->values->billing, binding->plan, &local->ops);
        if (status != XRT_MANAGED_OK) return status;
        local->plan = binding->plan;
    }
    *binding = *local;
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_value_host_text_result(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    const XrtStringBacking *operand = NULL;
    XrtManagedStatus status = rbc_value_string_borrow(activation, access.source, &operand);
    if (status != XRT_MANAGED_OK) return status;
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    XrtManagedHeader *made = NULL;
    if (access.index == XR_NATIVE_CALLABLE_IO_READLINK || access.index == XR_NATIVE_CALLABLE_IO_REALPATH) {
        bool follow = access.index == XR_NATIVE_CALLABLE_IO_REALPATH;
        if (xrt_execution_link_result(xrt_exec_current(), (const XrtManagedHeader *)operand,
                follow, source, &made) != XRT_STATUS_OK) return XRT_MANAGED_OK;
        return rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, made);
    }
    if (access.index != XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR && access.index != XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE)
        return XRT_MANAGED_ARGUMENT;
    const bool directory = access.index == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR;
    /* A platform without the primitive yields the empty optional. */
    if (xr_os_io_temp_mode(directory) == XR_OS_TEMP_UNAVAILABLE)
        return rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, NULL);
    XrtBoundClass path = {0};
    const XrtValueImage *image = activation->image;
    if (!image || !home->type || home->type > image->type_count) return XRT_MANAGED_ARGUMENT;
    const uint32_t type = image->types[home->type - 1].nullable_element;
    if (!xrt_value_image_io_path_shape(image, type)) return XRT_MANAGED_ARGUMENT;
    const XrRbcValueClassResolver resolver = {.stack=stack};
    status = rbc_value_class_binding(&resolver, type, &path);
    if (status != XRT_MANAGED_OK) return status;
    XrtExec *exec = xrt_exec_current();
    if (xrt_execution_temp_path(exec, (const XrtManagedHeader *)operand, directory, &path,
            rbc_task_cancel_masked(module, stack), source, &made) != XRT_STATUS_OK) return XRT_MANAGED_OK;
    return rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, made);
}

static XrtNativeDirectoryNext rbc_value_directory_destination(RbcValueActivation *activation, uint32_t value,
    int64_t token) {
    const XrLirValueHome *home = rbc_value_home(activation->code, value);
    return (XrtNativeDirectoryNext){.image=activation->image, .result_type=home->type, .token=token};
}

static XrtManagedStatus rbc_value_host_directory(XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    if (access.index == XR_NATIVE_CALLABLE_IO_DIR_OPEN) {
        XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        const XrtStringBacking *path = NULL;
        XrtManagedStatus status = rbc_value_string_borrow(activation, access.source, &path);
        if (status == XRT_MANAGED_OK)
            result->bits = (uint64_t)xrt_native_host_directory_open((const XrtManagedHeader *)path, source);
        return status;
    }
    const XrRbcRegister *operand = rbc_value_register(stack, activation, access.source);
    if (!operand) return XRT_MANAGED_ARGUMENT;
    int64_t token;
    memcpy(&token, &operand->bits, sizeof(token));
    if (access.index == XR_NATIVE_CALLABLE_IO_DIR_CLOSE) {
        XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
        if (!result) return XRT_MANAGED_ARGUMENT;
        result->bits = xrt_native_host_directory_close(token, source);
        return XRT_MANAGED_OK;
    }
    if (access.index != XR_NATIVE_CALLABLE_IO_DIR_NEXT) return XRT_MANAGED_ARGUMENT;
    const XrtNativeDirectoryNext next = rbc_value_directory_destination(activation,access.result,token);
    XrtManagedHeader *made = xrt_native_host_directory_next(&next, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
    return rbc_value_store_nullable(activation, rbc_value_home(activation->code, access.result), XRT_MANAGED_OK, made);
}

static XrtManagedStatus rbc_value_host_pipe_open(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, uint32_t source, uint64_t *fault, bool capture) {
    RbcValuePayload output;
    XrtManagedStatus status = rbc_value_payload(module, stack, rbc_value_origin(activation, value), &output);
    if (status != XRT_MANAGED_OK) return status;
    const XrLirValueHome *home = rbc_value_home(activation->code, value);
    const XrtValueImage *image = activation->image;
    const XrtValueImageType *optional = &image->types[home->type - 1];
    const XrtValueImageType *pair = &image->types[optional->nullable_element - 1];
    const XrtValueImageSlot *fields = image->slots + pair->first_field;
    int64_t ends[2] = {0};
    bool opened = false;
    if (fault) {
        *fault = capture ? xrt_native_exec_pipe_open_checked(&ends[0], &ends[1], &opened, source) :
            xrt_native_pipe_open_checked(&ends[0], &ends[1], &opened, source);
        if (*fault) return XRT_MANAGED_OK;
    } else opened = xrt_native_pipe_open(&ends[0], &ends[1], source);
    memset(output.address, 0, output.size);
    if (opened) {
        uint8_t *payload = output.address + optional->nullable_payload;
        memcpy(payload + fields[0].offset, &ends[0], sizeof(ends[0]));
        memcpy(payload + fields[1].offset, &ends[1], sizeof(ends[1]));
        output.address[optional->nullable_tag] = 1;
    }
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_checked_receive(XrRbcStack *stack, const XrRbcFrame *frame,
    const XrRbcValueCode *code, XrRbcValueAccess access) {
    XrRbcValueAccess origin = code->accesses[access.index];
    XrRbcRegister *window = &stack->slots[frame->base + origin.window];
    bool failed = access.operation == XR_RBC_VALUE_CHECKED_ERROR;
    if (failed != (window->bits != 0)) return XRT_MANAGED_ARGUMENT;
    if (failed) {
        XrRbcRegister *output = rbc_value_scalar_place(stack,frame,code,access.result);
        if (!output) return XRT_MANAGED_ARGUMENT;
        output->bits = window->bits;
    }
    window->bits = 0;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_checked_task_aggregate(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    if (access.source > activation->snapshot_capacity / sizeof(XrtTaskHandle)) return XRT_MANAGED_ARGUMENT;
    const XrRbcValueCode *code = activation->code;
    XrtTaskHandle *items = (XrtTaskHandle *)activation->snapshots;
    for (uint32_t i = 0; i < access.source; ++i) {
        XrRbcRegister *input = rbc_value_register(stack, activation, code->arguments[access.first + i]);
        if (!input) return XRT_MANAGED_ARGUMENT;
        items[i] = xr_rbc_task(input->bits);
    }
    XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
    if (!output) return XRT_MANAGED_ARGUMENT;
    const XrRbcFrame *frame = &stack->frames[activation->depth - 1];
    const XrRbcFunction *function = &module->functions[frame->function];
    XrRbcRegisterKind result = rbc_register_kind(function, code->locations[access.result].index);
    XrtValueKind item = result == XR_RBC_TASK_UNIT ? XRT_VALUE_ARRAY_TASK_UNIT :
        result == XR_RBC_TASK_STRING ? XRT_VALUE_ARRAY_TASK_STRING : XRT_VALUE_ARRAY_TASK_I64;
    XrtTaskHandle task = 0;
    XrtManagedStatus status = rbc_reserve_frame_task(stack);
    if (status == XRT_MANAGED_OK)
        status = xrt_native_task_array_aggregate_checked(item,
            access.index == XR_LIR_ARRAY_OP_TASK_FIRST, items, access.source, source, &task);
    if (status == XRT_MANAGED_OK) {
        rbc_record_frame_task(stack, code, code->locations[access.result].index, task);
        output->bits = xr_rbc_task_bits(task);
        stack->scheduler = xrt_execution_tasks();
    }
    stack->slots[frame->base + access.window].bits = (uint64_t)status;
    return XRT_MANAGED_OK;
}

static XrRbcStatus rbc_value_report_managed_failure(XrRbcStack *stack, const XrRbcFrame *frame,
    const XrRbcValueCode *code, XrRbcValueAccess access, uint32_t source) {
    const XrRbcRegister *fault = rbc_value_scalar_place(stack,frame,code,access.source);
    if (!fault || !fault->bits) return XR_RBC_INVALID;
    if (access.index == XR_LIR_MANAGED_STRING_RECV) {
        RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
        if (fault->bits != 1 || !activation || activation->depth != stack->depth) return XR_RBC_INVALID;
        XrtChannelSendFailureKind kind = activation->send_failure.kind;
        if (kind != XRT_SEND_CANCELLED && kind != XRT_CHANNEL_GUARD_RANGE && kind != XRT_CHANNEL_GUARD_CLOCK)
            return XR_RBC_INVALID;
        xrt_native_channel_send_fail(activation->send_failure);
        return rbc_failure_pending;
    }
    if (access.index == XR_LIR_MANAGED_PIPE_CALL) {
        if (fault->bits != 1 || !stack->pipe_call.unwinding || !stack->values ||
            stack->values->top != stack->pipe_call.caller)
            return XR_RBC_INVALID;
        stack->pipe_call.unwinding = false;
        stack->pipe_call.caller = NULL;
        (void)xrt_fail_rethrow_take(xrt_exec_current(), &stack->pipe_call.original);
        return rbc_failure_pending;
    }
    if (access.index == XR_LIR_MANAGED_PIPE_ROOT || access.index == XR_LIR_MANAGED_PIPE_READ) {
        if (fault->bits != 1) return XR_RBC_INVALID;
        (void)xrt_fail_pipe_call(1);
        return rbc_failure_pending;
    }
    if (access.index == XR_LIR_MANAGED_PIPE_OPEN) {
        xrt_native_pipe_open_failure(fault->bits);
        return rbc_failure_pending;
    }
    if (access.index == XR_LIR_MANAGED_NULL_UNWRAP) {
        if (fault->bits != 1) return XR_RBC_INVALID;
        return rbc_fail_null_unwrap(source);
    }
    if (access.index == XR_LIR_MANAGED_DIRECT) {
        uint32_t status = (uint32_t)fault->bits;
        if (!status || status > XRT_MANAGED_DEADLOCK) return XR_RBC_INVALID;
        return rbc_fail_managed_call(fault->bits, source);
    }
    if (access.index == XR_LIR_MANAGED_SHIFT && fault->bits == XRT_ARRAY_I64_SHIFT_CANCELLED) {
        xrt_native_task_cancel_fail(source);
        return rbc_failure_pending;
    }
    if (fault->bits > XRT_MANAGED_DUPLICATE_KEY) return XR_RBC_INVALID;
    if (access.other) {
        const XrRbcRegister *close = rbc_value_scalar_place(stack,frame,code,access.other);
        if (!close) return XR_RBC_INVALID;
        (void)xrt_fail_managed_with_directory(xrt_exec_current(), (XrtManagedStatus)fault->bits, source, close->bits);
        return rbc_failure_pending;
    }
    return rbc_fail_managed((XrtManagedStatus)fault->bits,source);
}

static XrtManagedStatus rbc_value_checked_empty_array(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access) {
    if (!activation->frame || !activation->owned_code) return XRT_MANAGED_ARGUMENT;
    const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
    XrtValueKind kind = rbc_value_kind(module,activation->code,access.result);
    XrtManagedStatus status;
    XrtManagedHeader *made = NULL;
    if (xrt_value_kind_is_task_array(kind)) {
        status=xrt_native_task_array_create_checked(kind,NULL,0,&made);
    } else if (kind == XRT_VALUE_ARRAY_INLINE) {
        status = xrt_native_array_inline_empty_checked(activation->image,home->type,&made);
    } else {
        XrtBackingArrayKind family = xrt_backing_array_kind_from_value(kind);
        status = xrt_native_array_empty_checked(family,&made);
        if (status == XRT_MANAGED_OK) activation->backings_ready = true;
    }
    status = rbc_value_store_owner(activation,home->first_owner,status,made);
    const XrRbcFrame *frame = &stack->frames[activation->depth - 1];
    stack->slots[frame->base + access.window].bits = (uint64_t)status;
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_checked_directory(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    if (!activation->frame || !activation->owned_code) return XRT_MANAGED_ARGUMENT;
    XrRbcFrame *frame = &stack->frames[activation->depth - 1];
    switch (access.operation) {
    case XR_RBC_VALUE_HOST_DIRECTORY_FRAME:
        return XRT_MANAGED_OK;
    case XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED: {
        const XrRbcRegister *operand = rbc_value_register(stack,activation,access.source);
        if (!operand) return XRT_MANAGED_ARGUMENT;
        int64_t token;
        memcpy(&token, &operand->bits, sizeof(token));
        const XrtNativeDirectoryNext call = rbc_value_directory_destination(activation,access.result,token);
        XrtManagedHeader *made = NULL;
        XrtNativeDirectoryStatus failed = xrt_native_host_directory_next_checked(&call,source,&made);
        stack->slots[frame->base + access.window].bits = failed;
        return failed ? XRT_MANAGED_OK :
            rbc_value_store_nullable(activation, rbc_value_home(activation->code, access.result), XRT_MANAGED_OK, made);
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED: {
        const XrRbcRegister *operand = rbc_value_register(stack,activation,access.source);
        const XrRbcRegister *previous = access.other ? rbc_value_register(stack,activation,access.other) : NULL;
        XrRbcRegister *output = rbc_value_register(stack,activation,access.result);
        if (!operand || !output || (access.other && !previous)) return XRT_MANAGED_ARGUMENT;
        int64_t token;
        memcpy(&token, &operand->bits, sizeof(token));
        output->bits = previous && previous->bits ? previous->bits :
            xrt_native_host_directory_cleanup_close_checked(token,source);
        return XRT_MANAGED_OK;
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_RETURN_GUARD: {
        const XrRbcRegister *previous = rbc_value_register(stack,activation,access.other);
        if (!previous) return XRT_MANAGED_ARGUMENT;
        XrtNativeDirectoryStatus fault = previous->bits;
        if (!fault) fault = xrt_native_host_directory_cleanup_poll_checked(source);
        if (!fault) return XRT_MANAGED_OK;
        if (access.source) {
            const XrLirHomeBinding *binding = rbc_value_binding(activation->code,access.source);
            XrtManagedStatus retired = binding ? xrt_managed_slot_drop(activation->frame,binding->first_owner) :
                rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.source},NULL);
            if (retired != XRT_MANAGED_OK) return retired;
        }
        xrt_native_host_directory_cleanup_fail(fault,0);
        return XRT_MANAGED_OK;
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_FAIL: {
        const XrRbcRegister *primary = rbc_value_register(stack,activation,access.source);
        const XrRbcRegister *secondary = rbc_value_register(stack,activation,access.other);
        if (!primary || !secondary) return XRT_MANAGED_ARGUMENT;
        xrt_native_host_directory_cleanup_fail(primary->bits,secondary->bits);
        return XRT_MANAGED_OK;
    }
    default: return XRT_MANAGED_ARGUMENT;
    }
}

static XrtManagedStatus rbc_value_host_file_read(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, XrtBoundClass binding, const XrtManagedHeader *file, uint32_t source) {
    XrRbcRegister *maximum = rbc_value_register(stack, activation, access.other);
    if (!maximum || !xrt_class_backing_matches(file, binding.plan)) return XRT_MANAGED_ARGUMENT;
    int64_t max_bytes;
    memcpy(&max_bytes, &maximum->bits, sizeof(max_bytes));
    const XrtBackingTypes *types = NULL;
    XrtManagedStatus status = xrt_native_values_backings(xrt_value_root_current(source), &types);
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *made = NULL;
    XrtHostFileRead read = xrt_host_file_read(binding, file, types, max_bytes, source, &made);
    if (read.managed == XRT_MANAGED_OK && read.host != XR_OS_IO_OK)
        return rbc_host_file_failure(read.host, source);
    return rbc_value_store_nullable(activation, rbc_value_home(activation->code, access.result), read.managed, made);
}

static XrRbcStatus rbc_value_string_replace(RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source) {
    const XrtStringBacking *text = NULL, *search = NULL, *replacement = NULL;
    XrtManagedStatus status = rbc_value_string_borrow(activation, access.source, &text);
    if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, access.other, &search);
    if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, access.index, &replacement);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    XrtExec *exec = xrt_exec_current();
    XrtManagedHeader *made = xrt_native_string_replace_create(exec, text, search, replacement, access.first != 0, source);
    if (exec->status != XRT_STATUS_OK) return rbc_failure_pending;
    status = rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK, made);
    return status == XRT_MANAGED_OK ? XR_RBC_OK : rbc_fail_managed(status, source);
}

static XrRbcStatus rbc_value_string_slice(XrRbcStack *stack, RbcValueActivation *activation,
    XrRbcValueAccess access, uint32_t source) {
    XrRbcRegister *first = rbc_value_register(stack, activation, access.other);
    XrRbcRegister *last = rbc_value_register(stack, activation, access.index);
    if (!first || !last) return rbc_fail_managed(XRT_MANAGED_ARGUMENT, source);
    const XrtStringBacking *text = NULL;
    XrtManagedStatus status = rbc_value_string_borrow(activation, access.source, &text);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    int64_t start, end;
    memcpy(&start, &first->bits, sizeof(start));
    memcpy(&end, &last->bits, sizeof(end));
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    XrtExec *exec = xrt_exec_current();
    XrtManagedHeader *made = xrt_native_string_slice_create(exec, &text->managed, start, end, source);
    if (exec->status != XRT_STATUS_OK) return rbc_failure_pending;
    status = rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK, made);
    return status == XRT_MANAGED_OK ? XR_RBC_OK : rbc_fail_managed(status, source);
}

static XrtManagedStatus rbc_value_host_file(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    bool path_class = access.operation == XR_RBC_VALUE_HOST_PATH_CLASS;
    bool open = path_class || access.operation == XR_RBC_VALUE_HOST_FILE_OPEN_WRITE;
    bool standard = access.operation == XR_RBC_VALUE_HOST_FILE_STANDARD;
    const XrLirValueHome *home = rbc_value_home(activation->code, open || standard ? access.result : access.source);
    const XrtValueImageType *type = &activation->image->types[home->type - 1];
    uint32_t class_type = open ? type->nullable_element : home->type;
    XrtBoundClass binding = {0};
    XrtManagedStatus status = rbc_value_plan_set(module, stack);
    if (status == XRT_MANAGED_OK) status = stack->layout ? xrt_module_layout_class(stack->layout, class_type, &binding) :
        xrt_value_image_class(rbc_value_plan_owner(stack)->plans, class_type, &binding);
    if (status != XRT_MANAGED_OK) return status;
    if (standard) {
        XrRbcRegister *input = rbc_value_register(stack, activation, access.source);
        if (!input) return XRT_MANAGED_ARGUMENT;
        XrtManagedHeader *made = NULL;
        status = xrt_host_file_standard(binding, xr_rbc_signed(input->bits), &made);
        return rbc_value_store_owner(activation, home->first_owner, status, made);
    }
    if (open) {
        const XrtStringBacking *path = NULL;
        status = rbc_value_string_borrow(activation, access.source, &path);
        if (path_class) {
            if (status != XRT_MANAGED_OK) return status;
            if (!xrt_backing_string_matches((const XrtManagedHeader *)path)) return XRT_MANAGED_ARGUMENT;
            XrtManagedHeader *made = NULL;
            if (xr_native_host_shape(access.index) == XR_NATIVE_HOST_FILE_STAT) {
                XrtHostStatResult stat = xrt_host_stat_result(binding, (const XrtManagedHeader *)path, source, &made);
                /* Leave the guest with the query failure before close-only drain can run. */
                if (stat.host != XR_OS_IO_OK) return rbc_host_file_failure(stat.host, source);
                return rbc_value_store_nullable(activation, home, stat.managed, made);
            }
            XrtHostFileOpen result = xrt_host_file_open_current(binding, path, false, false, source, &made);
            if (result.managed == XRT_MANAGED_OK && result.host != XR_OS_IO_OK)
                return rbc_host_file_failure(result.host, source);
            return rbc_value_store_nullable(activation, home, result.managed, made);
        }
        XrRbcRegister *append = rbc_value_register(stack, activation, access.other);
        if (!append || append->bits > 1) return XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK) {
            XrtManagedHeader *made = NULL;
            XrtHostFileOpen result = xrt_host_file_open_current(binding, path, true, append->bits != 0, source, &made);
            if (result.managed == XRT_MANAGED_OK && result.host != XR_OS_IO_OK)
                return rbc_host_file_failure(result.host, source);
            status = rbc_value_store_nullable(activation, home, result.managed, made);
        }
    } else {
        const XrtManagedHeader *file = NULL;
        status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), home, &file);
        if (status != XRT_MANAGED_OK) return status;
        if (access.operation == XR_RBC_VALUE_HOST_FILE_READ)
            return rbc_value_host_file_read(stack, activation, access, binding, file, source);
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!output) return XRT_MANAGED_ARGUMENT;
        if (access.operation == XR_RBC_VALUE_HOST_FILE_WRITE)
            return rbc_value_host_file_write(stack, activation, access, binding, file, output, source);
        if (access.operation == XR_RBC_VALUE_HOST_FILE_FLUSH) {
            bool flushed;
            XrOsIoStatus io = xrt_host_file_flush(binding, file, &flushed, source);
            if (io != XR_OS_IO_OK) return rbc_host_file_failure(io, source);
            output->bits = flushed;
            return XRT_MANAGED_OK;
        }
        bool closed;
        status = xrt_host_file_close(binding, file, &closed);
        if (status == XRT_MANAGED_OK) output->bits = closed;
    }
    return status;
}
#include "xrbc_value_inline_execute.inc.c"
#include "xrbc_value_array_execute.inc.c"
#include "xrbc_value_cell_execute.inc.c"
#include "xrbc_value_slice_execute.inc.c"
static uint32_t rbc_value_source(const XrRbcModule *module, const XrRbcStack *stack, size_t pc) {
    const XrRbcFunction *function = &module->functions[stack->frames[stack->depth - 1].function];
    return function->source_ids ? function->source_ids[pc - 1] : 0;
}

#include "xrbc_value_map_execute.inc.c"
#include "xrbc_value_set_execute.inc.c"
#include "xrbc_value_callable_factory.inc.c"
#include "xrbc_value_callable_state.inc.c"
static XrtManagedStatus rbc_value_display(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    RbcValuePayload payload;
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.source),&payload);
    if (status != XRT_MANAGED_OK) return status;
    const XrLirValueHome *result = rbc_value_home(activation->code, access.result);
    const XrLirValueHome *home = rbc_value_home(activation->code, access.source);
    const XrtValueImage *image = activation->image;
    const XrtValueImageType *row = home && home->type ? &image->types[home->type - 1] : NULL;
    XrtManagedHeader *made = NULL;
    if (row && row->kind == XRT_VALUE_SUM) {
        const XrtValuePlan *plan = NULL;
        status = rbc_value_image_plan(module, stack, home->type, &plan);
        if (status == XRT_MANAGED_OK)
            status = xrt_json_display_create(image, home->type, plan, payload.address, &made);
    } else {
        const XrtBackingTypes *types = NULL;
        status = xrt_native_values_backings(xrt_value_root_current(source), &types);
        if (status == XRT_MANAGED_OK) {
            if (row && row->kind == XRT_VALUE_TUPLE)
                status = xrt_string_backing_tuple_display_create(types, image, home->type, payload.address, &made);
            else status = xrt_string_backing_pod_display_create(types, &activation->code->displays[access.index],
                payload.address, &made);
        }
    }
    return rbc_value_store_owner(activation, result->first_owner, status, made);
}
static XrtManagedStatus rbc_select_arm(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, uint32_t value, XrtChannelI64SelectArm *arm) {
    const XrtValueImage *image = activation->image;
    const XrLirValueHome *home = rbc_value_home(activation->code, value);
    RbcValueOrigin origin = rbc_value_origin(activation, value);
    if (!origin.activation || !home || !rbc_select_arm_kind(image, home->type, &arm->kind))
        return XRT_MANAGED_ARGUMENT;
    if (arm->kind == XRT_SELECT_I64_RECEIVE || arm->kind == XRT_SELECT_STRING_RECEIVE) {
        const XrtManagedHeader *endpoint = NULL;
        XrtManagedStatus status = rbc_value_borrow_header(origin, rbc_value_home(origin.activation->code, origin.value), &endpoint);
        arm->endpoint = (XrtManagedHeader *)endpoint;
        return status;
    }
    RbcValuePayload payload;
    XrtManagedStatus status = rbc_value_payload(module, stack, origin, &payload);
    if (status != XRT_MANAGED_OK) return status;
    const XrtValueImageSlot *fields = image->slots + image->types[home->type - 1].first_field;
    memcpy(&arm->endpoint, payload.address + fields[0].offset, sizeof(arm->endpoint));
    if (arm->kind == XRT_SELECT_STRING_SEND)
        memcpy(&arm->text, payload.address + fields[1].offset, sizeof(arm->text));
    else if (arm->kind == XRT_SELECT_I64_SEND)
        memcpy(&arm->value, payload.address + fields[1].offset, sizeof(arm->value));
    return XRT_MANAGED_OK;
}
static XrtManagedStatus rbc_channel_select(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    /* Acquire the complete destination before committing a queue operation.
     * A resume uses only its token: a notification can race another receiver
     * and park the same selection again against its original deadline. */
    RbcValuePayload out;
    XrtManagedStatus status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access.result}, &out);
    if (status != XRT_MANAGED_OK) return status;
    uint32_t count = access.count - (access.index == XRT_SELECT_I64_AFTER);
    XrtChannelI64SelectResult answer;
    if (stack->selection.ready) answer = xrt_native_channel_i64_select_resume(&stack->selection, source);
    else {
        XrtChannelI64SelectArm local[8] = {0};
        bool large = count > sizeof(local) / sizeof(local[0]);
        XrtChannelI64SelectArm *arms = large ? xrt_native_channel_i64_select_arms_new(count, source) : local;
        if (!arms) return XRT_MANAGED_OK;
        const uint32_t *args = activation->code->arguments + access.first;
        for (uint32_t i = 0; status == XRT_MANAGED_OK && i < count; ++i) {
            arms[i] = (XrtChannelI64SelectArm){0};
            status = rbc_select_arm(module, stack, activation, args[i], &arms[i]);
        }
        int64_t timeout = 0;
        if (access.index == XRT_SELECT_I64_AFTER)
            memcpy(&timeout, &rbc_value_register(stack, activation, args[count])->bits, sizeof(timeout));
        if (status != XRT_MANAGED_OK) {
            if (large) xrt_native_channel_i64_select_arms_drop(arms, count);
            return status;
        }
        XrtChannelI64Fallback fallback = (XrtChannelI64Fallback)access.index;
        /* The caller reads a failure from the status. */
        answer = large ?
            xrt_native_channel_i64_select_begin_owned_status(arms, count, fallback, timeout, &stack->selection, source) :
            xrt_native_channel_i64_select_begin_status(arms, count, fallback, timeout, &stack->selection, source);
    }
    if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
    if (stack->selection.ready) {
        stack->scheduler = xrt_execution_tasks();
        stack->task_wait = stack->selection.ready;
        stack->task_wait_source = source;
        return XRT_MANAGED_OK;
    }
    const XrtValueImage *image = activation->image;
    const XrtValueImageType *tuple = &image->types[rbc_value_home(activation->code, access.result)->type - 1];
    const XrtValueImageSlot *fields = image->slots + tuple->first_field;
    int64_t winner = answer.arm;
    memset(out.address, 0, out.size);
    memcpy(out.address + fields[0].offset, &winner, sizeof(winner));
    if (answer.received) {
        const XrtValueImageSlot *field = &fields[answer.arm + 1];
        const XrtValueImageType *option = &image->types[field->type - 1];
        uint8_t *value = out.address + field->offset;
        value[option->nullable_tag] = 1;
        if (image->types[option->nullable_element-1].kind == XRT_VALUE_STRING)
            memcpy(value + option->nullable_payload, &answer.text, sizeof(answer.text));
        else memcpy(value + option->nullable_payload, &answer.value, sizeof(answer.value));
    }
    return XRT_MANAGED_OK;
}
static bool rbc_channel_string_block(XrRbcStack *stack, XrtManagedHeader *endpoint, bool send,
    XrtManagedHeader *value, XrtChannelStringResult *answer, uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (stack->channel_wait.ready) {
        *answer = xrt_native_channel_string_finish_status(&stack->channel_wait, source);
        return exec->status == XRT_STATUS_OK;
    } else {
        *answer=xrt_channel_string_begin(exec,xrt_execution_tasks(),endpoint,send,value,&stack->channel_wait,source);
        if (exec->status != XRT_STATUS_OK) return false;
        if (stack->channel_wait.ready) {
            stack->scheduler=xrt_execution_tasks();
            stack->task_wait=stack->channel_wait.ready;
            stack->task_wait_source=source;
            return false;
        }
    }
    return true;
}

static XrtManagedStatus rbc_checked_string_recv(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, XrtManagedHeader *endpoint,
    uint32_t source) {
    XrtChannelStringResult answer;
    bool failed;
    if (stack->guarded_wait) {
        failed = access.index ? xrt_native_channel_string_recv_timeout_guard_resume(&stack->channel_wait,
            stack->guarded_dependency, &answer, &activation->send_failure, source) :
            xrt_native_channel_string_recv_guard_resume(&stack->channel_wait, stack->guarded_dependency,
                &answer, &activation->send_failure, source);
        stack->guarded_wait = stack->resuming_wait = false;
        stack->guarded_dependency = (XrtTaskResult){0};
    } else {
        if (access.index) {
            int64_t duration = xr_rbc_signed(rbc_value_register(stack, activation, access.index)->bits);
            failed = xrt_native_channel_string_recv_timeout_guard(endpoint, duration, &stack->channel_wait, &answer,
                &activation->send_failure, source);
        } else failed = xrt_native_channel_string_recv_guard(endpoint, &stack->channel_wait, &answer,
            &activation->send_failure, source);
        if (stack->channel_wait.ready) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->channel_wait.ready;
            stack->task_wait_source = source;
            stack->guarded_wait = true;
            return XRT_MANAGED_OK;
        }
    }
    if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
    const XrRbcFrame *frame = &stack->frames[activation->depth - 1];
    stack->slots[frame->base + access.window].bits = failed;
    if (failed) return XRT_MANAGED_OK;
    RbcValuePayload output;
    XrtManagedStatus status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access.result}, &output);
    if (status != XRT_MANAGED_OK) {
        xrt_managed_drop(answer.value);
        return status;
    }
    const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
    const XrtValueImageType *sum = &activation->image->types[home->type - 1];
    memset(output.address, 0, sum->size);
    output.address[sum->sum_tag] = (uint8_t)answer.tag;
    if (!answer.tag) {
        uint8_t *payload = output.address + activation->image->slots[sum->first_field].offset;
        memcpy(payload, &answer.value, sizeof(answer.value));
    }
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_channel_step(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,uint32_t source) {
    const XrLirValueHome *result=access.result ? rbc_value_home(activation->code,access.result) : NULL;
    if (access.operation==XR_RBC_VALUE_CHANNEL_NEW || access.operation==XR_RBC_VALUE_CHECKED_CHANNEL_NEW) {
        int64_t capacity;
        memcpy(&capacity,&rbc_value_register(stack,activation,access.source)->bits,sizeof(capacity));
        const XrtValueImageType *pair=&activation->image->types[result->type-1];
        uint32_t sender=activation->image->slots[pair->first_field].type;
        XrtValueKind element = xrt_value_channel_element(activation->image->types[sender - 1].kind, true);
        XrtManagedHeader *ends[2] = {0};
        XrtManagedStatus status = XRT_MANAGED_OK;
        if (access.operation == XR_RBC_VALUE_CHECKED_CHANNEL_NEW)
            status = xrt_native_channel_new_checked(capacity, element, source, &ends[0], &ends[1]);
        else {
            xrt_native_channel_new(capacity, element, &ends[0], &ends[1], source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
        }
        XrtManagedStatus stored = rbc_value_store_owner(activation, result->first_owner, status, ends[0]);
        if (stored == XRT_MANAGED_OK) stored = rbc_value_store_owner(activation, result->first_owner + 1, XRT_MANAGED_OK, ends[1]);
        else xrt_managed_drop(ends[1]);
        if (access.operation != XR_RBC_VALUE_CHECKED_CHANNEL_NEW) return stored;
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = (uint64_t)stored;
        return XRT_MANAGED_OK;
    }
    RbcValueOrigin origin=rbc_value_origin(activation,access.source);
    if (!origin.activation) return XRT_MANAGED_ARGUMENT;
    const XrtManagedHeader *borrowed=NULL;
    XrtManagedStatus status=rbc_value_borrow_header(origin,rbc_value_home(origin.activation->code,origin.value),&borrowed);
    if (status!=XRT_MANAGED_OK) return status;
    XrtManagedHeader *endpoint=(XrtManagedHeader *)borrowed;
    XrtValueKind kind=rbc_value_kind(module,activation->code,access.source);
    switch (access.operation) {
    case XR_RBC_VALUE_CHECKED_STRING_RECV:
        return rbc_checked_string_recv(module, stack, activation, access, endpoint, source);
    case XR_RBC_VALUE_CHANNEL_RECV_OR: {
        int64_t value = 0;
        XrtChannelResult outcome;
        if (!rbc_channel_i64_block(stack,endpoint,false,&value,&outcome,source)) return XRT_MANAGED_OK;
        rbc_value_register(stack,activation,access.result)->bits = outcome == XRT_CHANNEL_VALUE ?
            (uint64_t)value : rbc_value_register(stack,activation,access.other)->bits;
        return XRT_MANAGED_OK;
    }
    case XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD: case XR_RBC_VALUE_CHANNEL_SEND_GUARD: {
        bool failed;
        bool text = kind == XRT_VALUE_SENDER_STRING || kind == XRT_VALUE_RECEIVER_STRING;
        if (stack->guarded_wait) {
            failed = text ? xrt_native_channel_string_send_guard_resume(&stack->channel_wait, stack->guarded_dependency,
                &activation->send_failure, source) : xrt_native_channel_i64_send_guard_resume(&stack->channel_wait,
                stack->guarded_dependency, &activation->send_failure, source);
            stack->guarded_wait = stack->resuming_wait = false;
            stack->guarded_dependency = (XrtTaskResult){0};
        } else {
            if (access.operation == XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD) {
                failed = text ? xrt_native_channel_string_recv_discard_guard(endpoint, &stack->channel_wait,
                    &activation->send_failure, source) : xrt_native_channel_i64_recv_discard_guard(endpoint,
                    &stack->channel_wait, &activation->send_failure, source);
            } else if (text) {
                const XrtStringBacking *value = NULL;
                status = rbc_value_string_borrow(activation, access.other, &value);
                if (status != XRT_MANAGED_OK) return status;
                failed = xrt_native_channel_string_send_guard(endpoint, (XrtManagedHeader *)value,
                    &stack->channel_wait, &activation->send_failure, source);
            } else {
                int64_t value = xr_rbc_signed(rbc_value_register(stack,activation,access.other)->bits);
                failed = xrt_native_channel_i64_send_guard(endpoint,value,&stack->channel_wait,&activation->send_failure,source);
            }
            if (stack->channel_wait.ready) {
                stack->scheduler = xrt_execution_tasks();
                stack->task_wait = stack->channel_wait.ready;
                stack->task_wait_source = source;
                stack->guarded_wait = true;
                return XRT_MANAGED_OK;
            }
        }
        if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
        rbc_value_register(stack,activation,access.result)->bits = failed;
        return XRT_MANAGED_OK;
    }
    case XR_RBC_VALUE_CHANNEL_SEND: {
        if (kind==XRT_VALUE_SENDER_STRING) {
            const XrtStringBacking *value=NULL;
            status=rbc_value_string_borrow(activation,access.other,&value);
            if (status!=XRT_MANAGED_OK) return status;
            XrtChannelStringResult answer;
            if (!rbc_channel_string_block(stack,endpoint,true,(XrtManagedHeader *)value,&answer,source)) return XRT_MANAGED_OK;
            rbc_value_register(stack,activation,access.result)->bits=0;
            return XRT_MANAGED_OK;
        }
        int64_t value;
        memcpy(&value,&rbc_value_register(stack,activation,access.other)->bits,sizeof(value));
        XrtChannelResult outcome;
        if (!rbc_channel_i64_block(stack,endpoint,true,&value,&outcome,source)) return XRT_MANAGED_OK;
        if (outcome!=XRT_CHANNEL_SENT) return XRT_MANAGED_ARGUMENT;
        rbc_value_register(stack,activation,access.result)->bits=0;
        return XRT_MANAGED_OK;
    }
    case XR_RBC_VALUE_CHANNEL_CLOSE:
        xrt_native_channel_close(endpoint,source); return XRT_MANAGED_OK;
    case XR_RBC_VALUE_CHANNEL_CAPACITY:
    case XR_RBC_VALUE_CHANNEL_IS_CLOSED: {
        uint64_t value = access.operation == XR_RBC_VALUE_CHANNEL_CAPACITY ?
            (uint64_t)xrt_native_channel_capacity(endpoint,source) : (uint64_t)xrt_native_channel_is_closed(endpoint,source);
        if (xrt_exec_current()->status == XRT_STATUS_OK) rbc_value_register(stack,activation,access.result)->bits = value;
        return XRT_MANAGED_OK;
    }
    default: break;
    }
    /* Resolve the complete destination, including managed variant storage, before
     * the queue operation commits so no later allocation can lose a message. */
    const XrtValueImageType *sum=&activation->image->types[result->type-1];
    RbcValuePayload out={0};
    status=rbc_value_payload(module,stack,(RbcValueOrigin){activation,access.result},&out);
    if (status!=XRT_MANAGED_OK) return status;
    int64_t number=0;
    XrtManagedHeader *managed_value=NULL;
    uint32_t tag;
    bool receive=access.operation==XR_RBC_VALUE_CHANNEL_RECV || access.operation==XR_RBC_VALUE_CHANNEL_TRY_RECV ||
        access.operation==XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT;
    bool timed=access.operation==XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT || access.operation==XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT;
    XrtValueKind element = xrt_value_channel_element(kind, !receive);
    bool text = element == XRT_VALUE_STRING;
    if (element == XRT_VALUE_ARRAY_U8) {
        if (access.operation == XR_RBC_VALUE_CHANNEL_RECV) {
            XrtScheduler *scheduler = xrt_execution_tasks();
            XrtChannelArrayU8Result answer = xrt_channel_array_u8_recv_step(xrt_exec_current(), scheduler, endpoint,
                &stack->channel_wait, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
            if (stack->channel_wait.ready) {
                stack->scheduler = scheduler;
                stack->task_wait = stack->channel_wait.ready;
                stack->task_wait_source = source;
                return XRT_MANAGED_OK;
            }
            tag = answer.tag;
            managed_value = answer.value;
        } else if (receive) tag = xrt_native_channel_array_u8_try_recv(endpoint, &managed_value, source);
        else {
            RbcValueOrigin message = rbc_value_origin(activation, access.other);
            const XrtManagedHeader *value = NULL;
            if (!message.activation) return XRT_MANAGED_ARGUMENT;
            status = rbc_value_borrow_header(message, rbc_value_home(message.activation->code, message.value), &value);
            if (status != XRT_MANAGED_OK) return status;
            tag = xrt_native_channel_array_u8_try_send(endpoint, (XrtManagedHeader *)value, source);
        }
    } else if (timed) {
        int64_t ms;
        memcpy(&ms,&rbc_value_register(stack,activation,receive ? access.other : access.index)->bits,sizeof(ms));
        if (text) {
            XrtChannelStringResult answer;
            if (stack->channel_wait.ready) answer=xrt_native_channel_string_timed_finish_status(&stack->channel_wait,source);
            else if (receive) answer=xrt_native_channel_string_recv_timeout_begin_status(endpoint,ms,&stack->channel_wait,source);
            else {
                const XrtStringBacking *message=NULL;
                status=rbc_value_string_borrow(activation,access.other,&message);
                if (status!=XRT_MANAGED_OK) return status;
                answer=xrt_native_channel_string_send_timeout_begin_status(endpoint,(XrtManagedHeader *)message,ms,&stack->channel_wait,source);
            }
            tag=answer.tag;
            managed_value=answer.value;
        } else {
            XrtChannelI64Result answer;
            if (stack->channel_wait.ready) answer=xrt_native_channel_i64_timed_finish_status(&stack->channel_wait,source);
            else if (receive) answer=xrt_native_channel_i64_recv_timeout_begin_status(endpoint,ms,&stack->channel_wait,source);
            else {
                int64_t message;
                memcpy(&message,&rbc_value_register(stack,activation,access.other)->bits,sizeof(message));
                answer=xrt_native_channel_i64_send_timeout_begin_status(endpoint,message,ms,&stack->channel_wait,source);
            }
            tag=answer.tag;
            number=answer.value;
        }
        if (stack->channel_wait.ready) {
            stack->scheduler=xrt_execution_tasks();
            stack->task_wait=stack->channel_wait.ready;
            stack->task_wait_source=source;
            return XRT_MANAGED_OK;
        }
    } else if (kind==XRT_VALUE_RECEIVER_STRING) {
        XrtChannelStringResult answer={0};
        if (access.operation==XR_RBC_VALUE_CHANNEL_RECV) {
            if (!rbc_channel_string_block(stack,endpoint,false,NULL,&answer,source)) return XRT_MANAGED_OK;
        } else answer.tag=xrt_native_channel_string_try_recv(endpoint,&answer.value,source);
        tag=answer.tag;
        managed_value=answer.value;
    } else if (kind==XRT_VALUE_SENDER_STRING) {
        const XrtStringBacking *message=NULL;
        status=rbc_value_string_borrow(activation,access.other,&message);
        if (status!=XRT_MANAGED_OK) return status;
        tag=xrt_native_channel_string_try_send(endpoint,(XrtManagedHeader *)message,source);
    } else if (access.operation==XR_RBC_VALUE_CHANNEL_RECV) {
        XrtChannelResult outcome;
        if (!rbc_channel_i64_block(stack,endpoint,false,&number,&outcome,source)) return XRT_MANAGED_OK;
        if (outcome!=XRT_CHANNEL_VALUE && outcome!=XRT_CHANNEL_CLOSED) return XRT_MANAGED_ARGUMENT;
        tag=outcome==XRT_CHANNEL_VALUE ? 0u : 3u;
    } else if (receive)
        tag=xrt_native_channel_i64_try_recv(endpoint,&number,source);
    else {
        memcpy(&number,&rbc_value_register(stack,activation,access.other)->bits,sizeof(number));
        tag=xrt_native_channel_i64_try_send(endpoint,number,source);
    }
    /* A failed receive has no sum payload and publishes no result owner. */
    if (xrt_exec_current()->status != XRT_STATUS_OK) return XRT_MANAGED_OK;
    memset(out.address,0,sum->size);
    out.address[sum->sum_tag]=(uint8_t)tag;
    if (receive && !tag) {
        uint8_t *payload=out.address+activation->image->slots[sum->first_field].offset;
        if (text || element == XRT_VALUE_ARRAY_U8) memcpy(payload,&managed_value,sizeof(managed_value));
        else memcpy(payload,&number,sizeof(number));
    }
    return XRT_MANAGED_OK;
}

/* A new Iterator binds its generator's scalar arguments; the pulls borrow
 * the Iterator and drive the producer on this thread. */
/* True when the operation failed and left its failure pending. */
static bool rbc_value_iterator(XrRbcStack *stack, RbcValueActivation *activation, XrRbcValueAccess access,
    uint32_t source) {
    XrtExec *exec = xrt_exec_current();
    if (access.operation == XR_RBC_VALUE_STRING_RUNES) {
        const XrtStringBacking *text = NULL;
        XrtManagedStatus status = rbc_value_string_borrow(activation, access.source, &text);
        if (status != XRT_MANAGED_OK) return xrt_fail_managed(exec, status, source) != XRT_STATUS_OK;
        XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
            rbc_value_home(activation->code, access.result)->first_owner);
        XR_CHECK(home, "a rune Iterator lands in a frame home");
        XrtManagedHeader *iterator = xrt_native_iterator_rune_new(text, source);
        if (exec->status != XRT_STATUS_OK) return true;
        xrt_managed_home_store(home, iterator);
        return false;
    }
    if (access.operation == XR_RBC_VALUE_GENERATOR_NEW) return rbc_generator_construct(stack, activation, access, source);
    RbcValueOrigin origin = rbc_value_origin(activation,access.source);
    const XrtManagedHeader *borrowed = NULL;
    XrtManagedStatus status = origin.activation ?
        rbc_value_borrow_header(origin,rbc_value_home(origin.activation->code,origin.value),&borrowed) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) return xrt_fail_managed(exec, status, source) != XRT_STATUS_OK;
    XrtManagedHeader *iterator = (XrtManagedHeader *)borrowed;
    bool rune = activation->image->types[rbc_value_home(activation->code, access.source)->type - 1].kind ==
        XRT_VALUE_ITERATOR_RUNE;
    uint64_t bits;
    switch (access.operation) {
    case XR_RBC_VALUE_ITERATOR_CLOSE:
        if (rune) xrt_native_iterator_rune_close(iterator, source);
        else xrt_native_iterator_i64_close(iterator, source);
        return false;
    case XR_RBC_VALUE_ITERATOR_HAS_NEXT:
        bits = rune ? xrt_native_iterator_rune_has_next(iterator, source) :
            xrt_native_iterator_i64_has_next(iterator, source);
        break;
    case XR_RBC_VALUE_ITERATOR_NTH: {
        int64_t index;
        memcpy(&index, &rbc_value_register(stack, activation, access.other)->bits, sizeof(index));
        bits = rune ? xrt_native_iterator_rune_nth(iterator, index, source) :
            (uint64_t)xrt_native_iterator_i64_nth(iterator, index, source);
        break;
    }
    default:
        bits = rune ? xrt_native_iterator_rune_next(iterator, source) :
            (uint64_t)xrt_native_iterator_i64_next(iterator, source);
        break;
    }
    if (exec->status != XRT_STATUS_OK) return true;
    /* The producer ran on its own stack; this activation's registers stay put. */
    rbc_value_register(stack,activation,access.result)->bits = bits;
    return false;
}

static XrtManagedStatus rbc_value_stream_source(RbcValueActivation *activation, uint32_t value, XrtManagedHeader **out) {
    RbcValueOrigin origin = rbc_value_origin(activation, value);
    const XrtManagedHeader *borrowed = NULL;
    XrtManagedStatus status = origin.activation ?
        rbc_value_borrow_header(origin, rbc_value_home(origin.activation->code, origin.value), &borrowed) : XRT_MANAGED_ARGUMENT;
    if (status == XRT_MANAGED_OK) *out = (XrtManagedHeader *)borrowed;
    return status;
}
/* The runtime starts the pumps; the sources stay borrowed by this frame. */
static XrtManagedStatus rbc_value_stream(XrRbcStack *stack, RbcValueActivation *activation, XrRbcValueAccess access,
    uint32_t source) {
    XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
        rbc_value_home(activation->code, access.result)->first_owner);
    XR_CHECK(home, "a stream receiver lands in a frame home");
    XrtManagedHeader *made;
    if (access.operation == XR_RBC_VALUE_CHANNEL_PRODUCE) {
        int64_t capacity;
        memcpy(&capacity, &rbc_value_register(stack, activation, access.source)->bits, sizeof(capacity));
        XrtManagedHeader *iterator = NULL;
        XrtManagedStatus status = rbc_value_stream_source(activation, access.other, &iterator);
        if (status != XRT_MANAGED_OK) return status;
        made = xrt_native_channel_produce_i64(capacity, iterator, source);
    } else {
        XrtManagedHeader *receivers[XRT_STREAM_SOURCES];
        if (!access.count || access.count > XRT_STREAM_SOURCES) return XRT_MANAGED_ARGUMENT;
        const uint32_t *values = rbc_value_arguments(activation->code, access);
        for (uint32_t p = 0; p < access.count; ++p) {
            XrtManagedStatus status = rbc_value_stream_source(activation, values[p], &receivers[p]);
            if (status != XRT_MANAGED_OK) return status;
        }
        made = xrt_native_channel_merge_i64(receivers, access.count, source);
    }
    if (xrt_exec_current()->status == XRT_STATUS_OK) xrt_managed_home_store(home, made);
    return XRT_MANAGED_OK;
}

static XrtManagedStatus rbc_value_atomic(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, uint32_t source) {
    bool create = access.operation == XR_RBC_VALUE_ATOMIC_NEW;
    XrtValueKind kind = rbc_value_kind(module, activation->code, create ? access.result : access.source);
    bool flag = kind == XRT_VALUE_ATOMIC_BOOL;
    uint32_t operand = create ? access.source : access.other;
    uint64_t bits = operand ? rbc_value_register(stack,activation,operand)->bits : 0;
    if (flag && bits > 1) return XRT_MANAGED_ARGUMENT;
    int64_t value;
    memcpy(&value,&bits,sizeof(value));
    if (create) {
        XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
            rbc_value_home(activation->code,access.result)->first_owner);
        if (!home) return XRT_MANAGED_ARGUMENT;
        XrtManagedHeader *cell = kind == XRT_VALUE_ATOMIC_F64 ? xrt_native_atomic_f64_new(bits,source) :
            flag ? xrt_native_atomic_bool_new(bits != 0,source) : xrt_native_atomic_i64_new(value,source);
        if (xrt_exec_current()->status == XRT_STATUS_OK) xrt_managed_home_store(home, cell);
        return XRT_MANAGED_OK;
    }
    RbcValueOrigin origin = rbc_value_origin(activation,access.source);
    const XrtManagedHeader *borrowed = NULL;
    XrtManagedStatus status = origin.activation ?
        rbc_value_borrow_header(origin,rbc_value_home(origin.activation->code,origin.value),&borrowed) : XRT_MANAGED_ARGUMENT;
    if (status != XRT_MANAGED_OK) return status;
    XrtManagedHeader *cell = (XrtManagedHeader *)borrowed;
    if (access.operation == XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE) {
        const XrtValueImageType *tuple = &activation->image->types[rbc_value_home(activation->code,access.result)->type - 1];
        const XrtValueImageSlot *fields = activation->image->slots + tuple->first_field;
        RbcValuePayload output;
        status = rbc_value_payload(module,stack,(RbcValueOrigin){activation,access.result},&output);
        if (status != XRT_MANAGED_OK) return status;
        if (!output.address || output.size != tuple->size) return XRT_MANAGED_ARGUMENT;
        uint32_t desired = activation->code->arguments[access.first];
        bool ok = xrt_native_atomic_compare_exchange(cell,kind,&bits,rbc_value_register(stack,activation,desired)->bits,access.index,source);
        memset(output.address,0,output.size);
        if (flag) output.address[fields[0].offset] = bits != 0;
        else memcpy(output.address + fields[0].offset,&bits,sizeof(bits));
        output.address[fields[1].offset] = ok;
        return XRT_MANAGED_OK;
    }
    uint64_t previous = 0;
    switch (access.operation) {
    case XR_RBC_VALUE_ATOMIC_STORE:
        if (kind == XRT_VALUE_ATOMIC_F64) xrt_native_atomic_f64_store(cell,bits,access.index,source);
        else if (flag) xrt_native_atomic_bool_store(cell,bits != 0,access.index,source);
        else xrt_native_atomic_i64_store(cell,value,access.index,source);
        break;
    case XR_RBC_VALUE_ATOMIC_LOAD:
        previous = kind == XRT_VALUE_ATOMIC_F64 ? xrt_native_atomic_f64_load(cell,access.index,source) :
            flag ? (uint64_t)xrt_native_atomic_bool_load(cell,access.index,source) :
            (uint64_t)xrt_native_atomic_i64_load(cell,access.index,source);
        break;
    case XR_RBC_VALUE_ATOMIC_TOGGLE: previous = xrt_native_atomic_bool_toggle(cell,access.index,source); break;
    default:
        if (kind == XRT_VALUE_ATOMIC_F64) {
            if (access.operation == XR_RBC_VALUE_ATOMIC_SWAP) previous = xrt_native_atomic_f64_swap(cell,bits,access.index,source);
            else {
                if (!activation->atomic_retry) activation->atomic_observed = xrt_native_atomic_f64_load(cell,XR_ORDER_RELAXED,source);
                activation->atomic_retry = !xrt_native_atomic_f64_attempt(cell,&activation->atomic_observed,bits,
                    access.operation == XR_RBC_VALUE_ATOMIC_FETCH_SUB,access.index,source);
                if (activation->atomic_retry) return XRT_MANAGED_OK;
                previous = activation->atomic_observed;
            }
        } else if (flag) previous = xrt_native_atomic_bool_swap(cell,bits != 0,access.index,source);
        else {
            XrtAtomicI64Rmw op = access.operation == XR_RBC_VALUE_ATOMIC_FETCH_ADD ? XRT_ATOMIC_I64_ADD :
                access.operation == XR_RBC_VALUE_ATOMIC_FETCH_SUB ? XRT_ATOMIC_I64_SUB : XRT_ATOMIC_I64_EXCHANGE;
            previous = (uint64_t)xrt_native_atomic_i64_rmw(cell,value,op,access.index,source);
        }
    }
    if (access.result) rbc_value_register(stack,activation,access.result)->bits = previous;
    return XRT_MANAGED_OK;
}

static XrRbcStatus rbc_typed_timeout_write(const XrRbcModule *module,XrRbcStack *stack,
    RbcValueActivation *activation,XrRbcValueAccess access,XrtTaskResult result,uint32_t source) {
    const XrLirValueHome *home=rbc_value_home(activation->code,access.result);
    size_t failed_at=0;
    XrtValueImageSlot business={0};
    uint32_t type=rbc_typed_timeout_shape(activation->image,home->type,access.index,&failed_at,&business);
    if (!type) return XR_RBC_INVALID;
    const XrtValueImageType *error=&activation->image->types[type-1];
    XrtTaskHandle observation=stack->timeout_wait;
    stack->timeout_wait=0;
    uint32_t ordinal=0;
    unsigned outcome=xrt_native_task_timeout_error_finish(observation,result,error->variant_count,&ordinal,source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    RbcValuePayload output={0};
    XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.result),&output);
    if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    if (!output.address || output.lanes || output.size!=activation->image->types[home->type-1].size)
        return XR_RBC_INVALID;
    memset(output.address,0,output.size);
    output.address[0]=(uint8_t)(outcome==XRT_TASK_TIMEOUT_EXPIRED ? 1-access.index : access.index);
    output.address[failed_at]=outcome!=XRT_TASK_TIMEOUT_VALUE;
    if (outcome==XRT_TASK_TIMEOUT_ERROR) rbc_task_error_tag(output.address+business.offset,error->sum_tag_size,ordinal);
    return XR_RBC_OK;
}

static XrtTaskScope *rbc_scope_capture_group(const XrRbcStack *stack,
    const XrRbcValueCode *code, uint32_t value) {
    const RbcTaskGroup *group = stack->group;
    return group && group->checked && group->depth == stack->depth &&
        group->slot == code->locations[value].index ? group->handle : NULL;
}

static XrRbcStatus rbc_scope_capture_step(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, XrRbcValueAccess access, size_t pc, uint32_t source) {
    XrtTaskScope *group = rbc_scope_capture_group(stack,activation->code,access.source);
    if (!group) return XR_RBC_INVALID;
    XrtTaskResult result = {0};
    XrRbcFrame *frame = &stack->frames[activation->depth - 1];
    if (stack->guarded_wait) {
        result = stack->guarded_dependency;
        stack->guarded_dependency = (XrtTaskResult){0};
        stack->guarded_wait = stack->resuming_wait = false;
    } else {
        XrtTaskHandle task = xrt_native_scope_await_result(group,access.index,&result,source);
        if (task) {
            stack->task_wait = task;
            stack->task_wait_source = source;
            stack->guarded_wait = true;
            frame->pc = pc - 1;
            return XR_RBC_OK;
        }
    }
    if (rbc_value_scalar(activation->code,&module->functions[frame->function],access.result,XR_RBC_BITS)) {
        int64_t value;
        bool published = xrt_native_scope_finish_i64(group,access.index,result,&value,source);
        if (published) rbc_value_register(stack,activation,access.result)->bits = (uint64_t)value;
        stack->slots[frame->base + access.window].bits = !published;
        frame->pc = pc;
        return XR_RBC_OK;
    }
    const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
    const XrtValuePlan *plan = NULL;
    const XrtValueImageType *type = &activation->image->types[home->type - 1];
    if (result.kind == XRT_TASK_NULLABLE_CAPTURE && !result.failure) {
        XrtManagedStatus prepared = rbc_value_image_plan(module,stack,type->nullable_element,&plan);
        (void)xrt_native_scope_status(group,prepared,source);
    }
    XrtManagedHeader **previous = xrt_managed_frame_local_owner(&activation->frame_locations, home->first_owner);
    if (!previous) (void)xrt_native_scope_status(group, XRT_MANAGED_ARGUMENT, source);
    XrtManagedHeader *owner = NULL;
    bool published = xrt_native_scope_finish_capture_plan(group, access.index, result, plan, previous ? *previous : NULL,
        &owner, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    if (published) published = xrt_native_scope_status(group,
        rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, owner), source);
    stack->slots[frame->base + access.window].bits = !published;
    frame->pc = pc;
    return XR_RBC_OK;
}

/* Publish a host result staged in the value's temporary owner into its home.
 * Staging producers write the activation's own Frame, so the temporary sits
 * at its layout ordinal while the destination resolves as any local home. */
static XrtManagedStatus rbc_value_publish_leaf(RbcValueActivation *activation, uint32_t result) {
    XrtPlace destination;
    XrtManagedStatus status = rbc_value_place((RbcValueOrigin){activation, result}, 0, &destination);
    if (status != XRT_MANAGED_OK) return status;
    const XrLirValueHome *home = rbc_value_home(activation->code, result);
    if (!home || home->temporary_offset == SIZE_MAX ||
        home->temporary_first_owner >= activation->frame_locations.slot_count) return XRT_MANAGED_ARGUMENT;
    const XrtPlace temporary = {.frame = activation->frame, .slot = home->temporary_first_owner, .nulls = destination.nulls};
    return xrt_place_move_replace(destination, temporary, NULL);
}
static XR_NOINLINE XrRbcStatus xr_rbc_values_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc, uint32_t source) {
    RbcValueActivation *activation=stack->values ? stack->values->top : NULL;
    if ((!activation || activation->depth!=stack->depth) && stack->depth) {
        XrRbcFrame *frame = &stack->frames[stack->depth - 1];
        uint32_t function = (uint32_t)frame->function;
        const XrRbcValueCode *code = xr_rbc_module_value_code(module,function);
        if (!code || index >= code->access_count) return XR_RBC_INVALID;
        XrRbcValueAccess operation = code->accesses[index];
        /* An ordinary scalar call can enter a directory count. Only its
         * authenticated entry marker may establish the owning activation. */
        if (code->directory_frame_source &&
            (operation.operation != XR_RBC_VALUE_HOST_DIRECTORY_FRAME || source != code->directory_frame_source ||
             !pc || !rbc_directory_frame_entry(&module->functions[function],pc - 1))) return XR_RBC_INVALID;
        if (operation.operation == XR_RBC_VALUE_MANAGED_FAILURE)
            return rbc_value_report_managed_failure(stack,frame,code,operation,source);
        /* A Class clear is emitted into its owner's live activation. The
         * unwind operation must never try to create an activation itself. */
        if (operation.operation == XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR || operation.operation == XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE ||
            operation.operation == XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW ||
            operation.operation == XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP) return XR_RBC_INVALID;
        /* Only this failure chain can run with no typed activation. Its
         * original status and all cleanup operands fit the scalar banks. */
        if (operation.operation == XR_RBC_VALUE_CHECKED_ERROR &&
            rbc_value_checked_managed(code->accesses[operation.index].operation)) {
            if (rbc_value_checked_receive(stack,frame,code,operation) != XRT_MANAGED_OK) return XR_RBC_INVALID;
            frame->pc = pc;
            return XR_RBC_OK;
        }
        /* Building an activation refuses a pending failure: a handler whose
         * first typed operation takes its PanicInfo takes it first. */
        if (operation.operation == XR_RBC_VALUE_PANIC_TAKE)
            stack->panic_held = xrt_panic_take(xrt_exec_current());
        XrtManagedStatus preparation = XRT_MANAGED_OK;
        /* The receive guard publishes only the cancellation of an active wait.
         * Frame preparation still uses the ordinary activation failure path. */
        XrRbcStatus status = rbc_value_checked_managed(operation.operation) &&
            operation.operation != XR_RBC_VALUE_CHECKED_STRING_RECV ?
            rbc_values_prepare(module,stack,function,source,&preparation) :
            xr_rbc_values_begin(module,stack,function,source);
        if (status!=XR_RBC_OK) {
            if (stack->panic_held) xrt_managed_drop(stack->panic_held);
            stack->panic_held = NULL;
            return status;
        }
        if (preparation != XRT_MANAGED_OK) {
            frame = &stack->frames[stack->depth - 1];
            uint64_t fault = (uint64_t)preparation;
            if (operation.operation == XR_RBC_VALUE_CHECKED_PIPE_READ ||
                operation.operation == XR_RBC_VALUE_CHECKED_CAPTURE_NEW ||
                operation.operation == XR_RBC_VALUE_CHECKED_CAPTURE_BYTE ||
                operation.operation == XR_RBC_VALUE_CHECKED_PROCESS_WAIT ||
                operation.operation == XR_RBC_VALUE_CHECKED_CAPTURE_PUSH ||
                operation.operation == XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY ||
                (operation.operation == XR_RBC_VALUE_CHECKED_PIPE_OPEN &&
                 operation.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN)) {
                xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(preparation), source);
                fault = 1;
            }
            if (operation.operation == XR_RBC_VALUE_SCOPE_AWAIT_RESULT) {
                XrtTaskScope *group = rbc_scope_capture_group(stack,code,operation.source);
                if (!group) return XR_RBC_INVALID;
                (void)xrt_native_scope_status(group,preparation,source);
                fault = 1;
            }
            stack->slots[frame->base + operation.window].bits = fault;
            frame->pc = pc;
            return XR_RBC_OK;
        }
        activation=stack->values ? stack->values->top : NULL;
    }
    if (!activation || activation->depth!=stack->depth || index>=activation->code->access_count) return XR_RBC_INVALID;
    XrRbcValueAccess access=activation->code->accesses[index];
    if (!source && activation->code->strict_utf8 && activation->invoke_error && stack->depth > 1) {
        const XrRbcFrame *caller = &stack->frames[stack->depth - 2];
        const XrRbcFunction *owner = &module->functions[caller->function];
        if (owner->source_ids && caller->pc && caller->pc <= owner->source_id_count)
            source = owner->source_ids[caller->pc - 1];
    }
    if (rbc_value_binding_forward(activation, access)) {
        stack->frames[stack->depth-1].pc=pc+1;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_PARALLEL_PLAN_LIMIT) {
        stack->frames[stack->depth - 1].pc = pc;
        int64_t requested, limit;
        memcpy(&requested, &rbc_value_register(stack, activation, access.source)->bits, sizeof(requested));
        XrtManagedStatus status = xrt_sched_plan_limit(xrt_execution_tasks(), requested, &limit);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        memcpy(&rbc_value_register(stack, activation, access.result)->bits, &limit, sizeof(limit));
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_PARALLEL_PLAN_RANGE || access.operation == XR_RBC_VALUE_PARALLEL_PLAN_REDUCE) {
        stack->frames[stack->depth - 1].pc = pc;
        const uint32_t *args = activation->code->arguments + access.first;
        XrtManagedStatus status = access.operation == XR_RBC_VALUE_PARALLEL_PLAN_REDUCE ?
            rbc_parallel_plan_reduce(module, stack, activation, args, access.result, (XrPodScalar)access.index, source) :
            rbc_parallel_plan_range(module, stack, activation, args, access.result, source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_PARALLEL_PLAN_MAP || access.operation == XR_RBC_VALUE_PARALLEL_PLAN_MAP_INTO) {
        stack->frames[stack->depth - 1].pc = pc;
        const uint32_t *args = activation->code->arguments + access.first;
        XrtManagedStatus status = rbc_parallel_plan_map(module, stack, activation, args, access.result, source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_PARALLEL_MAP_INTO) {
        stack->frames[stack->depth - 1].pc = pc;
        const uint32_t *args = activation->code->arguments + access.first;
        XrtManagedStatus status = rbc_parallel_map_into(module, stack, activation, args, source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_PARALLEL_RANGE || access.operation == XR_RBC_VALUE_PARALLEL_MAP ||
        access.operation == XR_RBC_VALUE_PARALLEL_REDUCE) {
        stack->frames[stack->depth - 1].pc = pc;
        const uint32_t *args = activation->code->arguments + access.first;
        XrtManagedStatus status = access.operation == XR_RBC_VALUE_PARALLEL_REDUCE ?
            rbc_parallel_reduce(module, stack, activation, args, access.result, (XrPodScalar)access.index, source) :
            rbc_parallel_range(module, stack, activation, args, access.result, source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        return XR_RBC_OK;
    }
    if ((access.operation >= XR_RBC_VALUE_GENERATOR_NEW && access.operation <= XR_RBC_VALUE_ITERATOR_CLOSE) ||
        access.operation == XR_RBC_VALUE_ITERATOR_NTH || access.operation == XR_RBC_VALUE_STRING_RUNES) {
        stack->frames[stack->depth-1].pc = pc;
        if (access.operation != XR_RBC_VALUE_GENERATOR_YIELD) {
            return rbc_value_iterator(stack,activation,access,source) ? rbc_failure_pending : XR_RBC_OK;
        }
        if (!stack->generator || stack->depth != 1) return XR_RBC_INVALID;
        stack->generator_element = rbc_value_register(stack,activation,access.source)->bits;
        /* Only a release ends a parked body, and a release runs none of its
         * code, so every resumption continues it. */
        rbc_value_register(stack,activation,access.result)->bits = 0;
        return XR_RBC_GENERATOR_YIELD;
    }
    if (access.operation == XR_RBC_VALUE_CHANNEL_PRODUCE || access.operation == XR_RBC_VALUE_CHANNEL_MERGE) {
        XrtManagedStatus status = rbc_value_stream(stack,activation,access,source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        stack->frames[stack->depth-1].pc = pc;
        return XR_RBC_OK;
    }
    if (access.operation >= XR_RBC_VALUE_ATOMIC_NEW && access.operation <= XR_RBC_VALUE_ATOMIC_COMPARE_EXCHANGE) {
        XrtManagedStatus status = rbc_value_atomic(module,stack,activation,access,source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) {
            activation->atomic_retry = false;
            return rbc_failure_pending;
        }
        stack->frames[stack->depth-1].pc = activation->atomic_retry ? pc - 1 : pc;
        return XR_RBC_OK;
    }
    if ((access.operation>=XR_RBC_VALUE_CHANNEL_NEW && access.operation<=XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT) ||
        (access.operation == XR_RBC_VALUE_CHANNEL_SEND_GUARD || access.operation == XR_RBC_VALUE_CHANNEL_RECV_DISCARD_GUARD ||
            access.operation == XR_RBC_VALUE_CHECKED_CHANNEL_NEW || access.operation == XR_RBC_VALUE_CHECKED_STRING_RECV)) {
        if (access.operation == XR_RBC_VALUE_CHANNEL_SEND || access.operation == XR_RBC_VALUE_CHANNEL_RECV ||
            access.operation == XR_RBC_VALUE_CHANNEL_SELECT || access.operation == XR_RBC_VALUE_CHANNEL_RECV_OR ||
            access.operation == XR_RBC_VALUE_CHANNEL_SEND_TIMEOUT || access.operation == XR_RBC_VALUE_CHANNEL_RECV_TIMEOUT)
            if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
        XrtManagedStatus status=access.operation == XR_RBC_VALUE_CHANNEL_SELECT ?
            rbc_channel_select(module,stack,activation,access,source) : rbc_channel_step(module,stack,activation,access,source);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        stack->frames[stack->depth-1].pc=stack->task_wait ? pc-1 : pc;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_TASK_TIMEOUT_I64 || access.operation == XR_RBC_VALUE_TASK_TIMEOUT_ERROR) {
        XrRbcRegister *input = rbc_value_register(stack,activation,access.source);
        XrRbcRegister *duration = rbc_value_register(stack,activation,access.other);
        if (!input || !duration) return XR_RBC_INVALID;
        XrtTaskResult result = {0};
        if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
        if (!rbc_timeout_poll(stack,xr_rbc_task(input->bits),duration->bits,source,&result)) {
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            stack->frames[stack->depth-1].pc = pc - 1;
            return XR_RBC_OK;
        }
        if (access.operation==XR_RBC_VALUE_TASK_TIMEOUT_ERROR) {
            stack->frames[stack->depth-1].pc=pc;
            return rbc_typed_timeout_write(module,stack,activation,access,result,source);
        }
        XrtTaskHandle observation = stack->timeout_wait;
        stack->timeout_wait = 0;
        int64_t value = 0;
        uint8_t expired = xrt_native_task_timeout_i64_finish(observation,result,&value,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        RbcValuePayload output = {0};
        XrtManagedStatus status = rbc_value_payload(module,stack,(RbcValueOrigin){activation,access.result},&output);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        if (!output.address || output.size <= sizeof(value)) return XR_RBC_INVALID;
        memset(output.address,0,output.size);
        memcpy(output.address,&value,sizeof(value));
        output.address[sizeof(value)] = expired;
        stack->frames[stack->depth-1].pc = pc;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_SCOPE_AWAIT_RESULT)
        return rbc_scope_capture_step(module,stack,activation,access,pc,source);
    if (access.operation == XR_RBC_VALUE_TASK_CAPTURE_RESULT) {
        if (activation->awaited_kind != XRT_TASK_NULLABLE_CAPTURE) return XR_RBC_INVALID;
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        const uint32_t element = activation->image->types[home->type - 1].nullable_element;
        const XrtValuePlan *plan = NULL;
        XrtManagedStatus status = rbc_value_image_plan(module, stack, element, &plan);
        XrtManagedHeader **previous = xrt_managed_frame_local_owner(&activation->frame_locations, home->first_owner);
        XrtManagedHeader *owner = activation->awaited_owner;
        if (status == XRT_MANAGED_OK && (!previous || !xrt_capture_result_class_plan(plan) ||
            (owner && !xrt_class_backing_matches(owner, plan)) ||
            (*previous && !xrt_class_backing_matches(*previous, plan)))) status = XRT_MANAGED_ARGUMENT;
        activation->awaited_owner = NULL;
        status = rbc_value_store_nullable(activation, home, status, owner);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        activation->awaited_kind = XRT_TASK_VALUE;
        stack->frames[stack->depth - 1].pc = pc;
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_TASK_STRING_RESULT || access.operation == XR_RBC_VALUE_TASK_ARRAY_RESULT) {
        XrtTaskResultKind expected = access.operation == XR_RBC_VALUE_TASK_ARRAY_RESULT ? XRT_TASK_ARRAY_I64 : XRT_TASK_STRING;
        if (!activation->awaited_owner || activation->awaited_kind != expected) return XR_RBC_INVALID;
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedStatus status = xrt_managed_slot_replace(activation->frame, home->first_owner, &activation->awaited_owner);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        activation->awaited_kind = XRT_TASK_VALUE;
        stack->frames[stack->depth - 1].pc = pc;
        return XR_RBC_OK;
    }
    if (access.operation==XR_RBC_VALUE_TASK_OWNER_SPAWN) {
        const XrRbcFunction *function = &module->functions[stack->frames[stack->depth - 1].function];
        RbcTaskGroup *group = NULL;
        if (!rbc_spawn_group(stack,function,pc,&group)) return XR_RBC_INVALID;
        XrtTaskHandle task=0;
        XrtManagedStatus status = rbc_reserve_task_owners(stack,function,pc);
        if (status == XRT_MANAGED_OK)
            status = rbc_submit_owned_task(stack, activation, access, source, group ? group->handle : NULL, &task);
        if (status == XRT_MANAGED_OK)
            rbc_record_frame_task(stack, activation->code, activation->code->locations[access.result].index, task);
        if (rbc_scope_submit_status(group,status,source)) return rbc_failure_pending;
        rbc_value_register(stack,activation,access.result)->bits=xr_rbc_task_bits(task);
        stack->frames[stack->depth-1].pc=pc + (group != NULL);
        return XR_RBC_OK;
    }
    if (access.operation == XR_RBC_VALUE_CLASS_I64_REF_CALL || access.operation == XR_RBC_VALUE_PROTECTED_I64_CALL ||
        access.operation == XR_RBC_VALUE_GUARDED_CLASS_SLOT_WRITE)
        return rbc_value_call_i64_reference(module, stack, activation, access, pc, source);
    if (access.operation == XR_RBC_VALUE_GUARDED_UNIT_CALL || access.operation == XR_RBC_VALUE_GUARDED_I64_CALL ||
        access.operation == XR_RBC_VALUE_GUARDED_I64_READ_CALL)
        return rbc_value_guarded_unit_call(module, stack, activation, &activation->code->accesses[index], pc, source);
    if (access.operation==XR_RBC_VALUE_CALL || access.operation==XR_RBC_VALUE_FUNCTION_CALL ||
        access.operation==XR_RBC_VALUE_INVOKE || access.operation==XR_RBC_VALUE_INVOKE_INDIRECT)
        return rbc_value_call(module,stack,activation,access,pc,source);
    if (access.operation==XR_RBC_VALUE_RETURN || access.operation==XR_RBC_VALUE_RETURN_ERROR)
        return rbc_value_return(module,stack,activation,access,source);
    /* An INVOKE's caller resumes at its mark and never reads the status the
     * leave writes. */
    if (access.operation==XR_RBC_VALUE_FAIL_RETURN) {
        if (rbc_guard_armed(activation->guard)) return XR_RBC_INVALID;
        XrRbcFrame frame=stack->frames[stack->depth-1];
        XrRbcStatus result=xr_rbc_closure_scope_return(module,stack,NULL,0,source);
        if (result!=XR_RBC_OK) return result;
        result = rbc_value_leave(stack,activation,&frame,true,source);
        if (result != XR_RBC_OK) return result;
        if (!rbc_fail_resume(module,stack)) return rbc_failure_pending;
        return XR_RBC_OK;
    }
    if (access.operation==XR_RBC_VALUE_INVOKE_RESULT || access.operation==XR_RBC_VALUE_INVOKE_ERROR) {
        stack->frames[stack->depth-1].pc=pc;
        return XR_RBC_OK;
    }
    if (access.operation==XR_RBC_VALUE_REPLACED_ERROR || access.operation==XR_RBC_VALUE_FAIL_REPLACE) {
        RbcValuePayload value={0};
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.source),&value);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        const XrRbcLiteral *metadata=&module->literals[access.index];
        XrRbcValueClassResolver resolver={stack};
        XrtErrorClassPlans plans={&resolver,rbc_error_class_plan,rbc_error_sum_plan};
        if (access.operation==XR_RBC_VALUE_FAIL_REPLACE) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!output || xrt_exec_current()->status < XRT_STATUS_PANIC) return XR_RBC_INVALID;
            output->bits=xrt_fail_replace_typed_error(xrt_exec_current(),xr_rbc_module_value_image(module),
                (const uint8_t *)metadata->bytes,metadata->length,value.address,value.size,&plans);
        } else {
            xrt_execution_replaced_error_enter(xr_rbc_module_value_image(module),(const uint8_t *)metadata->bytes,
                metadata->length,value.address,value.size,&plans);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        }
        stack->frames[stack->depth-1].pc=pc;
        return XR_RBC_OK;
    }
    if (access.operation==XR_RBC_VALUE_PANIC_ERROR || access.operation==XR_RBC_VALUE_UNCAUGHT_ERROR) {
        bool panic=access.operation==XR_RBC_VALUE_PANIC_ERROR;
        if ((panic && !source) || (!panic && stack->depth!=1)) return XR_RBC_INVALID;
        RbcValuePayload value={0};
        XrtManagedStatus status=rbc_value_payload(module,stack,rbc_value_origin(activation,access.source),&value);
        if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
        const XrRbcLiteral *metadata=&module->literals[access.index];
        const XrtValueImage *image=xr_rbc_module_value_image(module);
        XrRbcValueClassResolver resolver={stack};
        XrtErrorClassPlans plans={&resolver,rbc_error_class_plan,rbc_error_sum_plan};
        (void)xrt_fail_typed_error(xrt_exec_current(),image,(const uint8_t *)metadata->bytes,metadata->length,
            value.address,value.size,panic ? source : 0,&plans);
        return rbc_failure_pending;
    }
    XrtManagedStatus status=XRT_MANAGED_OK;
    /* The ranges below name every member; growing one must extend its case list. */
    _Static_assert(XR_RBC_VALUE_STRING_LITERAL == 0 && XR_RBC_VALUE_STRING_CONCAT == 3,
        "the String factory operations are the first four");
    _Static_assert(XR_RBC_VALUE_STATE_GROUP_INITIALIZE - XR_RBC_VALUE_STATE_READ == 4,
        "the module state operations are five consecutive members");
    _Static_assert(XR_RBC_VALUE_BINDING_DROP - XR_RBC_VALUE_ARRAY == 4,
        "the Array and binding operations are five consecutive members");
    _Static_assert(XR_RBC_VALUE_NULLABLE_UNWRAP - XR_RBC_VALUE_RECORD_NEW == 7,
        "the inline record and nullable operations are eight consecutive members");
    _Static_assert(XR_RBC_VALUE_HOST_DIRECTORY_FAIL - XR_RBC_VALUE_HOST_DIRECTORY_FRAME == 6,
        "the checked directory operations are seven consecutive members");
    switch (access.operation) {
    case XR_RBC_VALUE_PANIC_TAKE: {
        /* The panic leaves the context before anything else can run. */
        XrtManagedHeader *taken = stack->panic_held ? stack->panic_held : xrt_panic_take(xrt_exec_current());
        stack->panic_held = NULL;
        const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
        status = rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK, taken);
        break;
    }
    case XR_RBC_VALUE_PANIC_INFO_REPLACED_ERROR:
    case XR_RBC_VALUE_PANIC_INFO_CODE: case XR_RBC_VALUE_PANIC_INFO_MESSAGE: {
        const XrtManagedHeader *owner = NULL;
        status = rbc_value_borrow_header(rbc_value_origin(activation,access.source),
            rbc_value_home(activation->code,access.source), &owner);
        if (status != XRT_MANAGED_OK) break;
        if (access.operation == XR_RBC_VALUE_PANIC_INFO_REPLACED_ERROR) {
            const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
            XrtManagedHeader *saved = xrt_native_panic_info_replaced_error(owner, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            status = rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, saved);
        } else if (access.operation == XR_RBC_VALUE_PANIC_INFO_MESSAGE) {
            const XrLirValueHome *home = rbc_value_home(activation->code,access.result);
            XrtManagedHeader *message = xrt_native_panic_info_message(owner, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            status = rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK, message);
        } else {
            XrRbcRegister *output = rbc_value_register(stack,activation,access.result);
            if (!output) return XR_RBC_INVALID;
            int64_t code = xrt_native_panic_info_code(owner, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            output->bits = (uint64_t)code;
        }
        break;
    }
    case XR_RBC_VALUE_TASK_ERROR:
        status = rbc_value_task_error(module, stack, activation, access);
        break;
    case XR_RBC_VALUE_ERROR_IS: case XR_RBC_VALUE_ERROR_NARROW: {
        const XrtManagedHeader *owner = NULL;
        status = rbc_value_borrow_header(rbc_value_origin(activation, access.source),
            rbc_value_home(activation->code, access.source), &owner);
        if (status != XRT_MANAGED_OK) break;
        bool test = access.operation == XR_RBC_VALUE_ERROR_IS;
        const XrRbcLiteral *metadata = &module->literals[access.index];
        const XrLirValueHome *home = test ? NULL : rbc_value_home(activation->code, access.result);
        size_t required = test ? 0 : activation->image->types[home->type - 1].size;
        const void *saved = xrt_native_error_payload(owner, (const uint8_t *)metadata->bytes,
            metadata->length, required, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        if (test) {
            XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
            if (!output) return XR_RBC_INVALID;
            output->bits = saved != NULL;
        } else status = rbc_value_inline_replace(module, stack, rbc_value_origin(activation, access.result), saved);
        break;
    }
    case XR_RBC_VALUE_TASK_ERROR_EXACT:
        status = rbc_value_task_error_exact(module, stack, activation, access, source);
        break;
    case XR_RBC_VALUE_SCOPE_ERROR:
        status = rbc_value_scope_error(module, stack, activation, access);
        break;
    case XR_RBC_VALUE_TASK_POLL: {
        XrRbcRegister *handle = rbc_value_register(stack, activation, access.source);
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        const XrtValuePlan *plan = NULL;
        RbcValuePayload output;
        status = rbc_value_payload(module, stack, (RbcValueOrigin){activation,access.result}, &output);
        if (status == XRT_MANAGED_OK) status = rbc_value_image_plan(module, stack, home->type, &plan);
        if (status == XRT_MANAGED_OK && !handle) status = XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK) status = xrt_sched_poll_into(stack->scheduler, xr_rbc_task(handle->bits),
            activation->image, home->type, plan, output.address);
        break;
    }
    case XR_RBC_VALUE_CELL:
        status=rbc_value_cell_step(module,stack,activation,access,source);
        break;
    case XR_RBC_VALUE_STRING_APPEND_BINDING:
        status=rbc_value_string_binding_append(module,stack,activation,access,source);
        break;
    case XR_RBC_VALUE_STRING_APPEND_OWNED:
        status=rbc_value_string_append(activation,access,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_SLICE:
        status=rbc_value_slice_step(module,stack,activation,access,source);
        break;
    case XR_RBC_VALUE_FUNCTION_NEW:
        status=rbc_value_function_new(module,stack,activation,access);
        break;
    case XR_RBC_VALUE_FUNCTION_ALIAS:
    case XR_RBC_VALUE_FUNCTION_SCOPE_EXIT:
        status=rbc_value_function_alias(module,stack,activation,access,source);
        break;
    case XR_RBC_VALUE_STRING_LITERAL:
    case XR_RBC_VALUE_STRING_I64:
    case XR_RBC_VALUE_STRING_F64:
    case XR_RBC_VALUE_STRING_RUNE:
    case XR_RBC_VALUE_STRING_CONCAT:
        status=rbc_value_factory(module,stack,activation,access,source);
        break;
    case XR_RBC_VALUE_STRING_SLICE:
    case XR_RBC_VALUE_STRING_REPLACE: {
        XrRbcStatus result = access.operation == XR_RBC_VALUE_STRING_SLICE ?
            rbc_value_string_slice(stack, activation, access, source) :
            rbc_value_string_replace(activation, access, source);
        if (result != XR_RBC_OK) return result;
        break;
    }
    case XR_RBC_VALUE_COPY:
    case XR_RBC_VALUE_MOVE: {
        const XrLirValueHome *from=rbc_value_home(activation->code,access.source);
        if (access.operation==XR_RBC_VALUE_COPY && from && from->borrow_source &&
            activation->code->locations[access.source].kind==XR_RBC_VALUE_REGISTER) {
            /* The register holds the address of the field, still owned by its sum. */
            XrRbcRegister *field=rbc_value_register(stack,activation,access.source);
            status=field && field->bits ? rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},
                (const void *)(uintptr_t)field->bits) : XRT_MANAGED_ARGUMENT;
            break;
        }
        status=rbc_value_replace(module,stack,activation,(RbcValueOrigin){activation,access.result},
            rbc_value_origin(activation,access.source),access.operation==XR_RBC_VALUE_COPY);
        break;
    }
    case XR_RBC_VALUE_PARAMETER_ADOPT: {
        /* One Header moves from the caller's actual home into this one. */
        XrtPlace to={0},from={0};
        status=rbc_value_place((RbcValueOrigin){activation,access.result},0,&to);
        if (status==XRT_MANAGED_OK) status=rbc_value_place(rbc_value_origin(activation,access.source),0,&from);
        if (status==XRT_MANAGED_OK) status=xrt_place_move_replace(to,from,NULL);
        break;
    }
    case XR_RBC_VALUE_TASK_LOCAL_LOOKUP: case XR_RBC_VALUE_TASK_LOCAL_PUSH: case XR_RBC_VALUE_TASK_LOCAL_POP:
    case XR_RBC_VALUE_CONTEXT_SPREAD:
        status = rbc_value_task_binding(module, stack, activation, access);
        break;
    case XR_RBC_VALUE_CLASS_ADOPT: {
        /* Retaining retag: the destination acquires a new reference to the same
         * nominal handle, so later DROP on either side stays balanced. */
        const XrLirValueHome *home=rbc_value_home(activation->code,access.source);
        const XrtManagedHeader *header=NULL;
        status=rbc_value_borrow_header(rbc_value_origin(activation,access.source),home,&header);
        if (status==XRT_MANAGED_OK && !header) status=XRT_MANAGED_ARGUMENT;
        if (status==XRT_MANAGED_OK)
            status=rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.result},&header);
        break;
    }
    case XR_RBC_VALUE_CLASS_IS: {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.source);
        const XrtManagedHeader *header=NULL;
        status=rbc_value_borrow_header(rbc_value_origin(activation,access.source),home,&header);
        if (status==XRT_MANAGED_OK) {
            /* Resolve through the same plan authority that constructed the
             * instance. Find the dynamic class row from the live Ops identity,
             * then walk UP its ancestor chain: the target matches when it is the
             * value's class or an ancestor of it. The reverse walk (target's own
             * ancestors) would invert the predicate. */
            XrRbcValueClassResolver resolve={stack};
            XrtBoundClass target_binding={0};
            status=rbc_value_class_binding(&resolve,access.index,&target_binding);
            uint32_t current=0;
            for (uint32_t id=1; status==XRT_MANAGED_OK && id<=activation->image->type_count; ++id) {
                if (activation->image->types[id-1].kind!=XRT_VALUE_CLASS) continue;
                XrtBoundClass row={0};
                status=rbc_value_class_binding(&resolve,id,&row);
                if (status!=XRT_MANAGED_OK) break;
                if (row.ops==header->ops) {current=id;break;}
            }
            bool matched=false;
            for (; status==XRT_MANAGED_OK && current; ) {
                XrtBoundClass row={0};
                status=rbc_value_class_binding(&resolve,current,&row);
                if (status!=XRT_MANAGED_OK) break;
                if (row.ops==target_binding.ops) {matched=true;break;}
                current=current<=activation->image->type_count ? activation->image->types[current-1].class_parent : 0;
            }
            XrRbcRegister *output=status==XRT_MANAGED_OK ? rbc_value_register(stack,activation,access.result) : NULL;
            if (status==XRT_MANAGED_OK && !output) status=XRT_MANAGED_ARGUMENT;
            if (status==XRT_MANAGED_OK) output->bits=matched ? 1u : 0u;
        }
        break;
    }
    case XR_RBC_VALUE_ARRAY_HELD_DROP:
    case XR_RBC_VALUE_DROP: {
        const XrLirValueHome *home=rbc_value_home(activation->code,access.source);
        /* The failure word in the caller releases its result landing. */
        if (access.operation == XR_RBC_VALUE_ARRAY_HELD_DROP && home->landing) break;
        status=rbc_value_inline(module,activation->code,access.source,false) ?
            rbc_value_inline_replace(module,stack,(RbcValueOrigin){activation,access.source},NULL) :
            xrt_managed_slot_drop(activation->frame,home->first_owner);
        break;
    }
    case XR_RBC_VALUE_ASSERT_CONDITION: {
        const XrtStringBacking *message=NULL;
        status=rbc_value_string_borrow(activation,access.other,&message);
        XrRbcRegister *condition=rbc_value_register(stack,activation,access.source);
        if (status==XRT_MANAGED_OK && (!condition || condition->bits>1)) status=XRT_MANAGED_ARGUMENT;
        if (status==XRT_MANAGED_OK) { if (xrt_assert_check(xrt_exec_current(), (uint8_t)condition->bits,message,source)) return rbc_failure_pending; }
        break;
    }
    case XR_RBC_VALUE_HOST_FILE_OPEN_WRITE:
    case XR_RBC_VALUE_HOST_FILE_STANDARD:
    case XR_RBC_VALUE_HOST_FILE_FLUSH:
    case XR_RBC_VALUE_HOST_FILE_CLOSE:
    case XR_RBC_VALUE_HOST_FILE_WRITE:
    case XR_RBC_VALUE_HOST_PATH_CLASS:
    case XR_RBC_VALUE_HOST_FILE_READ:
        status = rbc_value_host_file(module, stack, activation, access, source);
        break;
    case XR_RBC_VALUE_NET_RESOLVE: {
        XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
            rbc_value_home(activation->code, access.result)->first_owner);
        if (!home) return XR_RBC_INVALID;
        if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
        XrtManagedHeader *resolved = NULL;
        if (stack->resolver.ready) {
            status = xrt_native_resolve_finish(&stack->resolver, &resolved);
        } else {
            const XrtStringBacking *hostname = NULL;
            status = rbc_value_string_borrow(activation, access.source, &hostname);
            if (status == XRT_MANAGED_OK)
                status = xrt_native_resolve_begin(hostname, &stack->resolver, &resolved);
            if (status == XRT_MANAGED_OK && stack->resolver.ready) {
                stack->scheduler = xrt_execution_tasks();
                stack->task_wait = stack->resolver.ready;
                stack->task_wait_source = source;
                stack->frames[stack->depth-1].pc = pc - 1u;
                return XR_RBC_OK;
            }
        }
        if (resolved) xrt_managed_home_store(home, resolved);
        break;
    }
    case XR_RBC_VALUE_NET_CONNECT: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
        XrOsConnectStatus outcome;
        XrtManagedHeader *connected = NULL;
        if (stack->connector.ready) {
            status = xrt_native_connect_finish(&stack->connector, &connected, &outcome);
        } else {
            const XrtStringBacking *host = NULL;
            XrtBoundClass binding = {0};
            XrRbcValueClassResolver classes = {.stack=stack};
            status = rbc_value_plan_set(module, stack);
            if (status == XRT_MANAGED_OK)
                status = rbc_value_net_binding(&classes, home->type, XR_NATIVE_DECLARATION_NET_CONN_STORAGE,
                    &stack->owned_net_connection, &binding);
            if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, access.source, &host);
            if (status == XRT_MANAGED_OK) {
                int64_t port = xr_rbc_signed(rbc_value_register(stack,activation,access.other)->bits);
                int64_t deadline = xr_rbc_signed(rbc_value_register(stack,activation,access.window)->bits);
                status = xrt_native_connect_begin(host, port, deadline, binding, &stack->connector,
                    &connected, &outcome);
            }
            if (status == XRT_MANAGED_OK && stack->connector.ready) {
                stack->scheduler = xrt_execution_tasks();
                stack->task_wait = stack->connector.ready;
                stack->task_wait_source = source;
                stack->frames[stack->depth-1].pc = pc - 1u;
                return XR_RBC_OK;
            }
        }
        status = rbc_value_store_owner(activation, home->first_owner, status, connected);
        break;
    }
    case XR_RBC_VALUE_BUFFER_BORROW_PTR: {
        const XrLirValueHome *from = rbc_value_home(activation->code, access.source);
        const XrLirValueHome *to = rbc_value_home(activation->code, access.result);
        const XrtManagedHeader *owner = NULL;
        XrtBoundClass pointer = {0}, storage = {0};
        status = rbc_value_buffer_binding(module, stack, from->type, &storage);
        if (status == XRT_MANAGED_OK) status = rbc_value_buffer_binding(module, stack, to->type, &pointer);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), from, &owner);
        XrtManagedHeader *made = NULL;
        if (status == XRT_MANAGED_OK) status = xrt_buffer_storage_borrow_pointer(pointer, owner, storage, &made);
        status = rbc_value_store_owner(activation, to->first_owner, status, made);
        break;
    }
    case XR_RBC_VALUE_BUFFER_ALLOC: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtBoundClass binding = {0};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK) status = rbc_value_buffer_binding(module, stack, home->type, &binding);
        if (status != XRT_MANAGED_OK) break;
        int64_t length = xr_rbc_signed(rbc_value_register(stack, activation, access.source)->bits);
        int64_t alignment = access.other ? xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits) : 0;
        XrtManagedHeader *made = NULL;
        status = xrt_buffer_storage_allocate(binding, access.index, length, alignment, &made);
        status = rbc_value_store_owner(activation, home->first_owner, status, made);
        break;
    }
    case XR_RBC_VALUE_BUFFER_PTR_READONLY: case XR_RBC_VALUE_BUFFER_PTR_OFFSET:
    case XR_RBC_VALUE_BUFFER_PTR_LOAD: case XR_RBC_VALUE_BUFFER_PTR_STORE: {
        const XrLirValueHome *source = rbc_value_home(activation->code, access.source);
        const XrtManagedHeader *pointer = NULL;
        XrtBoundClass binding = {0};
        status = rbc_value_buffer_binding(module, stack, source->type, &binding);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), source, &pointer);
        if (status != XRT_MANAGED_OK) break;
        int64_t offset = access.other ? xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits) : 0;
        if (access.operation == XR_RBC_VALUE_BUFFER_PTR_LOAD) {
            uint8_t value;
            status = xrt_buffer_pointer_load(pointer, binding, offset, &value);
            if (status == XRT_MANAGED_OK) rbc_value_register(stack, activation, access.result)->bits = value;
        } else if (access.operation == XR_RBC_VALUE_BUFFER_PTR_STORE) {
            uint64_t value = rbc_value_register(stack, activation, access.window)->bits;
            status = value <= UINT8_MAX ? xrt_buffer_pointer_store(pointer, binding,
                offset, (uint8_t)value) : XRT_MANAGED_ARGUMENT;
        } else {
            const XrLirValueHome *result = rbc_value_home(activation->code, access.result);
            XrtManagedHeader *made = NULL;
            if (access.operation == XR_RBC_VALUE_BUFFER_PTR_READONLY) {
                XrtBoundClass readonly = {0};
                status = rbc_value_buffer_binding(module, stack, result->type, &readonly);
                if (status == XRT_MANAGED_OK) status = xrt_buffer_pointer_readonly(readonly, pointer, binding, &made);
            } else status = xrt_buffer_pointer_offset(binding, pointer, offset, &made);
            status = rbc_value_store_owner(activation, result->first_owner, status, made);
        }
        break;
    }
    case XR_RBC_VALUE_MEM_FENCE:
        xrt_native_mem_fence(xr_rbc_signed(rbc_value_register(stack, activation, access.source)->bits));
        break;
    case XR_RBC_VALUE_BUFFER_PTR_COPY: case XR_RBC_VALUE_BUFFER_PTR_MOVE: {
        const XrLirValueHome *destination = rbc_value_home(activation->code, access.source);
        const XrLirValueHome *source = rbc_value_home(activation->code, access.other);
        XrtBoundClass to = {0}, from = {0};
        const XrtManagedHeader *writer = NULL, *reader = NULL;
        status = rbc_value_buffer_binding(module, stack, destination->type, &to);
        if (status == XRT_MANAGED_OK) status = rbc_value_buffer_binding(module, stack, source->type, &from);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), destination, &writer);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.other), source, &reader);
        if (status == XRT_MANAGED_OK) {
            int64_t length = xr_rbc_signed(rbc_value_register(stack, activation, access.window)->bits);
            status = xrt_buffer_pointer_copy(writer, to, reader, from, length,
                access.operation == XR_RBC_VALUE_BUFFER_PTR_MOVE);
        }
        break;
    }
    case XR_RBC_VALUE_BUFFER_LENGTH: case XR_RBC_VALUE_BUFFER_RESIZE: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.source);
        const XrtManagedHeader *owner = NULL;
        XrtBoundClass binding = {0};
        status = rbc_value_buffer_binding(module, stack, home->type, &binding);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), home, &owner);
        if (status != XRT_MANAGED_OK) break;
        uint64_t result = 0;
        if (access.operation == XR_RBC_VALUE_BUFFER_LENGTH) {
            int64_t length = 0;
            status = xrt_buffer_storage_length(owner, binding, &length);
            result = (uint64_t)length;
        } else {
            int64_t length = xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits);
            bool resized = false;
            status = xrt_buffer_storage_resize(owner, binding, length, &resized);
            result = resized;
        }
        if (status == XRT_MANAGED_OK) rbc_value_register(stack, activation, access.result)->bits = result;
        break;
    }
    case XR_RBC_VALUE_NET_TLS_SERVER_CONTEXT: {
#ifdef XR_PRODUCT_NET_TLS
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        const uint32_t type = activation->image->types[home->type - 1].nullable_element;
        XrtBoundClass binding = {0};
        XrRbcValueClassResolver classes = {.stack=stack};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_net_binding(&classes, type, XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE,
                &stack->owned_tls_context, &binding);
        const uint32_t *args = activation->code->arguments + access.first;
        const XrtStringBacking *files[3] = {0};
        for (uint32_t i = 0; i < 3 && status == XRT_MANAGED_OK; ++i)
            status = rbc_value_string_borrow(activation, args[i], &files[i]);
        RbcValueOrigin wire = rbc_value_origin(activation, args[4]);
        const XrtManagedHeader *alpn = NULL;
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(wire, wire.activation ? rbc_value_home(wire.activation->code, wire.value) : NULL, &alpn);
        if (status != XRT_MANAGED_OK) break;
        uint64_t require_certificate = rbc_value_register(stack, activation, args[3])->bits;
        if (require_certificate > 1) return XR_RBC_INVALID;
        const XrtNativeTlsServerContextCall call = {.frame=activation->frame,.destination=home->first_owner,
            .temporary=home->temporary_first_owner,.offset=home->offset,
            .temporary_owner_offset=home->temporary_offset + offsetof(XrtHostNullableOwner, owner),
            .cert_file=(const XrtManagedHeader *)files[0],.key_file=(const XrtManagedHeader *)files[1],
            .ca_file=(const XrtManagedHeader *)files[2],.require_client_certificate=require_certificate != 0,.alpn=alpn};
        status = xrt_net_tls_server_context(&call, binding);
        break;
#else
        return XR_RBC_INVALID;
#endif
    }
    case XR_RBC_VALUE_NET_UDP_BIND: case XR_RBC_VALUE_NET_UDP_MULTICAST_BIND: {
        const bool multicast = access.operation == XR_RBC_VALUE_NET_UDP_MULTICAST_BIND;
        const uint32_t *args = multicast ? activation->code->arguments + access.first : NULL;
        const uint32_t address_id = multicast ? args[0] : access.other;
        const uint32_t port_id = multicast ? args[1] : access.source;
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        const uint32_t type = activation->image->types[home->type - 1].nullable_element;
        XrtBoundClass binding = {0};
        XrRbcValueClassResolver classes = {.stack=stack};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_net_binding(&classes, type, XR_NATIVE_DECLARATION_NET_CONN_STORAGE,
                &stack->owned_net_connection, &binding);
        const XrtStringBacking *address = NULL;
        if (status == XRT_MANAGED_OK) status = rbc_value_string_borrow(activation, address_id, &address);
        if (status != XRT_MANAGED_OK) break;
        const XrtHostNullableSlots output = {activation->frame, home->first_owner, home->temporary_first_owner,
            home->offset, home->temporary_offset + offsetof(XrtHostNullableOwner, owner)};
        const int64_t port = xr_rbc_signed(rbc_value_register(stack, activation, port_id)->bits);
        if (multicast) {
            const int64_t ttl = xr_rbc_signed(rbc_value_register(stack, activation, args[2])->bits);
            const uint64_t loop = rbc_value_register(stack, activation, args[3])->bits;
            if (loop > 1) return XR_RBC_INVALID;
            status = xrt_net_udp_multicast_bind(&output, binding, address, port, ttl, loop != 0);
        } else status = xrt_net_udp_bind(&output, binding, port, address);
        break;
    }
    case XR_RBC_VALUE_NET_LISTEN: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        const uint32_t type = activation->image->types[home->type - 1].nullable_element;
        XrtBoundClass binding = {0};
        XrRbcValueClassResolver classes = {.stack=stack};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_net_binding(&classes, type, XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE,
                &stack->owned_net_listener, &binding);
        if (status != XRT_MANAGED_OK) break;
        const uint64_t force = rbc_value_register(stack, activation, access.window)->bits;
        if (force > 1) return XR_RBC_INVALID;
        XrtListenerOptions options = {.port=xr_rbc_signed(rbc_value_register(stack, activation, access.source)->bits),
            .backlog=xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits),.force_ipv4=force != 0};
        XrtManagedHeader *made = NULL;
        status = xrt_listener_open(binding, options, source, &made);
        if (XR_UNLIKELY(xrt_exec_current()->status != XRT_STATUS_OK)) return rbc_failure_pending;
        status = rbc_value_store_nullable(activation, home, status, made);
        break;
    }
    case XR_RBC_VALUE_NET_ACCEPT: {
        if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
        XrOsAcceptResult outcome;
        XrtManagedHeader *accepted = NULL;
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        if (stack->acceptor.ready) {
            status = xrt_native_accept_finish(&stack->acceptor, &outcome, &accepted);
        } else {
            const XrLirValueHome *input = rbc_value_home(activation->code, access.source);
            uint32_t type = activation->image->types[home->type - 1].nullable_element;
            XrtBoundClass listener = {0}, connection = {0};
            XrRbcValueClassResolver classes = {.stack=stack};
            status = rbc_value_plan_set(module, stack);
            if (status == XRT_MANAGED_OK) status = rbc_value_class_binding(&classes, input->type, &listener);
            if (status == XRT_MANAGED_OK)
                status = rbc_value_net_binding(&classes, type, XR_NATIVE_DECLARATION_NET_CONN_STORAGE,
                    &stack->owned_net_connection, &connection);
            const XrtManagedHeader *owner = NULL;
            if (status == XRT_MANAGED_OK)
                status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), input, &owner);
            XrtNativeAcceptCall request = {.listener=(XrtManagedHeader *)owner,.listener_plan=listener.plan,
                .connection=connection};
            if (status == XRT_MANAGED_OK)
                status = xrt_listener_deadline(request.listener, listener.plan, &request.deadline_ms);
            if (status == XRT_MANAGED_OK)
                status = xrt_native_accept_begin(&request, &stack->acceptor, &outcome, &accepted);
            if (status == XRT_MANAGED_OK && stack->acceptor.ready) {
                stack->scheduler = xrt_execution_tasks();
                stack->task_wait = stack->acceptor.ready;
                stack->task_wait_source = source;
                stack->frames[stack->depth-1].pc = pc - 1u;
                return XR_RBC_OK;
            }
        }
        status = rbc_value_store_nullable(activation, home, status, accepted);
        break;
    }
    case XR_RBC_VALUE_NET_UDP_SEND: case XR_RBC_VALUE_NET_WRITE: {
        const bool datagram = access.operation == XR_RBC_VALUE_NET_UDP_SEND;
        bool pending = datagram ? stack->udp_send.operation != NULL : stack->tcp_write.operation != NULL;
#ifdef XR_PRODUCT_NET_TLS
        const bool stream = access.index == XR_NATIVE_CALLABLE_NET_STREAM_WRITE;
        if (stream) pending = stack->stream_write.request;
#endif
        if (pending) {
            stack->resuming_wait = false;
#ifdef XR_PRODUCT_NET_TLS
            if (stream) xrt_native_net_stream_write_resume(&stack->stream_write, stack->guarded_dependency);
            else
#endif
            if (datagram) xrt_native_net_udp_send_resume(&stack->udp_send, stack->guarded_dependency);
            else xrt_native_net_tcp_write_resume(&stack->tcp_write, stack->guarded_dependency);
            stack->guarded_dependency = (XrtTaskResult){0};
        } else {
            const XrLirValueHome *input = rbc_value_home(activation->code, access.source);
            RbcValueOrigin data = rbc_value_origin(activation, access.other);
            const XrLirValueHome *home = data.activation ? rbc_value_home(data.activation->code, data.value) : NULL;
            XrRbcValueClassResolver classes = {.stack=stack};
            XrtBoundClass binding = {0};
            const XrtManagedHeader *owner = NULL, *bytes = NULL;
            status = rbc_value_class_binding(&classes, input->type, &binding);
            if (status == XRT_MANAGED_OK)
                status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), input, &owner);
            if (status == XRT_MANAGED_OK) status = rbc_value_borrow_header(data, home, &bytes);
            if (status != XRT_MANAGED_OK) break;
            if (datagram) {
                const XrtStringBacking *address = NULL;
                status = rbc_value_string_borrow(activation, access.window, &address);
                if (status != XRT_MANAGED_OK) break;
                const uint32_t *args = activation->code->arguments + access.first;
                const XrtNativeUdpSendCall call = {.connection=(XrtManagedHeader *)owner,
                    .bytes=(XrtManagedHeader *)bytes,.address=address,
                    .port=xr_rbc_signed(rbc_value_register(stack, activation, args[0])->bits),
                    .deadline_ms=xr_rbc_signed(rbc_value_register(stack, activation, args[1])->bits)};
                status = xrt_net_udp_send_begin(&stack->udp_send, &call, binding.plan, source);
            } else {
                const XrtNativeTcpWriteCall call = {.connection=(XrtManagedHeader *)owner,.bytes=(XrtManagedHeader *)bytes};
#ifdef XR_PRODUCT_NET_TLS
                if (stream) status = xrt_net_stream_write_begin(&stack->stream_write, &call, binding.plan, source);
                else
#endif
                    status = xrt_net_tcp_write_begin(&stack->tcp_write, &call, binding.plan, source);
            }
        }
        if (status != XRT_MANAGED_OK) break;
        XrtTaskHandle ready = datagram ? stack->udp_send.ready : stack->tcp_write.ready;
#ifdef XR_PRODUCT_NET_TLS
        if (stream) ready = stack->stream_write.ready;
#endif
        stack->guarded_wait = ready != NULL;
        if (stack->guarded_wait) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = ready;
            stack->task_wait_source = source;
            stack->frames[stack->depth - 1].pc = pc - 1u;
            return XR_RBC_OK;
        }
        int64_t sent;
#ifdef XR_PRODUCT_NET_TLS
        if (stream) sent = xrt_native_net_stream_write_finish(&stack->stream_write, source);
        else
#endif
        if (datagram) sent = xrt_native_net_udp_send_finish(&stack->udp_send, source);
        else sent = xrt_native_net_tcp_write_finish(&stack->tcp_write, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        rbc_value_register(stack, activation, access.result)->bits = (uint64_t)sent;
        break;
    }
    case XR_RBC_VALUE_NET_TCP_READ_OWNED: case XR_RBC_VALUE_NET_STREAM_READ_OWNED: case XR_RBC_VALUE_NET_READ_INTO:
#ifdef XR_PRODUCT_NET_TLS
    case XR_RBC_VALUE_NET_TLS_READ_OWNED:
#endif
    {
        const bool into = access.operation == XR_RBC_VALUE_NET_READ_INTO;
        const bool udp = into && access.index == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE;
        const XrLirHomeBinding *cell = into ? rbc_value_binding(activation->code, access.other) : NULL;
        const XrtPlace place = into ? (XrtPlace){.frame=activation->frame,.slot=cell->first_owner,
            .nulls=XRT_PLACE_NONNULL} : (XrtPlace){0};
        bool pending = udp ? stack->udp_receive.operation != NULL : stack->tcp_read.request != NULL;
#ifdef XR_PRODUCT_NET_TLS
        const bool stream = access.operation == XR_RBC_VALUE_NET_STREAM_READ_OWNED || (into && !udp);
        const bool secure = access.operation == XR_RBC_VALUE_NET_TLS_READ_OWNED;
        if (stream) pending = stack->stream_read.request;
        if (secure) pending = stack->tls_read.request != NULL;
#endif
        if (pending) {
            stack->resuming_wait = false;
#ifdef XR_PRODUCT_NET_TLS
            if (stream) xrt_native_net_stream_read_resume(&stack->stream_read, stack->guarded_dependency);
            else if (secure) xrt_native_net_tls_read_resume(&stack->tls_read, stack->guarded_dependency);
            else
#endif
            if (udp) xrt_native_net_udp_receive_resume(&stack->udp_receive, stack->guarded_dependency);
            else xrt_native_net_tcp_read_resume(&stack->tcp_read, stack->guarded_dependency);
            stack->guarded_dependency = (XrtTaskResult){0};
        } else {
            const XrLirValueHome *input = rbc_value_home(activation->code, access.source);
            XrRbcValueClassResolver classes = {.stack=stack};
            XrtBoundClass binding = {0};
            const XrtManagedHeader *owner = NULL;
            status = rbc_value_class_binding(&classes, input->type, &binding);
            if (status == XRT_MANAGED_OK)
                status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), input, &owner);
            if (status != XRT_MANAGED_OK) break;
            const int64_t limit = xr_rbc_signed(rbc_value_register(stack, activation, access.window)->bits);
            if (into) {
                status = xrt_net_read_into_prepare(&stack->net_read_into, place, udp ? INT64_MAX : limit);
                if (status != XRT_MANAGED_OK) break;
            }
            const XrtNativeTcpReadCall call = {.connection=(XrtManagedHeader *)owner,
                .maximum=into ? stack->net_read_into.maximum :
                    xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits),
                .deadline_ms=into && !udp ? 0 : limit};
            XrtManagedHeader **scratch = into ? &stack->net_read_into.pending : NULL;
#ifdef XR_PRODUCT_NET_TLS
            if (stream) status = xrt_net_stream_read_begin_reserved(&stack->stream_read, &call, binding.plan, scratch, source);
            else if (secure) {
                const XrtNativeTlsReadCall tls = {.connection=call.connection, .maximum=call.maximum,
                    .deadline_ms=call.deadline_ms};
                status = xrt_net_tls_read_begin(&stack->tls_read, &tls, binding.plan, source);
            } else
#endif
            if (udp) status = xrt_net_udp_receive_into_begin(&stack->udp_receive, &stack->net_read_into, &call, binding.plan, source);
            else status = xrt_net_tcp_read_begin_reserved(&stack->tcp_read, &call, binding.plan, scratch, source);
        }
        if (status != XRT_MANAGED_OK) {
            if (into) xrt_net_read_into_drop(&stack->net_read_into);
            break;
        }
        XrtTaskHandle ready = udp ? stack->udp_receive.ready : stack->tcp_read.ready;
#ifdef XR_PRODUCT_NET_TLS
        if (stream) ready = stack->stream_read.ready;
        if (secure) ready = stack->tls_read.ready;
#endif
        stack->guarded_wait = ready != NULL;
        if (stack->guarded_wait) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = ready;
            stack->task_wait_source = source;
            stack->frames[stack->depth - 1].pc = pc - 1u;
            return XR_RBC_OK;
        }
        if (into) {
            const XrLirHomeWorkspace *stage = &activation->code->homes->workspaces[access.first - 1];
            int64_t count;
            if (udp) count = xrt_native_net_udp_receive_into_finish(&stack->udp_receive,
                &stack->net_read_into, place, stage->first_owner, source);
#ifdef XR_PRODUCT_NET_TLS
            else count = xrt_native_net_stream_read_into_finish(&stack->stream_read,
                &stack->net_read_into, place, stage->first_owner, source);
#else
            else count = xrt_native_net_tcp_read_into_finish(&stack->tcp_read,
                &stack->net_read_into, place, stage->first_owner, source);
#endif
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            rbc_value_register(stack, activation, access.result)->bits = (uint64_t)count;
            break;
        }
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedHeader *read = NULL;
#ifdef XR_PRODUCT_NET_TLS
        if (stream) read = xrt_native_net_stream_read_finish(&stack->stream_read, source);
        else if (secure) read = xrt_native_net_tls_read_finish(&stack->tls_read, source);
        else
#endif
            read = xrt_native_net_tcp_read_finish(&stack->tcp_read, source);
        if (xrt_exec_current()->status == XRT_STATUS_OK)
            status = rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, read);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
#ifdef XR_PRODUCT_NET_TLS
    case XR_RBC_VALUE_NET_TLS_HANDSHAKE: {
        if (stack->tls_handshake.request) {
            stack->resuming_wait = false;
            xrt_native_net_tls_handshake_resume(&stack->tls_handshake, stack->guarded_dependency);
            stack->guarded_dependency = (XrtTaskResult){0};
        } else {
            const XrLirValueHome *input = rbc_value_home(activation->code, access.source);
            RbcValueOrigin connection = rbc_value_origin(activation, access.source);
            const bool server = access.index == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT;
            RbcValueOrigin wire = rbc_value_origin(activation, server ? access.other : activation->code->arguments[access.first]);
            const XrLirValueHome *wire_home = wire.activation ? rbc_value_home(wire.activation->code, wire.value) : NULL;
            XrRbcValueClassResolver classes = {.stack=stack};
            XrtBoundClass binding = {0};
            const XrtManagedHeader *owner = NULL, *alpn = NULL;
            const XrtStringBacking *hostname = NULL;
            status = rbc_value_class_binding(&classes, input->type, &binding);
            if (status == XRT_MANAGED_OK)
                status = rbc_value_borrow_header(connection, input, &owner);
            if (status == XRT_MANAGED_OK && !server)
                status = rbc_value_string_borrow(activation, access.other, &hostname);
            if (status == XRT_MANAGED_OK)
                status = rbc_value_borrow_header(wire, wire_home, &alpn);
            if (status == XRT_MANAGED_OK && server) {
                XrtBoundClass context = {0};
                status = rbc_value_class_binding(&classes, wire_home->type, &context);
                const XrtNativeTlsServerCall call = {.connection=(XrtManagedHeader *)owner,.context=alpn,
                    .deadline_ms=xr_rbc_signed(rbc_value_register(stack, activation, access.window)->bits)};
                if (status == XRT_MANAGED_OK)
                    status = xrt_net_tls_handshake_server_begin(&stack->tls_handshake, &call, binding.plan, context.plan, source);
            } else if (status == XRT_MANAGED_OK) {
                const XrtNativeTlsCall call = {.connection=(XrtManagedHeader *)owner,
                    .hostname=(const XrtManagedHeader *)hostname,.alpn=alpn,
                    .deadline_ms=xr_rbc_signed(rbc_value_register(stack, activation, access.window)->bits)};
                status = xrt_net_tls_handshake_begin(&stack->tls_handshake, &call, binding.plan, source);
            }
        }
        if (status != XRT_MANAGED_OK) break;
        stack->guarded_wait = stack->tls_handshake.ready != NULL;
        if (stack->guarded_wait) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->tls_handshake.ready;
            stack->task_wait_source = source;
            stack->frames[stack->depth - 1].pc = pc - 1u;
            return XR_RBC_OK;
        }
        XrtNativeTlsResult result = {0};
        status = xrt_native_net_tls_handshake_finish(&stack->tls_handshake, &result);
        if (status == XRT_MANAGED_OK) {
            if (xrt_native_task_result_status(result.cancellation, source)) return rbc_failure_pending;
            rbc_value_register(stack, activation, access.result)->bits = (uint64_t)result.code;
        }
        break;
    }
#endif
    case XR_RBC_VALUE_NET_ACCEPT_DEADLINE: case XR_RBC_VALUE_NET_CONN_SET_DEADLINE:
    case XR_RBC_VALUE_NET_CONN_SHUTDOWN: {
        const XrLirValueHome *input = rbc_value_home(activation->code, access.source);
        XrRbcValueClassResolver classes = {.stack=stack};
        XrtBoundClass binding = {0};
        const XrtManagedHeader *owner = NULL;
        status = rbc_value_class_binding(&classes, input->type, &binding);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), input, &owner);
        if (status == XRT_MANAGED_OK) {
            bool set = false;
            int64_t argument = xr_rbc_signed(rbc_value_register(stack, activation, access.other)->bits);
            if (access.operation == XR_RBC_VALUE_NET_CONN_SET_DEADLINE) {
                int64_t direction = xr_rbc_signed(rbc_value_register(stack, activation, access.window)->bits);
                status = xrt_connect_socket_set_deadline((XrtManagedHeader *)owner, binding.plan, argument, direction, &set);
            } else if (access.operation == XR_RBC_VALUE_NET_CONN_SHUTDOWN)
                status = xrt_connect_socket_shutdown((XrtManagedHeader *)owner, binding.plan, argument, &set);
            else
                status = xrt_listener_set_deadline((XrtManagedHeader *)owner, binding.plan, argument, &set);
            if (status == XRT_MANAGED_OK) rbc_value_register(stack, activation, access.result)->bits = set ? 1 : 0;
        }
        break;
    }
#ifdef XR_PRODUCT_NET_TLS
    case XR_RBC_VALUE_NET_TLS_PROTOCOL: {
        const XrLirValueHome *input = rbc_value_home(activation->code, access.source);
        const XrtManagedHeader *owner = NULL;
        XrRbcValueClassResolver classes = {.stack=stack};
        XrtBoundClass binding = {0};
        status = rbc_value_class_binding(&classes, input->type, &binding);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), input, &owner);
        if (status == XRT_MANAGED_OK) {
            const XrLirValueHome *result = rbc_value_home(activation->code, access.result);
            const XrtNativeFileResult output = {activation->frame, result->first_owner, result->temporary_first_owner,
                result->offset};
            const size_t staging = result->temporary_offset + offsetof(XrtHostNullableOwner, owner);
            status = xrt_net_tls_protocol_publish((XrtManagedHeader *)owner, binding.plan, &output, staging);
        }
        break;
    }
#endif
    case XR_RBC_VALUE_NET_UDP_PEER_HOST: case XR_RBC_VALUE_NET_UDP_PEER_PORT:
    case XR_RBC_VALUE_NET_SOCKET_FD: case XR_RBC_VALUE_NET_SOCKET_ERRNO:
    case XR_RBC_VALUE_NET_CONN_CLOSE: case XR_RBC_VALUE_NET_CONN_CODE: case XR_RBC_VALUE_NET_CONN_IS_TLS:
    case XR_RBC_VALUE_NET_LISTENER_PORT: case XR_RBC_VALUE_NET_LISTENER_CODE:
    case XR_RBC_VALUE_NET_LISTENER_CLOSE: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.source);
        const XrtManagedHeader *owner = NULL;
        XrtBoundClass binding = {0};
        XrRbcValueClassResolver classes = {.stack=stack};
        status = rbc_value_class_binding(&classes, home->type, &binding);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), home, &owner);
        if (status != XRT_MANAGED_OK) break;
        if (access.operation == XR_RBC_VALUE_NET_UDP_PEER_HOST || access.operation == XR_RBC_VALUE_NET_UDP_PEER_PORT) {
            XrOsUdpPeer peer;
            status = xrt_connect_socket_udp_peer(owner, binding.plan, &peer);
            if (status != XRT_MANAGED_OK) break;
            if (access.operation == XR_RBC_VALUE_NET_UDP_PEER_HOST) {
                const XrLirValueHome *output = rbc_value_home(activation->code, access.result);
                XrtManagedHeader *host = xrt_native_string_create(peer.host, strlen(peer.host), source);
                if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
                status = rbc_value_store_owner(activation, output->first_owner, XRT_MANAGED_OK, host);
            } else rbc_value_register(stack, activation, access.result)->bits = peer.port;
        } else if (access.operation == XR_RBC_VALUE_NET_CONN_CLOSE) {
            status = xrt_connect_socket_close((XrtManagedHeader *)owner, binding.plan);
        } else if (access.operation == XR_RBC_VALUE_NET_LISTENER_CLOSE) {
            status = xrt_listener_close((XrtManagedHeader *)owner, binding.plan);
        } else if (access.operation == XR_RBC_VALUE_NET_CONN_IS_TLS) {
            bool tls;
            status = xrt_connect_socket_is_tls(owner, binding.plan, &tls);
            if (status == XRT_MANAGED_OK) rbc_value_register(stack, activation, access.result)->bits = tls;
        } else {
            int64_t result;
            if (access.operation == XR_RBC_VALUE_NET_SOCKET_FD)
                status = access.index == XR_NATIVE_CALLABLE_NET_CONN_FD ?
                    xrt_connect_socket_fd(owner, binding.plan, &result) : xrt_listener_fd(owner, binding.plan, &result);
            else if (access.operation == XR_RBC_VALUE_NET_SOCKET_ERRNO)
                status = access.index == XR_NATIVE_CALLABLE_NET_CONN_ERRNO ?
                    xrt_connect_socket_last_errno(owner, binding.plan, &result) : xrt_listener_last_errno(owner, binding.plan, &result);
            else if (access.operation == XR_RBC_VALUE_NET_CONN_CODE)
                status = xrt_connect_socket_last_code(owner, binding.plan, &result);
            else if (access.operation == XR_RBC_VALUE_NET_LISTENER_CODE)
                status = xrt_listener_last_code(owner, binding.plan, &result);
            else
                status = xrt_listener_port(owner, binding.plan, &result);
            if (status == XRT_MANAGED_OK)
                rbc_value_register(stack, activation, access.result)->bits = (uint64_t)result;
        }
        break;
    }
    case XR_RBC_VALUE_HOST_LOAD_AVERAGE: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedHeader *made = xrt_native_os_loadavg(activation->image, home->type, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        status = rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, made);
        break;
    }
    case XR_RBC_VALUE_HOST_OPTIONAL_STRING_QUERY:
        status = rbc_value_host_optional_string_query(activation, access, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_STRING_QUERY: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedHeader *made = xrt_native_host_string_create(access.index, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        status = rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK, made);
        break;
    }
    case XR_RBC_VALUE_HOST_CHDIR: case XR_RBC_VALUE_HOST_CHMOD: {
        const bool chmod = access.operation == XR_RBC_VALUE_HOST_CHMOD;
        const XrLirValueHome *home = rbc_value_home(activation->code, access.source);
        const XrtManagedHeader *path = NULL;
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        const XrRbcRegister *operand = chmod ? rbc_value_register(stack, activation, access.other) : NULL;
        if (!home || !output || (chmod && !operand)) return XR_RBC_INVALID;
        int64_t mode = 0;
        if (operand) memcpy(&mode, &operand->bits, sizeof(mode));
        XrtBoundClass binding = {0};
        const XrRbcValueClassResolver classes = {.stack=stack};
        status = rbc_value_plan_set(module, stack);
        if (status == XRT_MANAGED_OK) status = rbc_value_class_binding(&classes, home->type, &binding);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), home, &path);
        if (status == XRT_MANAGED_OK)
            output->bits = chmod ? xrt_host_chmod_bound(path, binding.plan, mode, source) :
                xrt_host_chdir_bound(path, binding.plan, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_ENVIRONMENT_SNAPSHOT: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedHeader *made = xrt_native_host_environment_snapshot(source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        status = rbc_value_store_owner(activation, home->first_owner, XRT_MANAGED_OK, made);
        break;
    }
    case XR_RBC_VALUE_HOST_ENVIRONMENT_EDIT: {
        const XrtStringBacking *name = NULL, *value = NULL;
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!output) return XR_RBC_INVALID;
        status = rbc_value_string_borrow(activation, access.source, &name);
        if (status == XRT_MANAGED_OK && access.other)
            status = rbc_value_string_borrow(activation, access.other, &value);
        if (status == XRT_MANAGED_OK)
            output->bits = xrt_native_host_environment_edit(access.index, (const XrtManagedHeader *)name,
                (const XrtManagedHeader *)value, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_EXEC_SHELL_SPAWN: {
        const XrtStringBacking *command = NULL;
        const XrRbcRegister *out_pipe = rbc_value_register(stack, activation, access.other);
        const XrRbcRegister *err_pipe = rbc_value_register(stack, activation, access.window);
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!out_pipe || !err_pipe || !output) return XR_RBC_INVALID;
        status = rbc_value_string_borrow(activation, access.source, &command);
        if (status == XRT_MANAGED_OK)
            output->bits = (uint64_t)xrt_native_exec_shell_spawn((const XrtManagedHeader *)command,
                xr_rbc_signed(out_pipe->bits), xr_rbc_signed(err_pipe->bits), source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_PROCESS_SPAWN:
        status = rbc_process_spawn(module, stack, activation, access, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_PROCESS_SIGNAL: {
        const XrRbcRegister *pid = rbc_value_register(stack, activation, access.source);
        const XrRbcRegister *signal = rbc_value_register(stack, activation, access.other);
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!pid || !signal || !output) return XR_RBC_INVALID;
        output->bits = xrt_os_kill(xr_rbc_signed(pid->bits), xr_rbc_signed(signal->bits), source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_PROCESS_EXIT: {
        const XrRbcRegister *code = rbc_value_register(stack, activation, access.source);
        if (!code) return XR_RBC_INVALID;
        return rbc_process_exit(xr_rbc_signed(code->bits));
    }
    case XR_RBC_VALUE_HOST_ONCE_GATE: {
        XrtManagedHeader **home = xrt_managed_frame_local_owner(&activation->frame_locations,
            rbc_value_home(activation->code, access.result)->first_owner);
        if (!home) return XR_RBC_INVALID;
        XrtManagedHeader *gate = xrt_native_once_gate_new(source);
        if (!gate) return rbc_failure_pending;
        xrt_managed_home_store(home, gate);
        break;
    }
    case XR_RBC_VALUE_HOST_ONCE_ACQUIRE: {
        if (stack->guarded_wait) {
            const XrtTaskResult dependency = stack->guarded_dependency;
            stack->resuming_wait = false;
            stack->guarded_wait = false;
            stack->guarded_dependency = (XrtTaskResult){0};
            if (xrt_native_once_gate_finish(&stack->once_wait, dependency, source)) return rbc_failure_pending;
            break;
        }
        if (rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
        const XrtManagedHeader *gate = NULL;
        RbcValueOrigin origin = rbc_value_origin(activation, access.source);
        const XrLirValueHome *home = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
        status = rbc_value_borrow_header(origin, home, &gate);
        if (status != XRT_MANAGED_OK) break;
        if (xrt_native_once_gate_acquire((XrtManagedHeader *)gate, &stack->once_wait, source)) {
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            break;
        }
        stack->guarded_wait = true;
        stack->scheduler = xrt_execution_tasks();
        stack->task_wait = stack->once_wait.channel.ready;
        stack->task_wait_source = source;
        stack->frames[stack->depth - 1].pc = pc - 1;
        return XR_RBC_OK;
    }
    case XR_RBC_VALUE_CHECKED_PIPE_CALL:
        return rbc_value_checked_pipe_call(module, stack, activation, access, pc, source);
    case XR_RBC_VALUE_CHECKED_PIPE_OPEN:
        status = rbc_value_host_pipe_open(module, stack, activation, access.result, source,
            &stack->slots[stack->frames[activation->depth - 1].base + access.window].bits,
            access.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_PIPE_OPEN:
        status = rbc_value_host_pipe_open(module, stack, activation, access.result, source, NULL, false);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_CHECKED_CAPTURE_NEW: {
        XrtManagedStatus created = rbc_value_inline_step(module, stack, activation, rbc_capture_new_access(access),
            source, NULL);
        if (created != XRT_MANAGED_OK)
            xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(created), source);
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = created != XRT_MANAGED_OK;
        break;
    }
    case XR_RBC_VALUE_CHECKED_CAPTURE_BYTE: {
        RbcValueOrigin origin = rbc_value_origin(activation, access.source);
        const XrLirValueHome *home = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
        const XrtManagedHeader *array = NULL;
        XrtManagedStatus loaded = rbc_value_borrow_header(origin, home, &array);
        if (loaded == XRT_MANAGED_OK) {
            uint8_t byte;
            const XrRbcRegister *index = rbc_value_register(stack, activation, access.index);
            loaded = xrt_native_capture_byte_get(array, xr_rbc_signed(index->bits), &byte);
            if (loaded == XRT_MANAGED_OK)
                rbc_value_register(stack, activation, access.result)->bits = byte;
        }
        if (loaded != XRT_MANAGED_OK)
            xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(loaded), source);
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = loaded != XRT_MANAGED_OK;
        break;
    }
    case XR_RBC_VALUE_CHECKED_PROCESS_WAIT: {
        RbcValueOrigin origin = rbc_value_origin(activation, access.source);
        const XrLirValueHome *home = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
        const XrtManagedHeader *owner = NULL;
        XrtManagedStatus borrowed = home ? rbc_value_borrow_header(origin, home, &owner) : XRT_MANAGED_ARGUMENT;
        const XrLirValueHome *receiver = rbc_value_home(activation->code, access.source);
        XrtBoundClass binding = {0};
        if (borrowed == XRT_MANAGED_OK)
            borrowed = stack->layout ? xrt_module_layout_class(stack->layout, receiver->type, &binding) :
                xrt_value_image_class(rbc_value_plan_owner(stack)->plans, receiver->type, &binding);
        XrRbcFrame *frame = &stack->frames[activation->depth - 1];
        if (borrowed != XRT_MANAGED_OK) {
            xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(borrowed), source);
            stack->slots[frame->base + access.window].bits = 1;
            break;
        }
        const XrtClassFieldAccess process = {(XrtManagedHeader *)owner, binding.plan, 0};
        int64_t code = 0;
        bool completed = xrt_host_process_wait_bound_checked(&process, &stack->sleep,
            stack->guarded_dependency, &code, source);
        stack->resuming_wait = false;
        stack->guarded_dependency = (XrtTaskResult){0};
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        stack->guarded_wait = stack->sleep.ready != 0;
        if (stack->guarded_wait) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->sleep.ready;
            stack->task_wait_source = source;
            frame->pc = pc - 1;
            return XR_RBC_OK;
        }
        if (completed) rbc_value_register(stack, activation, access.result)->bits = (uint64_t)code;
        stack->slots[frame->base + access.window].bits = !completed;
        break;
    }
    case XR_RBC_VALUE_CHECKED_CAPTURE_EMPTY: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        XrtManagedHeader *made = NULL;
        XrtManagedStatus created = xrt_native_array_empty_checked(XRT_BACKING_ARRAY_U8, &made);
        created = rbc_value_store_owner(activation, home->first_owner, created, made);
        if (created == XRT_MANAGED_OK) activation->backings_ready = true;
        else xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(created), source);
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = created != XRT_MANAGED_OK;
        break;
    }
    case XR_RBC_VALUE_CHECKED_CAPTURE_PUSH: {
        XrtManagedStatus updated = rbc_value_array_step(module, stack, activation, rbc_capture_push_access(access), source);
        if (updated != XRT_MANAGED_OK)
            xrt_execution_pipe_cleanup_failure(xrt_managed_value_status(updated), source);
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = updated != XRT_MANAGED_OK;
        break;
    }
    case XR_RBC_VALUE_CHECKED_PIPE_READ:
    case XR_RBC_VALUE_HOST_PIPE_READ: case XR_RBC_VALUE_HOST_PIPE_WRITE: {
        const bool checked = access.operation == XR_RBC_VALUE_CHECKED_PIPE_READ;
        bool begun = true;
        bool write = access.operation == XR_RBC_VALUE_HOST_PIPE_WRITE;
        if (stack->guarded_wait) {
            stack->resuming_wait = false;
            xrt_native_pipe_resume(&stack->pipe_wait, stack->guarded_dependency);
            stack->guarded_dependency = (XrtTaskResult){0};
        } else {
            if (!checked && rbc_cancel_point(module, stack, source)) return rbc_failure_pending;
            int64_t token = xr_rbc_signed(rbc_value_register(stack, activation, access.source)->bits);
            if (write) {
                const XrtManagedHeader *bytes = NULL;
                RbcValueOrigin origin = rbc_value_origin(activation, access.other);
                const XrLirValueHome *home = origin.activation ? rbc_value_home(origin.activation->code, origin.value) : NULL;
                status = rbc_value_borrow_header(origin, home, &bytes);
                if (status == XRT_MANAGED_OK)
                    status = xrt_native_pipe_write_begin(&stack->pipe_wait, token, bytes, source);
            } else {
                const uint32_t operand = checked ? access.index : access.other;
                int64_t length = xr_rbc_signed(rbc_value_register(stack, activation, operand)->bits);
                if (checked) begun = xrt_native_pipe_read_begin_checked(&stack->pipe_wait, token, length,
                    (XrtTaskResult){0}, source);
                else status = xrt_native_pipe_read_begin(&stack->pipe_wait, token, length, source);
            }
        }
        if (status != XRT_MANAGED_OK) break;
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        stack->guarded_wait = stack->pipe_wait.ready != NULL;
        if (stack->guarded_wait) {
            stack->scheduler = xrt_execution_tasks();
            stack->task_wait = stack->pipe_wait.ready;
            stack->task_wait_source = source;
            stack->frames[stack->depth - 1].pc = pc - 1;
            return XR_RBC_OK;
        }
        if (write) {
            XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
            result->bits = (uint64_t)xrt_native_pipe_write_finish(&stack->pipe_wait, source);
        } else {
            const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
            if (checked) {
                const XrtNativeFileResult output = {activation->frame, home->first_owner, home->temporary_first_owner, home->offset};
                const size_t offset = home->temporary_offset + offsetof(XrtHostNullableOwner, owner);
                const bool completed = begun && xrt_native_pipe_read_finish_checked(&stack->pipe_wait, &output, offset, source);
                if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
                stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = !completed;
            } else {
                XrtManagedHeader *made = xrt_native_pipe_read_finish(&stack->pipe_wait, source);
                if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
                status = rbc_value_store_nullable(activation, home, XRT_MANAGED_OK, made);
            }
        }
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_PIPE_CLOSE: {
        const XrRbcRegister *input = rbc_value_register(stack, activation, access.source);
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!input || !output) return XR_RBC_INVALID;
        int64_t token;
        memcpy(&token, &input->bits, sizeof(token));
        if (access.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE) {
            const XrRbcRegister *write = rbc_value_register(stack, activation, access.other);
            if (!write) return XR_RBC_INVALID;
            output->bits = xrt_native_exec_pipe_close(token, xr_rbc_signed(write->bits), source);
        } else if (access.index == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE)
            output->bits = xrt_native_exec_pipe_close_write(token, source);
        else output->bits = xrt_native_pipe_close(token, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_TEXT_RESULT:
        status = rbc_value_host_text_result(module, stack, activation, access, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_DIRECTORY:
        status = rbc_value_host_directory(stack, activation, access, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_CHECKED_RESULT:
    case XR_RBC_VALUE_CHECKED_ERROR:
        status = rbc_value_checked_receive(stack,&stack->frames[activation->depth - 1],activation->code,access);
        break;
    case XR_RBC_VALUE_CHECKED_CHANNEL_FIELD: {
        XrRbcValueAccess field = {.operation=XR_RBC_VALUE_RECORD_FIELD,.index=access.index,
            .source=access.source,.result=access.result};
        XrtManagedStatus checked = rbc_value_inline_step(module,stack,activation,field,source,NULL);
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits = (uint64_t)checked;
        break;
    }
    case XR_RBC_VALUE_GUARDED_CLASS_SLOT_READ: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.source);
        if (!home) return XR_RBC_INVALID;
        const XrtManagedHeader *receiver = NULL;
        status = rbc_value_borrow_header(rbc_value_origin(activation, access.source), home, &receiver);
        XrtBoundClass binding = {0};
        if (status == XRT_MANAGED_OK)
            status = stack->layout ? xrt_module_layout_class(stack->layout, home->type, &binding) :
                xrt_value_image_class(rbc_value_plan_owner(stack)->plans, home->type, &binding);
        if (status != XRT_MANAGED_OK) break;
        XrtValueKind kind = rbc_value_kind(module, activation->code, access.result);
        if (kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64) {
            const XrLirValueHome *destination = rbc_value_home(activation->code, access.result);
            status = xrt_guarded_slot_owner_read(receiver, binding.plan, access.index,
                access.first, access.other, access.count != 0, source, activation->frame, destination->first_owner, kind);
        } else {
            XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
            if (!result) return XR_RBC_INVALID;
            int64_t value;
            status = xrt_guarded_slot_read(receiver, binding.plan, access.index, access.first, access.other,
                access.count != 0, source, &value);
            if (status == XRT_MANAGED_OK) memcpy(&result->bits, &value, sizeof(value));
        }
        break;
    }
    case XR_RBC_VALUE_PROTECTED_SLOT_READ: {
        RbcValueOrigin origin = rbc_value_origin(activation, access.source);
        if (!origin.activation) return XR_RBC_INVALID;
        const XrtManagedHeader *owner = NULL;
        status = rbc_value_borrow_header(origin, rbc_value_home(origin.activation->code, origin.value), &owner);
        if (status != XRT_MANAGED_OK) break;
        XrtValueKind kind = rbc_value_kind(module, activation->code, access.result);
        if (kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64) {
            const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
            xrt_native_protected_owner_read(activation->frame, home->temporary_first_owner, (XrtManagedHeader *)owner,
                kind, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            status = rbc_value_publish_leaf(activation, access.result);
        } else {
            XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
            if (!result) return XR_RBC_INVALID;
            int64_t value = xrt_native_protected_i64_read((XrtManagedHeader *)owner, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
            memcpy(&result->bits, &value, sizeof(value));
        }
        break;
    }
    case XR_RBC_VALUE_PROTECTED_SLOT_NEW: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.result);
        if (!home) return XR_RBC_INVALID;
        XrtBoundClass binding = {0};
        status = stack->layout ? xrt_module_layout_class(stack->layout, home->type, &binding) :
            xrt_value_image_class(rbc_value_plan_owner(stack)->plans, home->type, &binding);
        if (status != XRT_MANAGED_OK) break;
        XrtValueKind kind = rbc_value_kind(module, activation->code, access.source);
        if (kind == XRT_VALUE_STRING || kind == XRT_VALUE_ARRAY_I64) {
            const XrtManagedHeader *initial = NULL;
            if (kind == XRT_VALUE_STRING) {
                const XrtStringBacking *string = NULL;
                status = rbc_value_string_borrow(activation, access.source, &string);
                if (status == XRT_MANAGED_OK) initial = &string->managed;
            } else status = rbc_value_array_borrow(stack, activation, access.source, &initial);
            if (status == XRT_MANAGED_OK)
                status = xrt_protected_owner_create(activation->frame, home->temporary_first_owner, binding.ops,
                    kind, (XrtManagedHeader *)initial);
        } else {
            const XrRbcRegister *input = rbc_value_register(stack, activation, access.source);
            if (!input) return XR_RBC_INVALID;
            int64_t initial;
            memcpy(&initial, &input->bits, sizeof(initial));
            status = xrt_protected_i64_create(activation->frame, home->temporary_first_owner, binding.ops, initial);
        }
        if (status == XRT_MANAGED_OK) status = rbc_value_publish_leaf(activation, access.result);
        break;
    }
    case XR_RBC_VALUE_CLEANUP_CLASS_BOOL_CLEAR: case XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE: case XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW: {
        const XrLirValueHome *home = rbc_value_home(activation->code, access.source);
        const XrtManagedHeader *owner = NULL;
        XrtBoundClass binding = {0};
        status = home ? rbc_value_borrow_header(rbc_value_origin(activation, access.source), home, &owner)
            : XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK)
            status = stack->layout ? xrt_module_layout_class(stack->layout, home->type, &binding) :
                xrt_value_image_class(rbc_value_plan_owner(stack)->plans, home->type, &binding);
        if (status != XRT_MANAGED_OK) break;
        if (access.operation != XR_RBC_VALUE_CLASS_ATOMIC_I64_RMW) {
            status = xrt_class_atomic_release(owner, binding.plan, access.other, access.index,
                access.operation == XR_RBC_VALUE_CLEANUP_CLASS_READ_RELEASE, source);
        } else {
            const XrRbcRegister *input = rbc_value_register(stack, activation, access.other);
            XrRbcRegister *result = rbc_value_register(stack, activation, access.result);
            if (!input || !result) return XR_RBC_INVALID;
            int64_t operand, previous;
            memcpy(&operand, &input->bits, sizeof(operand));
            status = xrt_class_atomic_i64_rmw(owner, binding.plan, access.index, operand,
                access.count != 0, access.first, source, &previous);
            if (status == XRT_MANAGED_OK) memcpy(&result->bits, &previous, sizeof(previous));
        }
        break;
    }
    case XR_RBC_VALUE_CHECKED_NULLABLE_I64_UNWRAP:
        status = rbc_value_inline_step(module, stack, activation, access, source, NULL);
        break;
    case XR_RBC_VALUE_CHECKED_DIRECT_CALL:
        return rbc_value_checked_direct_call(module, stack, activation, access, pc, source);
    case XR_RBC_VALUE_CLASS_ARRAY_PUSH_STATUS: {
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!output) return XR_RBC_INVALID;
        XrRbcValueAccess edit = access;
        edit.operation = XR_RBC_VALUE_CLASS_ARRAY_PUSH;
        edit.result = 0;
        XrtManagedStatus checked = rbc_value_inline_step(module, stack, activation, edit, source, NULL);
        output->bits = xrt_native_managed_call_status(checked, source);
        break;
    }
    case XR_RBC_VALUE_CHECKED_CLASS_ARRAY_PUSH: case XR_RBC_VALUE_CHECKED_CLASS_ARRAY_SHIFT_I64: {
        XrRbcValueAccess edit;
        if (!rbc_value_checked_class_edit(activation->code, access, &edit)) return XR_RBC_INVALID;
        bool cancelled = false;
        XrtManagedStatus checked = rbc_value_inline_step(module, stack, activation, edit, source, &cancelled);
        stack->slots[stack->frames[activation->depth - 1].base + access.window].bits =
            cancelled ? XRT_ARRAY_I64_SHIFT_CANCELLED : (uint64_t)checked;
        break;
    }
    case XR_RBC_VALUE_CHECKED_EMPTY_ARRAY:
        status = rbc_value_checked_empty_array(module,stack,activation,access);
        break;
    case XR_RBC_VALUE_CHECKED_TASK_AGGREGATE:
        status = rbc_value_checked_task_aggregate(module,stack,activation,access,source);
        break;
    case XR_RBC_VALUE_CHECKED_ARRAY_PUSH: {
        XrRbcRegister *output = rbc_value_register(stack,activation,access.result);
        if (!output) status = XRT_MANAGED_ARGUMENT;
        else {
            access.operation = XR_RBC_VALUE_ARRAY;
            access.result = 0;
            output->bits = rbc_value_array_step(module,stack,activation,access,source);
        }
        break;
    }
    case XR_RBC_VALUE_MANAGED_FAILURE:
        return rbc_value_report_managed_failure(stack,&stack->frames[activation->depth - 1],activation->code,access,source);
    case XR_RBC_VALUE_HOST_DIRECTORY_FRAME:
    case XR_RBC_VALUE_HOST_DIRECTORY_NEXT_CHECKED:
    case XR_RBC_VALUE_HOST_DIRECTORY_CLOSE_CHECKED:
    case XR_RBC_VALUE_HOST_DIRECTORY_RETURN_GUARD:
    case XR_RBC_VALUE_HOST_DIRECTORY_FAIL:
        status = rbc_value_checked_directory(module,stack,activation,access,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_CLOSE: {
        const XrRbcRegister *operand = rbc_value_register(stack, activation, access.source);
        if (!operand) status = XRT_MANAGED_ARGUMENT;
        else {
            int64_t token;
            memcpy(&token, &operand->bits, sizeof(token));
            xrt_native_host_directory_cleanup_close(token, source);
            if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        }
        break;
    }
    case XR_RBC_VALUE_HOST_DIRECTORY_CLEANUP_POLL:
        xrt_native_host_directory_cleanup_poll(source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_PIPE_CLEANUP_CLOSE: {
        const XrRbcRegister *read = rbc_value_register(stack, activation, access.source);
        const XrRbcRegister *write = rbc_value_register(stack, activation, access.other);
        if (!read || !write) status = XRT_MANAGED_ARGUMENT;
        else if (xrt_native_exec_pipe_cleanup_close(xr_rbc_signed(read->bits), xr_rbc_signed(write->bits), source)
                != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_HOST_PIPE_CLEANUP_FINISH:
        if (xrt_native_exec_pipe_cleanup_finish() != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_HOST_PATH_BOOL: {
        const XrtStringBacking *path = NULL, *destination = NULL;
        status = rbc_value_string_borrow(activation, access.source, &path);
        if (status == XRT_MANAGED_OK && access.other)
            status = rbc_value_string_borrow(activation, access.other, &destination);
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!output) status = XRT_MANAGED_ARGUMENT;
        if (status == XRT_MANAGED_OK)
            output->bits = access.other ? xrt_native_host_path_pair_bool(access.index, path, destination, source) :
                xrt_native_host_path_bool(access.index, path, source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    }
    case XR_RBC_VALUE_I64_TRY_PARSE:
    case XR_RBC_VALUE_F64_TRY_PARSE:
    case XR_RBC_VALUE_BOOL_TRY_PARSE: {
        const XrtStringBacking *string = NULL;
        RbcValuePayload destination;
        status = rbc_value_string_borrow(activation, access.source, &string);
        if (status == XRT_MANAGED_OK)
            status = rbc_value_payload(module, stack, (RbcValueOrigin){activation, access.result}, &destination);
        if (status == XRT_MANAGED_OK) {
            int64_t parsed_i64 = 0;
            double parsed_f64 = 0.0;
            bool parsed_bool = false;
            const void *parsed = &parsed_i64;
            bool some;
            if (access.operation==XR_RBC_VALUE_BOOL_TRY_PARSE) {
                some = xrt_native_string_try_parse_bool(string, &parsed_bool);
                parsed = &parsed_bool;
            } else if (access.operation==XR_RBC_VALUE_I64_TRY_PARSE) {
                some = xrt_native_string_try_parse_i64(string, &parsed_i64);
            } else {
                some = xrt_native_string_try_parse_f64(string, &parsed_f64);
                parsed = &parsed_f64;
            }
            /* The optional payload is exactly the element scalar of the
             * admitted home. Deriving the copy width from that layout keeps the
             * one-byte bool payload (at offset one of a two-byte value) from
             * being written as an eight-byte scalar. */
            size_t parsed_size = destination.packed.physical.size -
                destination.packed.physical.alignment;
            memset(destination.address, 0, destination.size);
            if (some) {
                memcpy(destination.address + destination.packed.physical.alignment, parsed, parsed_size);
                destination.address[0] = 1;
            }
        }
        break;
    }
    case XR_RBC_VALUE_PRINT:
        status=rbc_value_print(stack,activation,access,source);
        if (status==XRT_MANAGED_OK && xrt_exec_current()->status!=XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_STRING_LENGTH:
    case XR_RBC_VALUE_STRING_BYTE_LENGTH: {
        const XrtStringBacking *string=NULL;
        status=rbc_value_string_borrow(activation,access.source,&string);
        if (status==XRT_MANAGED_OK) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            size_t length = access.operation == XR_RBC_VALUE_STRING_BYTE_LENGTH ? string->length : string->runes;
            if (!output) status=XRT_MANAGED_ARGUMENT;
            else if (length>INT64_MAX) status=XRT_MANAGED_OVERFLOW;
            else output->bits=(uint64_t)length;
        }
        break;
    }
    case XR_RBC_VALUE_STRING_INDEX_OF: {
        const XrtStringBacking *text=NULL,*search=NULL;
        status=rbc_value_string_borrow(activation,access.source,&text);
        if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&search);
        if (status==XRT_MANAGED_OK) {
            XrRbcRegister *start=rbc_value_register(stack,activation,access.index);
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!start || !output) status=XRT_MANAGED_ARGUMENT;
            else {
                int64_t from;
                memcpy(&from,&start->bits,sizeof(from));
                XrtExec *exec=xrt_exec_current();
                output->bits=(uint64_t)xrt_native_string_index_of(exec,text,search,from,source);
                if (XR_UNLIKELY(exec->status != XRT_STATUS_OK)) return rbc_failure_pending;
            }
        }
        break;
    }
    case XR_RBC_VALUE_STRING_ORDER: {
        const XrtStringBacking *left=NULL,*right=NULL;
        status=rbc_value_string_borrow(activation,access.source,&left);
        if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&right);
        if (status==XRT_MANAGED_OK) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!output) status=XRT_MANAGED_ARGUMENT;
            else {
                XrtExec *exec=xrt_exec_current();
                int32_t order=xrt_native_string_order(exec,left,right,source);
                if (XR_UNLIKELY(exec->status != XRT_STATUS_OK)) return rbc_failure_pending;
                bool result=access.index==XR_LIR_LT ? order<0 : access.index==XR_LIR_LE ? order<=0 :
                    access.index==XR_LIR_GT ? order>0 : order>=0;
                output->bits=result ? 1u : 0u;
            }
        }
        break;
    }
    case XR_RBC_VALUE_STRING_LAST_INDEX_OF: {
        const XrtStringBacking *text=NULL,*search=NULL;
        status=rbc_value_string_borrow(activation,access.source,&text);
        if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&search);
        if (status==XRT_MANAGED_OK) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!output) status=XRT_MANAGED_ARGUMENT;
            else {
                XrtExec *exec=xrt_exec_current();
                output->bits=(uint64_t)xrt_native_string_last_index_of(exec,text,search,source);
                if (XR_UNLIKELY(exec->status != XRT_STATUS_OK)) return rbc_failure_pending;
            }
        }
        break;
    }
    case XR_RBC_VALUE_STRING_TEST: {
        const XrtStringBacking *text=NULL,*pattern=NULL;
        status=rbc_value_string_borrow(activation,access.source,&text);
        if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&pattern);
        if (status==XRT_MANAGED_OK) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!output) status=XRT_MANAGED_ARGUMENT;
            else {
                XrtExec *exec=xrt_exec_current();
                output->bits=xrt_native_string_test(exec,text,pattern,access.index,source) ? 1u : 0u;
                if (XR_UNLIKELY(exec->status != XRT_STATUS_OK)) return rbc_failure_pending;
            }
        }
        break;
    }
    case XR_RBC_VALUE_UNICODE_PROPERTY_ID: {
        const XrtStringBacking *name = NULL;
        status = rbc_value_string_borrow(activation, access.source, &name);
        if (status == XRT_MANAGED_OK) {
            XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
            if (!output) status = XRT_MANAGED_ARGUMENT;
            else output->bits = (uint64_t)xrt_native_unicode_property_id(name, source);
        }
        break;
    }
    case XR_RBC_VALUE_UNICODE_HAS_PROPERTY: {
        const XrRbcRegister *codepoint = rbc_value_register(stack, activation, access.source);
        const XrRbcRegister *property = rbc_value_register(stack, activation, access.other);
        XrRbcRegister *output = rbc_value_register(stack, activation, access.result);
        if (!codepoint || !property || !output) status = XRT_MANAGED_ARGUMENT;
        else output->bits = xrt_native_unicode_has_property(xr_rbc_signed(codepoint->bits), xr_rbc_signed(property->bits));
        break;
    }
    case XR_RBC_VALUE_STRING_EQUAL:
    case XR_RBC_VALUE_STRING_NOT_EQUAL: {
        const XrtStringBacking *left=NULL,*right=NULL;
        status=rbc_value_string_borrow(activation,access.source,&left);
        if (status==XRT_MANAGED_OK) status=rbc_value_string_borrow(activation,access.other,&right);
        if (status==XRT_MANAGED_OK) {
            XrRbcRegister *output=rbc_value_register(stack,activation,access.result);
            if (!output) status=XRT_MANAGED_ARGUMENT;
            else {
                bool equal=left->length==right->length &&
                    (!left->length || !memcmp(left->bytes,right->bytes,left->length));
                output->bits=access.operation==XR_RBC_VALUE_STRING_NOT_EQUAL ? !equal : equal;
            }
        }
        break;
    }
    case XR_RBC_VALUE_STATE_READ:
    case XR_RBC_VALUE_STATE_WRITE:
    case XR_RBC_VALUE_STATE_CONSTRUCT:
    case XR_RBC_VALUE_STATE_INITIALIZE:
    case XR_RBC_VALUE_STATE_GROUP_INITIALIZE:
        status=rbc_value_state(module,stack,activation,access);
        break;
    case XR_RBC_VALUE_EDGE:
        status=rbc_value_edge(module,stack,activation,access);
        break;
    case XR_RBC_VALUE_ARRAY:
    case XR_RBC_VALUE_BINDING_NEW:
    case XR_RBC_VALUE_BINDING_READ:
    case XR_RBC_VALUE_BINDING_WRITE:
    case XR_RBC_VALUE_BINDING_DROP:
        status=rbc_value_array_step(module,stack,activation,access,source);
        /* Negative lengths are arithmetic errors. Element indices keep
         * their distinct bounds diagnostic. */
        if (status == XRT_MANAGED_BOUNDS && access.operation == XR_RBC_VALUE_ARRAY &&
            (access.index == XR_LIR_ARRAY_OP_REPEAT || access.index == XR_LIR_ARRAY_OP_WITH_CAPACITY ||
                access.index == XR_LIR_ARRAY_OP_RESERVE)) return rbc_fail_typed(422, source);
        break;
    case XR_RBC_VALUE_ARRAY_HOLD:
    case XR_RBC_VALUE_ARRAY_UNHOLD:
    case XR_RBC_VALUE_ARRAY_HELD_WRITE:
        status=rbc_value_array_held(module,stack,activation,access,pc,source);
        break;
    case XR_RBC_VALUE_STRING_HOLD:
    case XR_RBC_VALUE_STRING_UNHOLD:
    case XR_RBC_VALUE_STRING_HELD_APPEND:
        status=rbc_value_string_held(activation,access,source);
        break;
    case XR_RBC_VALUE_MAP:
        status=rbc_value_map_step(module,stack,activation,access,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_SET:
        status=rbc_value_set_step(module,stack,activation,access,source);
        if (access.index == XR_LIR_SET_DISPLAY && xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_MAP_LITERAL:
        status=rbc_value_map_literal(module,stack,activation,access,source);
        if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_RECORD_NEW:
    case XR_RBC_VALUE_RECORD_FIELD:
    case XR_RBC_VALUE_CLASS_NEW:
    case XR_RBC_VALUE_CLASS_FIELD:
    case XR_RBC_VALUE_NULLABLE_NONE:
    case XR_RBC_VALUE_NULLABLE_SOME:
    case XR_RBC_VALUE_NULLABLE_IS_SOME:
    case XR_RBC_VALUE_NULLABLE_UNWRAP:
    case XR_RBC_VALUE_SUM_NEW:
    case XR_RBC_VALUE_SUM_TAG:
    case XR_RBC_VALUE_SUM_GET:
    case XR_RBC_VALUE_SUM_TAKE:
    case XR_RBC_VALUE_SUM_WIDEN:
    case XR_RBC_VALUE_CLASS_SCALAR_WRITE:
    case XR_RBC_VALUE_CLASS_REFERENCE_CLEAR:
    case XR_RBC_VALUE_CLASS_STRING_WRITE:
    case XR_RBC_VALUE_CLASS_ARRAY_WRITE:
    case XR_RBC_VALUE_CLASS_ARRAY_PUSH:
    case XR_RBC_VALUE_CLASS_ARRAY_REPEAT_BYTES:
    case XR_RBC_VALUE_CLASS_ARRAY_SET:
        status=rbc_value_inline_step(module,stack,activation,access,source,NULL);
        if ((access.operation == XR_RBC_VALUE_SUM_NEW || access.operation == XR_RBC_VALUE_NULLABLE_UNWRAP) &&
            xrt_exec_current()->status != XRT_STATUS_OK)
            return rbc_failure_pending;
        break;
    case XR_RBC_VALUE_CLASS_ARRAY_SHIFT_I64: {
        bool cancelled = false;
        status = rbc_value_inline_step(module, stack, activation, access, source, &cancelled);
        if (status == XRT_MANAGED_OK && cancelled) {
            xrt_native_task_cancel_fail(source);
            return rbc_failure_pending;
        }
        break;
    }
    case XR_RBC_VALUE_DISPLAY:
        status=rbc_value_display(module,stack,activation,access,source);
        break;
    default:
        return XR_RBC_INVALID;
    }
    if (status!=XRT_MANAGED_OK) return rbc_fail_managed(status,source);
    stack->frames[stack->depth-1].pc=pc;
    return XR_RBC_OK;
}

/* A verified local edit has no forwarding word.
 * Its cold transaction can replace the backing, but cannot change the VM
 * cursor, activation, or register bank. */
static XR_NOINLINE XrRbcStatus xr_rbc_map_edit_step(const XrRbcModule *module,
    XrRbcStack *stack, uint32_t index, size_t pc) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if (!activation || activation->depth != stack->depth)
        return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    if (!activation->owned_code || index >= activation->code->access_count) return XR_RBC_INVALID;
    XrRbcValueAccess access = activation->code->accesses[index];
    if (activation->backings_ready) {
        const uint32_t *args = rbc_value_arguments(activation->code, access);
        bool applied = false;
        XrtManagedStatus status = rbc_value_map_edit_local(stack, activation, access, args, &applied);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, rbc_value_source(module, stack, pc));
        if (applied) return XR_RBC_OK;
    }
    uint32_t source = rbc_value_source(module, stack, pc);
    XrtManagedStatus status = rbc_value_map_step(module, stack, activation, access, source);
    if (xrt_exec_current()->status != XRT_STATUS_OK) return rbc_failure_pending;
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    return XR_RBC_OK;
}

/* Plain local owner words. Admission proved every static premise the
 * generic step would re-derive: a local single-Header home and a direct
 * origin. Only an activation that is not yet current takes
 * the generic step, which enters it and performs the same operation. */
static inline RbcValueActivation *rbc_value_owner_activation(XrRbcStack *stack, uint32_t index) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if (!activation || activation->depth != stack->depth || !activation->owned_code ||
        index >= activation->code->access_count) return NULL;
    return activation;
}
static XR_NOINLINE XrRbcStatus xr_rbc_owner_drop_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    XrtManagedStatus status = xrt_managed_frame_local_drop(&activation->frame_locations,
        activation->code->homes->values[access->source].first_owner);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, rbc_value_source(module, stack, pc));
    return XR_RBC_OK;
}
static XR_NOINLINE XrRbcStatus xr_rbc_owner_copy_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    const XrLirValueHome *homes = activation->code->homes->values;
    XrtManagedStatus status = xrt_managed_frame_local_replace(&activation->frame_locations,
        homes[access->result].first_owner, homes[access->source].first_owner, true);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, rbc_value_source(module, stack, pc));
    return XR_RBC_OK;
}
/* The direct Header move refuses any Frame state it cannot publish at once;
 * the generic edge transaction then handles that state. */
static XR_NOINLINE XrRbcStatus xr_rbc_owner_edge_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (activation) {
        XrRbcValueAccess access = activation->code->accesses[index];
        if (rbc_value_edge_move_header(stack, activation, access, &activation->code->homes->edges[access.index]))
            return XR_RBC_OK;
    }
    return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
}

/* The Header of an owner word's resolved read operand: a local owner's or
 * literal keeper's own field, or a borrowed formal's through the caller owner
 * field its owner call recorded. NULL sends the word to the generic step,
 * which resolves the same operand. */
static inline const XrtManagedHeader *rbc_value_plan_header(const RbcValueActivation *activation,
    XrRbcOwnerOperand at) {
    /* A borrowed literal is the execution's String; empty until first use. */
    if (at.offset == XR_RBC_OWNER_LITERAL) return activation->literals ? activation->literals[at.slot] : NULL;
    const XrtManagedFrameLocations *locations = &activation->frame_locations;
    size_t slot = at.slot, offset = at.offset;
    if (at.offset == UINT32_MAX) {
        const RbcFormalOwner *formal = &activation->formal_owners[at.slot];
        locations = formal->locations;
        if (!locations) return NULL;
        slot = formal->slot;
        offset = locations->slots[slot].owner_offset;
    }
    XR_DCHECK(locations->payload && slot < locations->slot_count && locations->slots[slot].owner_offset == offset,
        "a resolved owner operand names its Frame slot");
    return *(XrtManagedHeader *const *)((const uint8_t *)locations->payload + offset);
}
static inline const XrtManagedHeader *rbc_value_operand_header(const RbcValueActivation *activation,
    uint32_t index, uint32_t operand) {
    const XrRbcOwnerPlan *plans = activation->code->owner_plans;
    return plans ? rbc_value_plan_header(activation, plans[index].operands[operand]) : NULL;
}
static inline XrtBackingArrayKind rbc_value_owner_array_kind(const RbcValueActivation *activation, uint32_t value) {
    return xrt_backing_array_kind_from_value(
        activation->image->types[activation->code->homes->values[value].type - 1].kind);
}
static XR_NOINLINE XrRbcStatus xr_rbc_array_get_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueCode *code = activation->code;
    const XrRbcValueAccess *access = &code->accesses[index];
    const uint32_t *args = rbc_value_arguments(code, *access);
    const XrtArrayBacking *array = (const XrtArrayBacking *)rbc_value_operand_header(activation, index, 0);
    if (!array) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcRegister *position = rbc_value_register(stack, activation, args[1]);
    XrtBackingArrayKind kind = rbc_value_owner_array_kind(activation, args[0]);
    XrtArrayItem item;
    XrtManagedStatus status = XRT_MANAGED_ARGUMENT;
    if (position) {
        int64_t at; memcpy(&at, &position->bits, sizeof(at));
        status = xrt_array_backing_get(array, kind, at, &item);
    }
    if (status == XRT_MANAGED_OK && kind == XRT_BACKING_ARRAY_STRING) {
        status = xrt_managed_frame_local_store(&activation->frame_locations,
            code->homes->values[access->result].first_owner, &item.value.string->managed);
    } else if (status == XRT_MANAGED_OK) {
        XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
        if (!output) status = XRT_MANAGED_ARGUMENT;
        else if (kind == XRT_BACKING_ARRAY_F64) memcpy(&output->bits, &item.value.f64, sizeof(item.value.f64));
        else if (kind == XRT_BACKING_ARRAY_BOOL || kind == XRT_BACKING_ARRAY_U8) output->bits = item.value.u8;
        else if (kind == XRT_BACKING_ARRAY_U32) output->bits = item.value.u32;
        else output->bits = kind == XRT_BACKING_ARRAY_U64 ? item.value.u64 : (uint64_t)item.value.i64;
    }
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, rbc_value_source(module, stack, pc));
    return XR_RBC_OK;
}
/* The slot of a plain local owner in an owned activation's own Frame view,
 * or SIZE_MAX. Owner words use it for a value that lives in another
 * activation, such as a caller's argument or call destination, whose code
 * was admitted separately. */
static inline size_t rbc_value_local_slot(const RbcValueActivation *activation, uint32_t value) {
    if (!activation || !activation->owned_code || !activation->frame) return SIZE_MAX;
    const XrLirValueHomes *homes = activation->code->homes;
    const XrtManagedFrameLocations *locations = &activation->frame_locations;
    if (!homes || !value || value > homes->value_count || (homes->bindings && homes->bindings[value].type) ||
        locations->frame != activation->frame) return SIZE_MAX;
    const XrLirValueHome *home = &homes->values[value];
    if (home->parameter || home->borrow_source || home->owner_count != 1 || home->byte_count ||
        home->size != sizeof(XrtManagedHeader *) || home->offset == SIZE_MAX ||
        home->first_owner >= locations->slot_count || locations->slots[home->first_owner].owner_offset != home->offset)
        return SIZE_MAX;
    return home->first_owner;
}
/* A consumed formal whose actual is a plain local owner of its caller moves
 * that one Header into this activation's home. */
static XR_NOINLINE XrRbcStatus xr_rbc_owner_adopt_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (activation) {
        const XrRbcValueAccess *access = &activation->code->accesses[index];
        const XrLirValueHome *homes = activation->code->homes->values;
        uint32_t parameter = homes[access->source].parameter;
        const RbcFormalOwner *formal = parameter && parameter <= activation->code->parameter_count ?
            &activation->formal_owners[parameter - 1] : NULL;
        if (formal && formal->locations && xrt_managed_frame_local_transfer(&activation->frame_locations,
                homes[access->result].first_owner, formal->locations, formal->slot, false) == XRT_MANAGED_OK)
            return XR_RBC_OK;
        RbcValueOrigin origin = rbc_value_origin(activation, access->source);
        size_t from = origin.activation != activation ? rbc_value_local_slot(origin.activation, origin.value) : SIZE_MAX;
        if (from != SIZE_MAX && xrt_managed_frame_local_transfer(&activation->frame_locations,
                homes[access->result].first_owner, &origin.activation->frame_locations,
                from, false) == XRT_MANAGED_OK) return XR_RBC_OK;
    }
    return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
}
/* The owner stays in its one slot: hold loads its Header into the view
 * register, and unhold has nothing to write back because held writes update
 * the backing itself. */
static XR_NOINLINE XrRbcStatus xr_rbc_array_view_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc, bool hold) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    if (!hold) return XR_RBC_OK;
    const XrtManagedHeader *header = rbc_value_operand_header(activation, index, 0);
    if (!header) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    stack->slots[stack->frames[activation->depth - 1].base + activation->code->accesses[index].window].array =
        (XrtManagedHeader *)header;
    return XR_RBC_OK;
}
/* The view words of the current activation run inside the interpreter: an
 * unhold has nothing to write back, and a hold whose owner field is idle only
 * loads its Header into the view register. Every other case takes the step. */
static XR_AINLINE bool xr_rbc_array_view_inline(XrRbcStack *stack, uint32_t index, XrRbcRegister *registers,
    bool hold) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if (!activation || activation->depth != stack->depth || !activation->owned_code ||
        index >= activation->code->access_count) return false;
    if (!hold) return true;
    const XrRbcOwnerPlan *plans = activation->code->owner_plans;
    const XrtManagedHeader *header = plans ? rbc_value_plan_header(activation, plans[index].operands[0]) : NULL;
    if (!header) return false;
    registers[activation->code->accesses[index].window].array = (XrtManagedHeader *)header;
    return true;
}
/* The common i64 Map read runs inside the interpreter: compiler-owned code,
 * the current activation, two local owners in idle slots, a cached key hash,
 * a present key and a register result. Every other case, including a missing
 * key, takes the step below, which reports it. */
static XR_AINLINE bool xr_rbc_map_index_inline(XrRbcStack *stack, uint32_t index, XrRbcRegister *registers) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if (!activation || activation->depth != stack->depth || !activation->inline_owner_reads) return false;
    const XrRbcOwnerPlan *plan = &activation->code->owner_plans[index];
    if (plan->result == UINT32_MAX) return false;
    const XrtManagedHeader *map = rbc_value_plan_header(activation, plan->operands[0]);
    const XrtStringBacking *key = (const XrtStringBacking *)rbc_value_plan_header(activation, plan->operands[1]);
    int64_t value = 0;
    if (!map || !key || !atomic_load_explicit(&((XrtStringBacking *)key)->cached_hash, memory_order_relaxed) ||
        !xrt_map_lookup_i64(map, key, &value)) return false;
    memcpy(&registers[plan->result].bits, &value, sizeof(value));
    return true;
}
/* Every other owned case reads like the keyed read word: it borrows a formal
 * Map the call prepared, resolves the key and reports a missing one. */
static XR_NOINLINE XrRbcStatus xr_rbc_map_index_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    if (!rbc_value_owner_activation(stack, index))
        return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    return xr_rbc_map_read_step(module, stack, index, pc, UINT32_MAX);
}
/* A literal whose String this execution already remembered only needs the check. */
static XR_AINLINE bool xr_rbc_literal_borrow_inline(XrRbcStack *stack, uint32_t index) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    return activation && activation->depth == stack->depth && activation->inline_owner_reads &&
        rbc_value_plan_header(activation, activation->code->owner_plans[index].operands[0]);
}
static XR_NOINLINE XrRbcStatus xr_rbc_array_len_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    const XrtArrayBacking *array = (const XrtArrayBacking *)rbc_value_operand_header(activation, index, 0);
    if (!array) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
    XrtManagedStatus status = !output ? XRT_MANAGED_ARGUMENT :
        array->length > INT64_MAX ? XRT_MANAGED_OVERFLOW : XRT_MANAGED_OK;
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, rbc_value_source(module, stack, pc));
    output->bits = (uint64_t)array->length;
    return XR_RBC_OK;
}
static XR_NOINLINE XrRbcStatus xr_rbc_binding_copy_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    const XrLirValueHomes *homes = activation->code->homes;
    XrtManagedStatus status = xrt_managed_frame_local_replace(&activation->frame_locations,
        homes->values[access->result].first_owner, homes->bindings[access->source].first_owner, true);
    if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, rbc_value_source(module, stack, pc));
    return XR_RBC_OK;
}

static XR_NOINLINE XrRbcStatus xr_rbc_string_equal_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    const XrtStringBacking *left = (const XrtStringBacking *)rbc_value_operand_header(activation, index, 0);
    const XrtStringBacking *right = (const XrtStringBacking *)rbc_value_operand_header(activation, index, 1);
    if (!left || !right) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
    if (!output) return rbc_fail_managed(XRT_MANAGED_ARGUMENT, rbc_value_source(module, stack, pc));
    bool equal = left->length == right->length && (!left->length || !memcmp(left->bytes, right->bytes, left->length));
    output->bits = access->operation == XR_RBC_VALUE_STRING_NOT_EQUAL ? !equal : equal;
    return XR_RBC_OK;
}
/* An append that fits the unique text's spare capacity copies the suffix in
 * place, as the generic held append does; every other case takes that step. */
static XR_NOINLINE XrRbcStatus xr_rbc_string_append_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (activation) {
        XrtStringBacking *text = (XrtStringBacking *)rbc_value_operand_header(activation, index, 0);
        const XrtStringBacking *suffix = (const XrtStringBacking *)rbc_value_operand_header(activation, index, 1);
        if (text && suffix && xr_signed_rc_read(&text->managed.references) == 1 &&
            suffix->length < text->capacity - text->length) {
            memcpy(text->bytes + text->length, suffix->bytes, suffix->length);
            text->length += suffix->length;
            text->runes += suffix->runes;
            text->bytes[text->length] = 0;
            atomic_store_explicit(&text->cached_hash, 0, memory_order_relaxed);
            return XR_RBC_OK;
        }
    }
    return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
}
static XR_NOINLINE XrRbcStatus xr_rbc_string_length_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    const XrRbcValueAccess *access = &activation->code->accesses[index];
    const XrtStringBacking *string = (const XrtStringBacking *)rbc_value_operand_header(activation, index, 0);
    if (!string) return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
    XrRbcRegister *output = rbc_value_register(stack, activation, access->result);
    if (!output) return rbc_fail_managed(XRT_MANAGED_ARGUMENT, rbc_value_source(module, stack, pc));
    size_t length = access->operation == XR_RBC_VALUE_STRING_BYTE_LENGTH ? string->length : string->runes;
    if (length > INT64_MAX) return rbc_fail_managed(XRT_MANAGED_OVERFLOW, rbc_value_source(module, stack, pc));
    output->bits = (uint64_t)length;
    return XR_RBC_OK;
}

/* A forwarding binding move skips the release word it replaces. When the
 * Frame cannot forward, the binding is copied and the release word runs. */
static XR_NOINLINE XrRbcStatus xr_rbc_binding_move_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    uint32_t source = rbc_value_source(module, stack, pc);
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (!activation) return xr_rbc_values_step(module, stack, index, pc, source);
    const XrRbcValueAccess access = activation->code->accesses[index];
    bool forwarded = rbc_value_binding_forward(activation, access);
    if (!forwarded) {
        XrtManagedStatus status = rbc_value_array_step(module, stack, activation, access, source);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    }
    stack->frames[stack->depth - 1].pc = forwarded ? pc + 1 : pc;
    return XR_RBC_OK;
}
/* A planned owner call copies its scalar formals register to register and
 * fills its owner formals from the caller values and slots resolved at
 * emission, then enters its callee like any owner call. */
static XR_NOINLINE XrRbcStatus rbc_value_planned_call(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *caller, uint32_t index, const XrRbcCallPlan *plan, size_t pc) {
    uint32_t source = rbc_value_source(module, stack, pc);
    const XrRbcValueAccess access = caller->code->accesses[index];
    const XrRbcFunction *callee = &module->functions[access.index];
    size_t parent = stack->depth - 1, window = (size_t)access.window + 1;
    if (stack->frames[parent].base > SIZE_MAX - window) return XR_RBC_OUT_OF_MEMORY;
    size_t base = stack->frames[parent].base + window;
    if ((base > stack->slot_capacity || callee->register_count > stack->slot_capacity - base ||
            stack->depth == stack->frame_capacity || callee->cell_count > stack->cell_capacity - stack->cell_count ||
            callee->spill_count > stack->spill_capacity - stack->spill_count) &&
        !xr_rbc_call_reserve(module, stack, base, callee)) return XR_RBC_OUT_OF_MEMORY;
    /* Read every scalar before the callee window, which may overlap them, is cleared. */
    const XrRbcRegister *from = stack->slots + stack->frames[parent].base;
    uint64_t bits[XR_RBC_CALL_PLAN_FORMALS];
    for (uint32_t p = 0; p < access.count; ++p)
        if (plan->formals[p].to != UINT32_MAX) bits[p] = from[plan->formals[p].from].bits;
    if (plan->landing_from != plan->landing_to) {
        XrtManagedStatus status = rbc_value_landing_argument(caller, access, plan->callee->homes->landing_parameter);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    }
    RbcValueActivation *child = NULL;
    XrRbcStatus entered = rbc_value_owner_enter(module, stack, access.index, base, access.result, pc, source, &child);
    if (entered != XR_RBC_OK) return entered;
    XrRbcRegister *to = stack->slots + base;
    for (uint32_t p = 0; p < access.count; ++p) {
        const XrRbcCallFormal formal = plan->formals[p];
        if (formal.to != UINT32_MAX) { to[formal.to].bits = bits[p]; continue; }
        child->parameters[p] = (RbcValueOrigin){caller, formal.from};
        child->borrowed_parameters[p] = NULL;
        memset(&child->parameter_storage[p], 0, sizeof(child->parameter_storage[p]));
        child->formal_owners[p] = caller->frame_locations.frame ?
            (RbcFormalOwner){&caller->frame_locations, formal.slot} : (RbcFormalOwner){0};
    }
    return XR_RBC_OK;
}
/* The selected call passes plain scalars by value and lends plain local
 * owners to owner formals, exactly as the generic call does for these kinds.
 * Scalars are snapshotted first: reserve may move the banks and the callee
 * window may overlap the caller's argument registers. */
static XR_NOINLINE XrRbcStatus xr_rbc_owner_call_resolved(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    uint32_t source = rbc_value_source(module, stack, pc);
    RbcValueActivation *caller = rbc_value_owner_activation(stack, index);
    if (!caller) return xr_rbc_values_step(module, stack, index, pc, source);
    const XrRbcValueAccess access = caller->code->accesses[index];
    const uint32_t *arguments = rbc_value_arguments(caller->code, access);
    const XrRbcFunction *callee = &module->functions[access.index];
    const XrRbcValueCode *receiving = xr_rbc_module_value_code(module, access.index);
    size_t parent = stack->depth - 1, window = (size_t)access.window + 1;
    if (stack->frames[parent].base > SIZE_MAX - window) return XR_RBC_OUT_OF_MEMORY;
    size_t base = stack->frames[parent].base + window;
    if ((base > stack->slot_capacity || callee->register_count > stack->slot_capacity - base ||
            stack->depth == stack->frame_capacity || callee->cell_count > stack->cell_capacity - stack->cell_count ||
            callee->spill_count > stack->spill_capacity - stack->spill_count) &&
        !xr_rbc_call_reserve(module, stack, base, callee)) return XR_RBC_OUT_OF_MEMORY;
    size_t scalars = 0;
    for (uint32_t p = 0; p < access.count; ++p) {
        if (!rbc_value_scalar_formal(receiving, p)) continue;
        const XrRbcRegister *input = rbc_value_register(stack, caller, arguments[p]);
        if (!input || caller->snapshot_capacity / 8u <= scalars) return XR_RBC_INVALID;
        memcpy(caller->snapshots + 8u * scalars++, &input->bits, 8);
    }
    /* A landing formal runs on the argument inside the call's result home. */
    uint32_t landing = receiving->homes ? receiving->homes->landing_parameter : 0;
    if (landing && caller->code->homes->values[arguments[landing - 1]].first_owner !=
            caller->code->homes->values[access.result].first_owner) {
        XrtManagedStatus status = rbc_value_landing_argument(caller, access, landing);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
    }
    RbcValueActivation *child = NULL;
    XrRbcStatus entered = rbc_value_owner_enter(module, stack, access.index, base, access.result, pc, source, &child);
    if (entered != XR_RBC_OK) return entered;
    scalars = 0;
    for (uint32_t p = 0; p < access.count; ++p) {
        uint32_t to = receiving->parameters[p];
        /* Every part of an owner formal is written here; a plain scalar
         * formal has no typed home, so nothing reads its parts. */
        if (!rbc_value_scalar_formal(receiving, p)) {
            uint32_t actual = p + 1 == landing ? access.result : arguments[p];
            child->parameters[p] = (RbcValueOrigin){caller, actual};
            child->borrowed_parameters[p] = NULL;
            memset(&child->parameter_storage[p], 0, sizeof(child->parameter_storage[p]));
            child->formal_owners[p] = caller->frame_locations.frame ? (RbcFormalOwner){&caller->frame_locations,
                caller->code->homes->values[actual].first_owner} : (RbcFormalOwner){0};
            continue;
        }
        XrRbcRegister *output = rbc_value_register(stack, child, to);
        if (!output) return XR_RBC_INVALID;
        memcpy(&output->bits, caller->snapshots + 8u * scalars++, 8);
    }
    return xr_rbc_callable_arguments_valid(module, callee, stack->slots + base) ? XR_RBC_OK : XR_RBC_INVALID;
}
/* A planned call takes its own small step; every other owner call resolves
 * its formals each time. */
static XR_AINLINE XrRbcStatus xr_rbc_owner_call_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *caller = rbc_value_owner_activation(stack, index);
    const XrRbcCallPlan *plan = caller && caller->code->call_plans ? &caller->code->call_plans[index] : NULL;
    if (plan && plan->callee) return rbc_value_planned_call(module, stack, caller, index, plan, pc);
    return xr_rbc_owner_call_resolved(module, stack, index, pc);
}
/* The landing chain's result already sits in the caller's destination, so a
 * landing return only closes its scopes and leaves its activation. */
static XR_NOINLINE XrRbcStatus rbc_value_landing_return(const XrRbcModule *module, XrRbcStack *stack,
    RbcValueActivation *activation, size_t pc) {
    XrRbcStatus result = xr_rbc_closure_scope_return(module, stack, NULL, 0, 0);
    if (result != XR_RBC_OK) return result;
    return rbc_value_leave(stack, activation, &stack->frames[stack->depth - 1], false,
        activation->frame ? rbc_value_source(module, stack, pc) : 0);
}
/* A scalar result returns to the receiving caller's register as the generic
 * return does. Entry returns and invoked callees keep the generic word. */
static XR_NOINLINE XrRbcStatus xr_rbc_owner_return_resolved(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    uint32_t source = rbc_value_source(module, stack, pc);
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    size_t depth = stack->depth;
    RbcValueActivation *caller = activation ? activation->previous : NULL;
    if (!activation || depth < 2 || !activation->receiving_call || activation->invoke_error || !caller ||
        caller->depth != depth - 1) return xr_rbc_values_step(module, stack, index, pc, source);
    const XrRbcFrame frame = stack->frames[depth - 1];
    uint32_t value = activation->code->accesses[index].source;
    if (value && activation->code->homes && activation->code->homes->values[value].landing)
        return rbc_value_landing_return(module, stack, activation, pc);
    if (value && activation->code->homes && activation->code->homes->values[value].owner_count) {
        /* A local owner result moves into the caller's plain local destination. */
        size_t to = rbc_value_local_slot(caller, frame.destination);
        if (to == SIZE_MAX || !activation->frame) return xr_rbc_values_step(module, stack, index, pc, source);
        XrRbcStatus result = xr_rbc_closure_scope_return(module, stack, NULL, 0, source);
        if (result != XR_RBC_OK) return result;
        XrtManagedStatus status = xrt_managed_frame_local_transfer(&caller->frame_locations, to,
            &activation->frame_locations, activation->code->homes->values[value].first_owner, false);
        if (status != XRT_MANAGED_OK) return rbc_fail_managed(status, source);
        return rbc_value_leave(stack, activation, &frame, false, source);
    }
    XrRbcStatus result = xr_rbc_closure_scope_return(module, stack, NULL, 0, source);
    if (result != XR_RBC_OK) return result;
    uint64_t bits = 0;
    if (value) {
        const XrRbcRegister *input = rbc_value_register(stack, activation, value);
        if (!input) return XR_RBC_INVALID;
        bits = input->bits;
    }
    const XrRbcFunction *function = &module->functions[frame.function];
    if (function->callable && !xr_rbc_callable_scalar_valid(module->callable_types[function->callable - 1].result, bits))
        return XR_RBC_INVALID;
    XrRbcRegister *output = rbc_value_register(stack, caller, frame.destination);
    if (!output && value) return XR_RBC_INVALID;
    if (output) output->bits = bits;
    return rbc_value_leave(stack, activation, &frame, false, source);
}
/* A landing return of a receiving call takes its own small step. */
static XR_AINLINE XrRbcStatus xr_rbc_owner_return_step(const XrRbcModule *module, XrRbcStack *stack,
    uint32_t index, size_t pc) {
    RbcValueActivation *activation = rbc_value_owner_activation(stack, index);
    if (activation && activation->receiving_call && !activation->invoke_error && stack->depth >= 2 &&
        activation->previous && activation->previous->depth == stack->depth - 1 && activation->code->homes) {
        uint32_t value = activation->code->accesses[index].source;
        if (value && activation->code->homes->values[value].landing)
            return rbc_value_landing_return(module, stack, activation, pc);
    }
    return xr_rbc_owner_return_resolved(module, stack, index, pc);
}

/* A borrowed literal only needs the execution's String remembered. The
 * ordinary factory still owns first use and failure, including the source. */
static XR_NOINLINE XrRbcStatus xr_rbc_string_literal_borrow_step(const XrRbcModule *module,
    XrRbcStack *stack, uint32_t index, size_t pc) {
    RbcValueActivation *activation = stack->values ? stack->values->top : NULL;
    if (activation && activation->depth == stack->depth && activation->owned_code &&
        index < activation->code->access_count) {
        const XrtManagedHeader *cached = NULL;
        if (rbc_value_literal_read(activation, activation->code->accesses[index].result, &cached) == XRT_MANAGED_OK)
            return XR_RBC_OK;
    }
    return xr_rbc_values_step(module, stack, index, pc, rbc_value_source(module, stack, pc));
}
