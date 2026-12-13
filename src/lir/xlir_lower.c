/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower.c - Scalar Cell promotion and source-backed SSA lowering
 *
 * KEY CONCEPT:
 *   Only nonescaping scalar Cells become SSA state. Liveness chooses block
 *   parameters, and each original edge receives its own ordered arguments.
 */
#include "xlir_lower.h"
#include "xlir_builder.h"
#include "xlir_internal.h"
#include "xlir_scope_plan.h"
#include "xlir_fail_prune.h"
#include "xlir_owner_elide.h"
#include "xlir_array_hold.h"
#include "xlir_value_number.h"
#include "xlir_inline.h"
#include "xlir_array.h"
#include "xlir_cell.h"
#include "xlir_pod.h"
#include "../xir/xxir_source_query.h"
#include "../xir/xxir_source_builtin.h"
#include "../shared/xr_core_intrinsic.h"
#include "../xir/xxir_generic.h"
#include "../xir/xxir_intrinsic.h"
#include "../xir/xxir_types.h"
#include "../xir/xxir_data_union.h"
#include "../xir/xxir_json_domain.h"
#include "../xir/xxir_json_codec_selection.h"
#include "../xir/xxir_implementation_verify.h"
#include "../xir/xxir_type_description.h"
#include "../xir/xxir_constraint_proof.h"
#include "../xir/xxir_class_cycles.h"
#include "../xir/xxir_class_method_internal.h"
#include "../xir/xxir_compile_memory.h"
#include "../xir/xxir_effect_contract_internal.h"
#include "../xir/xxir_local_errors.h"
#include "../xir/xxir_class_hierarchy_internal.h"
#include "../xir/xxir_map.h"
#include "../xir/xxir_operand_roles.h"
#include "../xir/xxir_parallel_auth.h"
#include "shared/xr_atomic_order.h"
#include "../xir/xxir_closure_placement.h"
#include "../xir/xxir_lexical.h"
#include "../xir/xxir_instruction_flow.h"
#include "../xir/xxir_effect_module_export_internal.h"
#include "../xir/xxir_io_native.h"
#include "../xir/xxir_os_native.h"
#include "../xir/xxir_native_callable.h"
#include "../xir/xxir_view_types_internal.h"
#include "../xir/xxir_view_roots_internal.h"
#include "../xir/xxir_construction_internal.h"
#include "../xir/xxir_target.h"
#include "../xir/xxir_task_result.h"
#include "../shared/xnative_host_leaf.h"
#include "../base/xchecks.h"
#include "../base/xhash.h"
#include "../base/xmalloc.h"
#include "../base/xplatform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct LowerRecordFrame LowerRecordFrame;
typedef struct LowerJsonEncoder {
    XrLirFunction function;
    bool required;
} LowerJsonEncoder;
typedef struct LowerByteLength {
    uint32_t consumer, receiver;
    uint8_t uses;
    bool omit;
} LowerByteLength;
typedef struct LowerOptionalErrorBlock {
    uint32_t predecessor;
    bool join;
} LowerOptionalErrorBlock;
/* A join can have a closed set of nominal members absent from every source
 * signature. Only the LIR receiver owns these additional canonical sets. */
typedef struct LowerCatchUnion {
    XrXirTypeNode node;
    XrLirType physical;
} LowerCatchUnion;

typedef struct LowerCatchPlan {
    XrXirType *types;
    XrXirInstruction *branches;
    uint32_t *predecessors;
    XrXirType *remainders;
} LowerCatchPlan;
typedef struct LowerClassCall {
    uint32_t callee, receiver;
    const uint32_t *overrides;
    uint32_t override_count, dispatch;
} LowerClassCall;

typedef struct LowerClassFamily {
    uint32_t slot;
    XrXirType receiver;
    LowerClassCall call;
} LowerClassFamily;

typedef struct LowerClassCallPlan {
    LowerClassCall *calls;
    bool planned;
} LowerClassCallPlan;

/* Cache the reporting shape of each constructed error type. Plain errors
 * contain scalar or String fields. Structured errors also admit ordinary
 * diagnostic Classes. A union uses only reportable members. */
typedef enum LowerErrorKind {
    LOWER_ERROR_UNKNOWN, LOWER_ERROR_PLAIN, LOWER_ERROR_OTHER, LOWER_ERROR_FIELD,
    LOWER_ERROR_STRUCTURED, LOWER_ERROR_UNION,
} LowerErrorKind;

typedef struct Lower {
    const XrLirLowerRequest *request;
    /* The program owns its process: code outside every recovery boundary
     * ends the program where a panic happens, so it gets no panic landing
     * and reports no panic status. Without a reachable handler that is all
     * of its code. */
    bool fast;
    /* The host supplies a boundary or the program reaches a panic
     * handler. Each operation inside recovery lands its own failure. */
    bool recovery;
    uint8_t *recovered; /* per source function: a handler can be active in it */
    /* Per source function: it has handlers of its own and is entered only
     * outside every recovery boundary. */
    uint8_t *rooted;
    uint8_t *cleanup_landed; /* per source function: a cleanup body that lands its own failures */
    /* Per source function a handler can be active in: the body code outside
     * every boundary calls, when the function has one. */
    XrLirFunction *fast_twins;
    uint32_t fast_twin_body; /* one plus the function whose fast twin is being lowered, or zero */
    bool declaring_twin;
    XirViewRootResolver *pointer_roots;
    const XrXirModule *source;
    XrLirModule *module;
    XrLirType *constructed_types;
    uint8_t *error_types; /* LowerErrorKind per constructed type */
    LowerRecordFrame *constructed_frames;
    LowerCatchUnion *catch_unions;
    uint32_t catch_union_count, catch_union_capacity;
    XrXirClassCycles *class_cycles;
    XirClassMethodIndex *class_method_index;
    LowerClassCallPlan *class_calls;
    LowerClassFamily *class_families;
    size_t class_family_count, class_family_capacity;
    bool allow_class_calls;
    XrXirType *class_types;
    XrLirType *closure_types;
    XrLirType guarded_predicate;
    uint8_t **owned_bindings;
    LowerByteLength **byte_lengths;
    LowerOptionalErrorBlock **optional_errors;
    LowerCatchPlan *catch_errors;
    uint8_t *cleanup_leaves;
    XrLirType owned_i64_cell, owned_map_cell, json_scalar, json_map, buffer_storage, buffer_pointer, readonly_pointer;
    XrLirFunction *functions, clocks[4];
    /* Per Checked function: consuming twin and LOWER_FORMAL_* per formal. */
    XrLirFunction *consuming;
    uint8_t **consumed;
    XrLirFunction *nullable_equal; /* Indexed by the checked nullable type's constructed ordinal. */
    XrLirFunction math_lerp, math_abs;
    XrLirFunction math_externals[XR_LIR_EXTERN_MATH_RANDOM_INT + 1];
    XrXirType json_scalar_array_element[XR_XIR_JSON_ARM_COUNT];
    XrLirFunction json_scalar_array[XR_XIR_JSON_ARM_COUNT];
    XrLirType json_scalar_map_type[XR_XIR_JSON_ARM_COUNT];
    XrLirFunction json_scalar_map[XR_XIR_JSON_ARM_COUNT];
    LowerJsonEncoder *json_branch_encoders;
    uint32_t math_lerp_source;
    const XrLirTestBinding *deadline_roles;
    uint32_t deadline_role_count;
    uint8_t *active;
    uint32_t *queue, queued;
    uint32_t function, block, instruction;
    XrLirStatus status;
    XrLirLowerFailure *failure;
    uint32_t *module_order, *initializer_owner;
    XrLirType *initializer_errors;
    uint8_t *active_modules;
    uint32_t initialization_count;
    XrLirFunction *checked_append_targets;
    XrLirStateLayout state_layout;
    uint32_t *state_slots, **module_cells, *script_locals;
    uint8_t *state_required, *worker_modes;
    bool arrays, views, displays, string_appends, ranges, scalar_bindings, maps;
    bool strict_utf8, lossy_utf8;
    uint8_t clock_kinds;
} Lower;

/* Whether the body of source function F being lowered can run while a
 * handler is active. A fast twin cannot. */
static bool lower_source_recovered(const Lower *c, uint32_t f) {
    return c->recovery && c->recovered && c->recovered[f] && c->fast_twin_body != f + 1;
}
/* Whether the body of source function F being lowered runs only outside
 * every recovery boundary. */
static bool lower_source_fast(const Lower *c, uint32_t f) {
    return c->fast && !lower_source_recovered(c, f);
}
typedef struct LowerArrayCells {
    XrLirValue *owners;
    uint32_t *indices;
    uint8_t *use, *define, *live;
    uint32_t count;
} LowerArrayCells;
/* A failure edge of a function with physical Cells enters PAD, which drops
 * the Cells the point owns and continues to LANDING. The point is the last
 * operation before its FAIL_STATUS in POINT, a piece of source block BLOCK. */
typedef struct LowerCellPad {
    XrLirBlock pad, landing, point;
    uint32_t block, parameters;
    /* A non-panic exit must retire any Cells kept for the handler. The
     * live set is not known until the physical binding scan completes. */
    XrLirBlock rest;
    XrLirValue status;
    XrLirSource source;
} LowerCellPad;
typedef struct LowerLexicalTemporary {
    uint32_t statement, scope;
} LowerLexicalTemporary;
typedef struct LowerLexical {
    XirLexicalFunction source;
    XrLirValue *caps;
    LowerLexicalTemporary *temporaries;
    uint32_t *parents, *before, *after, *entries, *next;
    uint32_t *incoming, *outgoing, *term_scope, *term_target, *value_scopes;
    uint32_t count, temporary_count, current;
} LowerLexical;

typedef struct LowerViewCleanup {
    XrLirSliceCleanupInsertion insertion;
    uint32_t owner;
} LowerViewCleanup;
typedef struct LowerViewStore {
    XrLirValue value;
    size_t next;
} LowerViewStore;
typedef struct LowerViews {
    LowerViewCleanup *cleanups;
    LowerViewStore *stores;
    size_t *heads;
    size_t cleanup_count, cleanup_capacity, store_count, store_capacity;
} LowerViews;
typedef struct LowerDirectoryLoop {
    const XrXirInstruction *call, *tag;
    const XrXirInstruction *unwrap, *length, *allocation, *push;
    uint32_t block, push_block;
} LowerDirectoryLoop;

typedef struct LowerTaskPredecessor {
    uint32_t first_forward, incoming;
    uint32_t temporary_start; /* first rank + 1 with an owner still awaiting observation */
    bool multiple;
} LowerTaskPredecessor;

enum { LOWER_TASK_TEMPORARY = 1, LOWER_TASK_DISCARDED, LOWER_TASK_CONSUMING_AWAIT, LOWER_TASK_FIRST_SLOT };

/* A nested encoder can split its caller's block while the outer encoder
 * holds a partial row. These live local names follow the successful edge. */
typedef struct LowerJsonScope {
    struct LowerJsonScope *parent;
    XrLirValue *values;
    uint32_t count;
    XrLirValue cell;
    XrLirOp drop;
} LowerJsonScope;

typedef struct LowerFunction {
    LowerJsonScope *json_scope;
    Lower *owner;
    const XrXirFunction *source;
    XrLirFunction function;
    bool local_tasks, has_frontier;
    uint32_t *array_task_release, *array_task_resume;
    uint16_t *task_lifetimes;
    uint32_t *task_await_ends; /* per temporary, rank + 1 of its unique observation */
    LowerTaskPredecessor *task_predecessors;
    /* Per source instruction in a recovered function: the innermost panic
     * handler around its block, whose try body owns the Task it constructs. */
    uint32_t *task_regions;
    /* Per source block of a recovered function: the LIR blocks its body
     * added, from the first id to the end, beside its own entry block. */
    uint32_t *body_blocks;
    LowerCellPad *cell_pads;
    uint32_t cell_pad_count, cell_pad_capacity;
    uint32_t cell_scan; /* values already checked for a physical Cell */
    bool cells_seen;
    bool consuming; /* the body is the twin that adopts its consumed formals */
    bool managed_append; /* borrows formal zero and returns the private managed status */
    XrLirBlock *blocks, *exits;
    XrLirBlock active_entry;
    bool cells_retired_at_exit;
    XrLirValue *values, *states, *current, *frame_cells;
    XrLirValue **cleanup_refs; /* One borrow per registration and captured binding. */
    uint8_t *cell_retired, *promoted_arrays, *retired_values, *frame_bindings;
    uint32_t capture_byte_cell;
    uint32_t *array_values, *array_places, *value_blocks;
    XrLirValue state;
    XrLirType *cell_types, *cell_elements;
    uint32_t *cell_for, *phis, *order, *stack, *next;
    /* Module slot -> the entry's local cell that carries a script-local
     * Iterator across blocks, UINT32_MAX for any other slot. */
    uint32_t *slot_cells;
    uint8_t *reachable, *use, *define, *live;
    uint8_t *deadline_checks;
    uint8_t *local_uses, *string_updates, *scope_reference_uses;
    uint32_t observation_frontier;
    XrLirScopePlan observation_plan;
    uint32_t value_count, cell_count, ordered, frame_cell_count, retired_value_count;
    /* Whether a binding of this function lowers to a Managed Cell. */
    bool managed_cells;
    LowerArrayCells array_cells;
    LowerLexical lexical;
    LowerViews views;
    bool directory_scalar_frame;
    LowerDirectoryLoop directory_loop;
    const XrXirInstruction *directory_first_tail, *checked_empty_array;
    uint8_t fail_calls; /* 0 unknown, 1 calls take failure edges, 2 they do not */
    uint8_t *recovery_entries; /* per source block: sets the recovery count on entry */
} LowerFunction;

static bool lower_package_c_i64(const Lower *c, uint32_t index) {
    return c->source->declarations && (c->source->declarations->functions[index].promises & XR_XIR_FUNCTION_PACKAGE_C);
}

static bool lower_string_borrow(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_array_borrow(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_map_borrow(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_view_store(LowerFunction *, uint32_t, XrLirValue);
static bool lower_value(LowerFunction *, uint32_t, XrLirValue *);
static bool lower_lexical_unwind(LowerFunction *, XrLirBlock);
static bool lower_lexical_unwind_to(LowerFunction *, XrLirBlock, uint32_t, uint32_t);
static XrLirType lower_iterator_type(const Lower *, XrXirType);
static bool lower_generator_body(const Lower *, uint32_t);
static XrLirType lower_generator_element(const Lower *, uint32_t);
static bool lower_iterator_pull(XrXirOp);
static bool lower_iterator_cleanup_helper(const Lower *, uint32_t);
static bool lower_region_capture(const LowerFunction *, uint32_t, uint32_t);
static bool lower_registered_capture(const LowerFunction *, uint32_t, XrLirValue);
static bool lower_iterator_frontier(const Lower *, const XrXirFunction *, uint32_t);
static bool lower_generator_admit(Lower *, const XrXirFunction *, const XrXirInstruction *);
static bool lower_directory_cells(LowerFunction *, uint32_t, XrLirBlock, XrLirSource);

static XrLirType lower_constructed_type(const Lower *c, XrXirType type) {
    uint32_t id = (uint32_t)type;
    return c->constructed_types && id >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
        id - XR_XIR_CONSTRUCTED_TYPE_BASE < c->source->types->count
        ? c->constructed_types[id - XR_XIR_CONSTRUCTED_TYPE_BASE] : XR_LIR_TYPE_INVALID;
}
static bool lower_is_fieldless_nominal_enum(const Lower *, XrXirType);

static bool lower_os_capture_class(const Lower *c, XrXirType type) {
    static const char owner[] = "stdlib-module-v1:module=2:os:path=8:os/os.xr";
    XrXirTypeDescription shape = {0};
    return type != XR_XIR_UNIT &&
        xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
            c->source->types, type, &shape) == XR_XIR_OK &&
        shape.kind == XR_XIR_TYPE_NOMINAL && shape.nominal_kind == XR_XIR_NOMINAL_CLASS &&
        shape.module.length == sizeof(owner) - 1 && !memcmp(shape.module.bytes, owner, sizeof(owner) - 1) &&
        shape.name.length == sizeof("_CapturedOutput") - 1 &&
        !memcmp(shape.name.bytes, "_CapturedOutput", sizeof("_CapturedOutput") - 1);
}

static bool lower_task_capture_result(const Lower *c, XrXirType type) {
    return lower_os_capture_class(c, xr_xir_nullable_element(c->source->types, type));
}

/* A handle's physical type is its result lane. An observer rebuilds a
 * worker's business error from its variant ordinal, so only a fieldless
 * error enum crosses a task. */
static XrLirType lower_task_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *task = xr_xir_type_node(c->source->types, type);
    if (task && task->kind == XR_XIR_TYPE_TASK &&
        (task->result == XR_XIR_NEVER || lower_is_fieldless_nominal_enum(c,task->result))) {
        if (task->element == XR_XIR_BOOL) return XR_LIR_TASK_BOOL;
        if (task->element == XR_XIR_I64) return XR_LIR_TASK_I64;
        if (task->element == XR_XIR_UNIT) return XR_LIR_TASK_UNIT;
        if (task->element == XR_XIR_STRING) return XR_LIR_TASK_STRING;
        if (task->result == XR_XIR_NEVER && lower_task_capture_result(c, task->element)) return XR_LIR_TASK_CAPTURE;
        if (xr_xir_type_is_array(c->source->types, task->element) &&
            xr_xir_array_element(c->source->types, task->element) == XR_XIR_I64) return XR_LIR_TASK_ARRAY_I64;
    }
    return XR_LIR_TYPE_INVALID;
}
/* The fieldless business error a read of TaskResult.Error rebuilds, or zero. */
static XrXirType lower_task_result_error(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    XrXirTaskResultType outcome = {0};
    if (op->op != XR_XIR_ENUM_GET || op->immediate != XR_XIR_TASK_RESULT_ERROR || op->args[1] ||
        !xr_xir_task_result_type_info(c->source->types, xr_xir_operand_type(f, op->args[0]), &outcome) ||
        !lower_is_fieldless_nominal_enum(c, outcome.error)) return XR_XIR_UNIT;
    return outcome.error;
}
static XrXirType lower_task_error(const Lower *c, XrXirType type) {
    const XrXirTypeNode *task = xr_xir_type_node(c->source->types, type);
    return task && task->kind == XR_XIR_TYPE_TASK ? task->result : XR_XIR_NEVER;
}
static XrXirType lower_origin_error(const Lower *, const XrXirFunction *, const XrXirInstruction *);
static XrLirType lower_array_element(const Lower *c, XrXirType type) {
    if (!xr_xir_type_is_array(c->source->types, type)) return XR_LIR_TYPE_INVALID;
    XrXirType element = xr_xir_array_element(c->source->types, type);
    XrLirType task = lower_task_type(c, element);
    if (task) {
        /* A stored handle loses the go that names its worker's error. */
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, element);
        return task == XR_LIR_TASK_ARRAY_I64 || task == XR_LIR_TASK_CAPTURE || task == XR_LIR_TASK_BOOL || node->result != XR_XIR_NEVER ?
            XR_LIR_TYPE_INVALID : task;
    }
    XrLirType inline_element = element == XR_XIR_JSON_VALUE ? c->json_scalar : lower_constructed_type(c, element);
    if (xr_lir_inline_array_ordinal(c->module, inline_element)) return inline_element;
    switch (element) {
    case XR_XIR_BOOL: return XR_LIR_I1;
    case XR_XIR_I64: return XR_LIR_I64;
    case XR_XIR_STRING: return XR_LIR_STRING;
    case XR_XIR_U8: return XR_LIR_U8;
    case XR_XIR_U32: return XR_LIR_U32;
    case XR_XIR_U64: return XR_LIR_U64;
    case XR_XIR_F64: return XR_LIR_F64;
    case XR_XIR_RUNE: return XR_LIR_RUNE;
    default: return XR_LIR_TYPE_INVALID;
    }
}

static bool lower_local_array_move_type(const Lower *c, XrXirType type) {
    return xr_lir_identity_free_owner(XR_LIR_ARRAY, lower_array_element(c, type));
}

static bool lower_set_borrow(LowerFunction *,uint32_t,XrLirValue *);
static bool lower_managed_type(const Lower *c, XrLirType type) {
    return xr_lir_block_owner_type(c->module, type);
}
/* XIR types whose text PRINT formats itself; their LIR types are exactly
 * the ones xr_lir_print_operand admits. */
static bool lower_print_direct(XrXirType type) {
    return type == XR_XIR_I64 || type == XR_XIR_U8 || type == XR_XIR_F64 || type == XR_XIR_RUNE ||
        type == XR_XIR_BOOL || type == XR_XIR_STRING;
}
/* These scalar values have no direct text operation, but their entire
 * mathematical range fits the existing signed decimal formatter. */
static bool lower_widen_for_text(XrXirType type) {
    return type == XR_XIR_I8 || type == XR_XIR_I16 || type == XR_XIR_I32 || type == XR_XIR_U16;
}
static XrLirOp lower_retain_operation(XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT || xr_lir_channel_endpoint(type) || xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type) || xr_lir_iterator_handle(type) ? XR_LIR_VALUE_RETAIN : type == XR_LIR_ARRAY ? XR_LIR_ARRAY_RETAIN :
        xr_lir_map_element(type) ? XR_LIR_MAP_RETAIN : type == XR_LIR_SET_I64 ? XR_LIR_SET_RETAIN : XR_LIR_STRING_RETAIN;
}
static XrLirOp lower_drop_operation(XrLirType type) {
    return type >= XR_LIR_TYPE_COUNT || xr_lir_channel_endpoint(type) || xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type) || xr_lir_iterator_handle(type) ? XR_LIR_VALUE_DROP : type == XR_LIR_ARRAY ? XR_LIR_ARRAY_DROP :
        xr_lir_map_element(type) ? XR_LIR_MAP_DROP : type == XR_LIR_SET_I64 ? XR_LIR_SET_DROP : XR_LIR_STRING_DROP;
}
static bool lower_map_type(const Lower *c, XrXirType type) {
    return xr_xir_type_is_map(c->source->types, type) &&
        xr_xir_map_key(c->source->types, type) == XR_XIR_STRING &&
        xr_xir_map_element(c->source->types, type) == XR_XIR_I64;
}
static bool lower_bool_map_type(const Lower *c, XrXirType type) {
    return xr_xir_json_string_map_type(c->source->types, type, XR_XIR_BOOL);
}
static bool lower_f64_map_type(const Lower *c, XrXirType type) {
    return xr_xir_json_string_map_type(c->source->types, type, XR_XIR_F64);
}
static bool lower_string_map_type(const Lower *c, XrXirType type) {
    return xr_xir_type_is_map(c->source->types, type) &&
        xr_xir_map_key(c->source->types, type) == XR_XIR_STRING &&
        xr_xir_map_element(c->source->types, type) == XR_XIR_STRING;
}
static bool lower_json_map_type(const Lower *c, XrXirType type) {
    return xr_xir_type_is_map(c->source->types, type) &&
        xr_xir_map_key(c->source->types, type) == XR_XIR_STRING &&
        xr_xir_map_element(c->source->types, type) == XR_XIR_JSON_VALUE;
}
static XrXirType lower_record_map_row(const Lower *c, XrXirType type) {
    const XrXirTypes *types = c->source->types;
    if (!xr_xir_type_is_map(types, type) || xr_xir_map_key(types, type) != XR_XIR_STRING) return XR_XIR_UNIT;
    XrXirType row = xr_xir_map_element(types, type);
    return xr_xir_type_is_struct(types, row) ? row : XR_XIR_UNIT;
}
static bool lower_local_map_type(const Lower *c, XrXirType type) {
    return lower_string_map_type(c, type) || lower_bool_map_type(c, type) || lower_f64_map_type(c, type) ||
        lower_record_map_row(c, type) != XR_XIR_UNIT;
}
static bool lower_set_type(const Lower *c,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(c->source->types,type);
    return node && node->kind==XR_XIR_TYPE_SET && node->element==XR_XIR_I64 && node->result==XR_XIR_UNIT;
}
static const LowerCatchUnion *lower_extra_catch_union(const Lower *c, XrXirType type) {
    if (!c->catch_union_count) return NULL;
    const uint32_t first = XR_XIR_CONSTRUCTED_TYPE_BASE + c->source->types->count;
    const uint32_t index = (uint32_t)type - first;
    return index < c->catch_union_count ? &c->catch_unions[index] : NULL;
}

static const XrXirTypeNode *lower_catch_node(const Lower *c, XrXirType type) {
    const LowerCatchUnion *extra = lower_extra_catch_union(c, type);
    return extra ? &extra->node : xr_xir_type_node(c->source->types, type);
}

static XrLirType lower_type(const Lower *c, XrXirType type) {
    if (type == XR_XIR_ERROR) return XR_LIR_ERASED_ERROR;
    const LowerCatchUnion *extra = lower_extra_catch_union(c, type);
    if (extra) return extra->physical;
    XrXirType atomic = xr_xir_atomic_element(c->source->types, type);
    if (atomic == XR_XIR_I64) return XR_LIR_ATOMIC_I64;
    if (atomic == XR_XIR_F64) return XR_LIR_ATOMIC_F64;
    if (atomic == XR_XIR_BOOL) return XR_LIR_ATOMIC_BOOL;
    XrLirType handle = lower_task_type(c, type);
    if (handle) return handle;
    handle = lower_iterator_type(c, type);
    if (handle) return handle;
    if (xr_xir_type_is_sender(c->source->types, type) || xr_xir_type_is_receiver(c->source->types, type)) {
        bool sender = xr_xir_type_is_sender(c->source->types, type);
        XrXirType element = xr_xir_channel_element(c->source->types, type);
        if (element == XR_XIR_I64) return sender ? XR_LIR_SENDER_I64 : XR_LIR_RECEIVER_I64;
        if (element == XR_XIR_STRING) return sender ? XR_LIR_SENDER_STRING : XR_LIR_RECEIVER_STRING;
        if (lower_array_element(c, element) == XR_LIR_U8)
            return sender ? XR_LIR_SENDER_ARRAY_U8 : XR_LIR_RECEIVER_ARRAY_U8;
    }
    if (type == XR_XIR_JSON_VALUE) return c->json_scalar;
    if (type == XR_XIR_BUFFER_STORAGE) return c->buffer_storage;
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (node && node->element == XR_XIR_U8) {
        if (node->kind == XR_XIR_TYPE_MUT_PTR) return c->buffer_pointer;
        if (node->kind == XR_XIR_TYPE_PTR) return c->readonly_pointer;
    }
    XrLirType owned = lower_constructed_type(c, type);
    if (owned && !xr_lir_array_collection_element(c->module, owned)) return owned;
    if (lower_set_type(c,type))return XR_LIR_SET_I64;
    if(xr_xir_type_is_cell(c->source->types,type) && lower_set_type(c,xr_xir_cell_element(c->source->types,type)))return XR_LIR_SET_I64_CELL;
    if (lower_map_type(c, type)) return XR_LIR_MAP_STRING_I64;
    if (lower_string_map_type(c, type)) return XR_LIR_MAP_STRING_STRING;
    if (lower_bool_map_type(c, type)) return XR_LIR_MAP_STRING_BOOL;
    if (lower_f64_map_type(c, type)) return XR_LIR_MAP_STRING_F64;
    if (lower_json_map_type(c, type)) return c->json_map;
    if (xr_xir_type_is_cell(c->source->types, type) &&
        lower_map_type(c, xr_xir_cell_element(c->source->types, type))) return XR_LIR_MAP_STRING_I64_CELL;
    if (xr_xir_type_is_cell(c->source->types, type) &&
        lower_json_map_type(c, xr_xir_cell_element(c->source->types, type))) return XR_LIR_MAP_JSON_CELL;
    if (lower_array_element(c, type)) return XR_LIR_ARRAY;
    if (xr_xir_type_is_cell(c->source->types, type) &&
        xr_lir_internal_array_family(lower_array_element(c, xr_xir_cell_element(c->source->types, type))) != UINT32_MAX)
        return XR_LIR_ARRAY_CELL;
    if (xr_xir_type_is_cell(c->source->types, type) &&
        xr_xir_cell_element(c->source->types, type) == XR_XIR_STRING) return XR_LIR_STRING_CELL;
    if (xr_xir_type_is_cell(c->source->types, type) &&
        xr_xir_cell_element(c->source->types, type) == XR_XIR_I64) return XR_LIR_I64_CELL;
    if (type == XR_XIR_UNIT)
        return XR_LIR_UNIT;
    if (type == XR_XIR_RUNE)
        return XR_LIR_RUNE;
    if (type == XR_XIR_I64)
        return XR_LIR_I64;
    if (type == XR_XIR_U8)
        return XR_LIR_U8;
    if (type == XR_XIR_U16)
        return XR_LIR_U16;
    if (type == XR_XIR_U32)
        return XR_LIR_U32;
    if (type == XR_XIR_U64)
        return XR_LIR_U64;
    /* Narrow scalars and their bit operations preserve the exact width.
     * Other width-sensitive arithmetic remains closed during admission. */
    if (type == XR_XIR_I8)
        return XR_LIR_I8;
    if (type == XR_XIR_I16)
        return XR_LIR_I16;
    if (type == XR_XIR_I32)
        return XR_LIR_I32;
    if (type == XR_XIR_F32)
        return XR_LIR_F32;
    if (type == XR_XIR_BOOL)
        return XR_LIR_I1;
    if (type == XR_XIR_F64)
        return XR_LIR_F64;
    if (type == XR_XIR_PANIC_INFO) return XR_LIR_PANIC_INFO;
    if (type == XR_XIR_STRING)
        return XR_LIR_STRING;
    return XR_LIR_TYPE_INVALID;
}

static XrLirSource lower_range_source(const Lower *c, XrXirSourceRange range) {
    XrLirSource result = {0};
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(c->request->snapshot);
    if (!view) return result;
    /* Debug points can retain only a start coordinate. Represent that fact as
     * an empty range rather than dropping the available source location. */
    if (!range.end_line) {
        range.end_line = range.line;
        range.end_column = range.column;
    }
    if (range.module >= view->module_count || range.line <= 0 || range.column <= 0 ||
        range.end_line < range.line || range.end_column <= 0)
        return result;
    const XrXirSourceQueryModule *module = &view->modules[range.module];
    const char *path = module->path ? module->path : module->identity;
    if (!path || !path[0])
        return result;
    result = (XrLirSource) {path,
                            strlen(path),
                            (uint32_t) range.line,
                            (uint32_t) range.column,
                            (uint32_t) range.end_line,
                            (uint32_t) range.end_column};
    return result;
}

static const XrXirSourceDebugFunction *lower_debug_body(const Lower *c) {
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(c->request->snapshot);
    uint32_t origin = UINT32_MAX;
    if (!debug ||
        xr_xir_compile_specialization_origin(c->request->closed, c->function, &origin) !=
            XR_XIR_OK ||
        origin >= debug->function_count)
        return NULL;
    const XrXirSourceDebugFunction *function = &debug->functions[origin];
    XR_DCHECK(function->function == origin, "source debug functions use their source ordinal");
    return function;
}

static XrLirSource lower_call_point(const Lower *c) {
    const XrXirSourceDebugFunction *function = lower_debug_body(c);
    if (!function || !function->points || c->instruction >= function->instruction_count)
        return (XrLirSource){0};
    const XrXirSourceDebugPoint *point = &function->points[c->instruction];
    return lower_range_source(c, (XrXirSourceRange){point->range.module,
        point->call_line, point->call_column, 0, 0});
}

static XrLirSource lower_source_at(const Lower *c,bool call) {
    const XrXirSourceDebugFunction *function = lower_debug_body(c);
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(c->request->snapshot);
    if (!function || !view) return (XrLirSource){0};
    XrXirSourceRange range = {0};
    if (c->instruction < function->instruction_count && function->points) {
        const XrXirSourceDebugPoint *point=&function->points[c->instruction];
        range=point->range;
        if (call && point->call_line>0 && point->call_column>0)
            range=(XrXirSourceRange){range.module,point->call_line,point->call_column,0,0};
    }
    if ((!range.line || !range.column) && function->declaration &&
        function->declaration <= view->declaration_count)
        range = view->declarations[function->declaration - 1].range;
    if ((!range.line || !range.column) && function->points)
        for (uint32_t i = 0; i < function->instruction_count; ++i)
            if (function->points[i].range.line > 0 && function->points[i].range.column > 0) {
                range = function->points[i].range;
                break;
            }
    return lower_range_source(c, range);
}
static XrLirSource lower_source(const Lower *c) { return lower_source_at(c,false); }

static uint32_t lower_core_builtin(const Lower *c, uint32_t function) {
    uint32_t origin = UINT32_MAX;
    XrXirSourceBuiltinBinding binding;
    return xr_xir_compile_specialization_origin(c->request->closed, function, &origin) == XR_XIR_OK &&
        xr_xir_compile_source_builtin_binding(c->request->snapshot, origin, &binding) ? binding.builtin : 0;
}
static bool lower_core_assertion(const Lower *c, uint32_t function) {
    return lower_core_builtin(c,function)==XR_CORE_BUILTIN_ASSERT;
}

static XrLirSource lower_slot_source(const Lower *c, uint32_t slot) {
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(c->request->snapshot);
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(c->request->snapshot);
    if (debug && view)
        for (uint32_t i = 0; i < debug->global_count; ++i) {
            const XrXirSourceDebugGlobal *global = &debug->globals[i];
            if (global->slot == slot && global->declaration &&
                global->declaration <= view->declaration_count)
                return lower_range_source(c, view->declarations[global->declaration - 1].range);
        }
    return lower_source(c);
}

static XrLirStatus lower_error_source(Lower *c, XrLirStatus status, const char *message,
                                      const XrLirSource *source) {
    if (c->status != XR_LIR_OK)
        return c->status;
    XR_DCHECK(status != XR_LIR_OK, "lowering failures retain a non-success status");
    c->status = status;
    if (!c->failure)
        return status;
    XrLirDiagnostic *d = &c->failure->diagnostic;
    *d = (XrLirDiagnostic) {.status = status,
                            .function = c->function + 1,
                            .block = c->block + 1,
                            .instruction = c->instruction == UINT32_MAX ? 0 : c->instruction + 1};
    snprintf(d->message, sizeof(d->message), "%s", message);
    if (source && source->path) {
        char *path = source->path_length == SIZE_MAX ? NULL : xr_malloc(source->path_length + 1);
        if (!path) {
            c->status = d->status = XR_LIR_OUT_OF_MEMORY;
            snprintf(d->message, sizeof(d->message), "cannot retain LIR lowering diagnostic path");
            return c->status;
        }
        memcpy(path, source->path, source->path_length);
        path[source->path_length] = 0;
        c->failure->owned_path = path;
        d->source = *source;
        d->source.path = path;
    }
    return c->status;
}
static XrLirStatus lower_error(Lower *c, XrLirStatus status, const char *message) {
    XrLirSource source = lower_source(c);
    return lower_error_source(c, status, message, &source);
}
static bool lower_unsupported(Lower *c, const char *feature) {
    char message[192];
    snprintf(message, sizeof(message), "%s is not supported by LIR lowering yet", feature);
    lower_error(c, XR_LIR_UNSUPPORTED, message);
    return false;
}
static void *lower_alloc(Lower *c, size_t count, size_t size) {
    if (!count)
        return NULL;
    if (!size || count > SIZE_MAX / size) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "LIR lowering allocation size overflow");
        return NULL;
    }
    void *memory = xr_malloc(count * size);
    if (!memory)
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "LIR lowering allocation failed");
    else
        memset(memory, 0, count * size);
    return memory;
}
static bool lower_build(Lower *c, XrLirStatus status) {
    if (status == XR_LIR_OK)
        return true;
    XrLirDiagnostic d = {0};
    xr_lir_module_finish(c->module, &d);
    XrLirSource source = d.source.path ? d.source : lower_source(c);
    lower_error_source(c, status, d.message[0] ? d.message : "LIR construction failed", &source);
    return false;
}

static bool lower_receive_type(Lower *, XrXirType);
static bool lower_receive_enum_sum(Lower *, XrXirType);
#include "xlir_lower_callable_types.inc.c"
static XrXirType lower_nested_array_element(const Lower *c, XrXirType type) {
    XrXirType inner = xir_json_nested_scalar_array_element(c->source->types, type);
    return inner ? inner : xr_xir_nested_array_element_for_leaf(c->source->types, type, XR_XIR_U8);
}
#include "xlir_lower_record_types.inc.c"

/* A missing Array carrier can have a finite source type but no value plan:
 * trace the checked Array<Enum> edges to distinguish an indirect cycle.
 * This walk runs only after physical admission failed and never interns types. */
static bool lower_missing_sum_field(Lower *c, XrXirType owner, XrXirType field) {
    const XrXirTypes *types = c->source->types;
    XrXirType first = xr_xir_array_element(types, field);
    if (!xr_xir_type_is_enum(types, owner) || !xr_xir_type_is_enum(types, first))
        return lower_unsupported(c, "enum payload field type");
    XrXirType *pending = lower_alloc(c, types->count, sizeof(*pending));
    bool *visited = lower_alloc(c, types->count, sizeof(*visited));
    if (!pending || !visited) { xr_free(pending); xr_free(visited); return false; }
    uint32_t count = 1;
    pending[0] = first;
    visited[(uint32_t)first - XR_XIR_CONSTRUCTED_TYPE_BASE] = true;
    bool backedge = false;
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    for (uint32_t i = 0; i < count && !backedge; ++i) {
        XrXirTypeDescription description = {0};
        if (xr_xir_compile_type_description(context, types, pending[i], &description) != XR_XIR_OK)
            break;
        for (uint32_t f = 0; f < description.field_count; ++f) {
            XrXirFieldDescription member = {0};
            if (!lower_record_member(c, &description, f, &member)) {
                xr_free(visited); xr_free(pending); return false;
            }
            XrXirType target = xr_xir_array_element(types, member.type);
            if (target == owner) { backedge = true; break; }
            if (!xr_xir_type_is_enum(types, target)) continue;
            uint32_t index = (uint32_t)target - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (!visited[index]) { visited[index] = true; pending[count++] = target; }
        }
    }
    xr_free(visited);
    xr_free(pending);
    return lower_unsupported(c, backedge ? "recursive enum payload requires an indirect value plan" :
        "enum payload field type");
}
/* The active variant selects the owner walk. Ordinary block owners move
 * into the payload. Persistent functions keep an independent code lease. */
static bool lower_sum_payload_carrier(Lower *c, XrXirType owner, XrXirType type, XrLirType *output, XrLirType *element) {
    if (!lower_receive_type(c, type)) return false;
    XrLirType carrier = lower_type(c, type);
    if (!carrier) return lower_missing_sum_field(c, owner, type);
    *element = XR_LIR_TYPE_INVALID;
    if (carrier >= XR_LIR_TYPE_COUNT) {
        XrLirTypeView shape;
        if (xr_lir_type_view(c->module, carrier, &shape) != XR_LIR_OK || shape.kind == XR_LIR_TYPE_SLICE ||
            shape.kind == XR_LIR_TYPE_CELL ||
            shape.kind == XR_LIR_TYPE_FIXED_ARRAY)
            return lower_unsupported(c, "enum payload field without an inline value plan");
        if (shape.kind == XR_LIR_TYPE_CALLABLE) {
            XrLirCallableType signature;
            if (!xr_xir_type_is_enum(c->source->types, owner) ||
                xr_lir_callable_type_view(c->module, carrier, &signature) != XR_LIR_OK ||
                !(signature.flags & XR_LIR_CALLABLE_SENDABLE) || (signature.flags & XR_LIR_CALLABLE_C_ABI))
                return lower_unsupported(c, "enum callback requires a Sendable function");
        }
        /* An optional Array keeps its element owner apart from a plain value plan. */
        if (shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_ARRAY)
            return lower_unsupported(c, "enum payload field of an optional Array");
        *output = carrier; return true;
    }
    switch (carrier) {
    case XR_LIR_I1: case XR_LIR_I8: case XR_LIR_I16: case XR_LIR_I32: case XR_LIR_I64:
    case XR_LIR_U8: case XR_LIR_U16: case XR_LIR_U32: case XR_LIR_U64:
    case XR_LIR_F32: case XR_LIR_F64: case XR_LIR_RUNE:
    case XR_LIR_STRING: case XR_LIR_MAP_STRING_I64: case XR_LIR_MAP_STRING_STRING: case XR_LIR_SET_I64:
        *output = carrier; return true;
    case XR_LIR_ARRAY:
        *element = lower_array_element(c, type);
        if (!*element) return lower_unsupported(c, "enum payload Array has no exact element");
        *output = carrier; return true;
    default: return lower_unsupported(c, "enum payload field of a non-scalar type");
    }
}
static bool lower_managed_copy(LowerFunction *, uint32_t, XrLirValue, XrLirValue *);
/* A data union is a compiler-synthesized enum: its canonical member ordinals are
 * the variant ordinals, and each variant carries exactly its member value. The
 * tag separates members that share a numeric family, so `A | B` and `B | A`
 * receive one physical type and `is A` is one tag comparison. Class-only unions
 * keep the class-handle layout (no stored tag), see lower_receive_type. */
static bool lower_receive_data_union_sum(Lower *c, XrXirType type) {
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (c->constructed_types[index]) return true;
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (!node || node->kind != XR_XIR_TYPE_DATA_UNION || node->parameter_count < 2 ||
        node->parameter_count > 65535 || !node->parameters)
        return lower_unsupported(c, "data union has no canonical member list");
    uint32_t count = node->parameter_count;
    XrLirRecordField *fields = lower_alloc(c, count, sizeof(*fields));
    XrLirSumVariant *variants = lower_alloc(c, count, sizeof(*variants));
    if (!fields || !variants) { xr_free(fields); xr_free(variants); return false; }
    XrLirType collection = XR_LIR_TYPE_INVALID;
    if (count == 2 && node->parameters[0].type == XR_XIR_STRING) {
        XrXirType member = node->parameters[1].type;
        if (xr_xir_json_scalar_map_element(c->source->types, member) != XR_XIR_UNIT)
            collection = lower_type(c, member);
    }
    bool good = true;
    for (uint32_t p = 0; p < count && good; ++p) {
        XrLirType carrier = XR_LIR_TYPE_INVALID, element = XR_LIR_TYPE_INVALID;
        XrXirType member = node->parameters[p].type;
        if (member == XR_XIR_RUNE) carrier = XR_LIR_RUNE;
        else if (p == 1 && xr_lir_scalar_map_type(collection)) carrier = collection;
        else if (!lower_sum_payload_carrier(c, type, member, &carrier, &element)) { good = false; break; }
        fields[p] = (XrLirRecordField){.type = carrier, .array_element = element};
        variants[p] = (XrLirSumVariant){.field_begin=p,.field_count=1};
    }
    if (good) good = lower_build(c, xr_lir_sum_type(c->module, fields, count, variants, count,
        &c->constructed_types[index]));
    xr_free(fields); xr_free(variants);
    return good;
}
/* A nominal enum becomes one tagged-sum LIR type. Construction, tag reads and
 * payload reads lower to SUM_NEW, SUM_TAG and SUM_GET. */
static bool lower_receive_enum_sum(Lower *c, XrXirType type) {
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (c->constructed_types[index]) return true;
    XrXirTypeDescription description = {0};
    if (xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
        c->source->types, type, &description) != XR_XIR_OK ||
        description.kind != XR_XIR_TYPE_NOMINAL || description.nominal_kind != XR_XIR_NOMINAL_ENUM ||
        !description.variant_count || !description.variants || description.field_count > 65535)
        return lower_unsupported(c, "enum type has no resolved Checked variants");
    uint32_t field_count = description.field_count;
    XrLirRecordField *fields = field_count ? lower_alloc(c, field_count, sizeof(*fields)) : NULL;
    XrLirSumVariant *variants = lower_alloc(c, description.variant_count, sizeof(*variants));
    if ((field_count && !fields) || !variants) { xr_free(fields); return false; }
    XrXirTaskResultType task_result = {0};
    bool observation = xr_xir_task_result_type_info(c->source->types, type, &task_result);
    bool unit_success = observation && task_result.element == XR_XIR_UNIT;
    LowerErrorKind kind = c->error_types ? (LowerErrorKind)c->error_types[index] : LOWER_ERROR_UNKNOWN;
    bool error = kind == LOWER_ERROR_PLAIN || kind == LOWER_ERROR_STRUCTURED;
    bool recursive_array = false;
    for (uint32_t f = 0; f < field_count; ++f) {
        XrXirFieldDescription member = {0};
        if (!lower_record_member(c, &description, f, &member)) { xr_free(fields); xr_free(variants); return false; }
        if (xr_xir_type_is_array(c->source->types, member.type) &&
            xr_xir_array_element(c->source->types, member.type) == type) recursive_array = true;
    }
    if (recursive_array && (!lower_inline_array_enum(c, type, LOWER_ENUM_RECURSIVE_GROUP) ||
        error || description.instance->argument_count)) {
        xr_free(fields); xr_free(variants);
        return lower_unsupported(c, "enum payload field type");
    }
    bool named = recursive_array || error || (!field_count && !description.instance->argument_count);
    bool good = true;
    uint32_t physical_fields = 0;
    for (uint32_t v = 0; v < description.variant_count && good; ++v) {
        XrXirNominalVariant variant = description.variants[v];
        if (variant.field_begin > field_count || variant.field_count > field_count - variant.field_begin) {
            good = lower_unsupported(c, "enum variant payload range is not resolved");
            break;
        }
        /* The Checked sum retains the Success value field. Unit has one
         * inhabitant and needs only its variant tag in the value image. */
        uint32_t stored = unit_success && v == XR_XIR_TASK_RESULT_SUCCESS ? 0 : variant.field_count;
        variants[v] = (XrLirSumVariant){.field_begin=physical_fields,.field_count=stored,
            .name=named ? variant.name.bytes : NULL,.name_length=named ? variant.name.length : 0};
        for (uint32_t f = 0; f < stored && good; ++f) {
            XrXirFieldDescription member = {0};
            if (!lower_record_member(c, &description, variant.field_begin + f, &member)) { good = false; break; }
            XrLirType carrier = XR_LIR_TYPE_INVALID, element = XR_LIR_TYPE_INVALID;
            if (observation && member.type == XR_XIR_ERROR) carrier = XR_LIR_ERASED_ERROR;
            else if (observation && member.type == XR_XIR_PANIC_INFO) carrier = XR_LIR_PANIC_INFO;
            else if (recursive_array && xr_xir_type_is_array(c->source->types, member.type) &&
                xr_xir_array_element(c->source->types, member.type) == type) carrier = XR_LIR_ARRAY;
            else if (!lower_sum_payload_carrier(c, type, member.type, &carrier, &element)) { good = false; break; }
            XrLirCallableType signature;
            if (stored != 1 && carrier >= XR_LIR_TYPE_COUNT &&
                xr_lir_callable_type_view(c->module, carrier, &signature) == XR_LIR_OK) {
                good = lower_unsupported(c, "enum callback sharing a variant with other fields"); break;
            }
            if (error && carrier != XR_LIR_STRING && lir_pod_scalar(carrier) >= XR_POD_SCALAR_COUNT &&
                !(kind == LOWER_ERROR_STRUCTURED && (xr_lir_class_payload(c->module,carrier,NULL) ||
                    lower_is_fieldless_nominal_enum(c,member.type)))) {
                good = lower_unsupported(c,"error enum field other than a scalar or String"); break;
            }
            fields[physical_fields++] = (XrLirRecordField){.type=carrier,.array_element=element,
                .name=(error || recursive_array) ? member.name.bytes : NULL,
                .name_length=(error || recursive_array) ? member.name.length : 0};
        }
    }
    if (good && observation && lower_is_fieldless_nominal_enum(c, task_result.error)) {
        good = lower_receive_type(c, task_result.error) && lower_build(c,
            xr_lir_internal_task_result_type(c->module, lower_type(c, task_result.error), fields,
                physical_fields, variants, &c->constructed_types[index]));
    } else if (good && named) {
        XrLirRecordIdentity identity={.module=description.module.bytes,.module_length=description.module.length,
            .name=description.name.bytes,.name_length=description.name.length,
            .exported=description.definition ? description.definition->exported : description.identity->exported};
        if (recursive_array) {
            good = lower_build(c, xr_lir_internal_recursive_array_sum(c->module, &identity, fields, physical_fields,
                variants, description.variant_count, &c->constructed_types[index]));
        } else {
            good = lower_build(c, error ? xr_lir_error_sum_type(c->module,&identity,fields,physical_fields,variants,
                description.variant_count,&c->constructed_types[index]) :
                xr_lir_internal_payloadless_enum_type(c->module,&identity,variants,
                    description.variant_count,&c->constructed_types[index]));
        }
    } else if (good) {
        good = lower_build(c,xr_lir_sum_type(c->module,fields,physical_fields,variants,
            description.variant_count,&c->constructed_types[index]));
    }
    if (good && error) {
        const XrXirProofContext proof = {.module=c->source, .owner={.kind=XR_XIR_CONTEXT_CLOSED}};
        XrXirStatus status = xr_xir_compile_type_markers_prove(xr_xir_compile_artifact_context(c->request->closed),
            &proof, type, XR_XIR_CONSTRAINT_SENDABLE);
        if (status != XR_XIR_OK && status != XR_XIR_BAD_TYPE) {
            lower_error(c, status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_UNSUPPORTED,
                "cannot prove whether a displaced error may cross a task boundary");
            good = false;
        } else c->module->types[c->constructed_types[index] - XR_LIR_TYPE_COUNT].error_sendable = status == XR_XIR_OK;
    }
    xr_free(fields); xr_free(variants);
    return good;
}
/* An error union bound becomes the LIR error union of its member enums, in
 * the canonical member order, so a member's variant is its ordinal. */
static bool lower_receive_error_union(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (!c->error_types || c->error_types[index] != LOWER_ERROR_UNION)
        return lower_unsupported(c, c->error_types && c->error_types[index] == LOWER_ERROR_FIELD ?
            "error enum field other than a scalar or String" : "error union member other than an error enum");
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    if (c->constructed_types[index]) return true;
    XrLirType *members = lower_alloc(c, node->parameter_count, sizeof(*members));
    if (!members) return false;
    bool good = true;
    for (uint32_t p = 0; p < node->parameter_count && good; ++p) {
        good = lower_receive_type(c, node->parameters[p].type);
        members[p] = good ? lower_type(c, node->parameters[p].type) : XR_LIR_TYPE_INVALID;
    }
    if (good) good = lower_build(c, xr_lir_error_union_type(c->module, members, node->parameter_count,
        &c->constructed_types[index]));
    xr_free(members);
    return good;
}
static bool lower_receive_json_map(Lower *c) {
    c->maps = true;
    return c->json_map || (lower_receive_type(c, XR_XIR_JSON_VALUE) &&
        lower_build(c, xr_lir_json_map_type(c->module, c->json_scalar, &c->json_map)));
}

static bool lower_receive_array_collection(Lower *c, XrXirType inner) {
    if (lower_constructed_type(c, inner)) return true;
    if (!lower_receive_type(c, inner)) return false;
    if (!c->constructed_types)
        c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    XrLirType *element = &c->constructed_types[(uint32_t)inner - XR_XIR_CONSTRUCTED_TYPE_BASE];
    XrLirType child = xr_xir_type_is_map(c->source->types, inner) ?
        lower_type(c, inner) : lower_array_element(c, inner);
    return lower_build(c, xr_lir_intern_array_element(c->module, child, element)) &&
        lower_build(c, xr_lir_require_inline_array_element(c->module, *element));
}

/* Only admitted payloads and signatures receive physical type identities.
 * An unused source descriptor cannot change the retained program's frontier. */
static bool lower_receive_buffer_carrier(Lower *c, uint32_t storage, const char *name, size_t length, XrLirType *type) {
    const XrLirRecordIdentity identity = {.module=XR_NATIVE_BUFFER_STORAGE_MODULE,
        .module_length=sizeof(XR_NATIVE_BUFFER_STORAGE_MODULE) - 1,.name=name,.name_length=(uint32_t)length,
        .native_id=storage};
    return *type || lower_build(c, xr_lir_internal_named_class_type(c->module,
        &identity, NULL, 0, XR_LIR_TYPE_INVALID, type));
}
static bool lower_receive_type(Lower *c, XrXirType type) {
    if (lower_extra_catch_union(c, type)) return true;
    XrLirType array_element = lower_array_element(c, type);
    c->module->needs_bool_array |= array_element == XR_LIR_I1;
    c->module->needs_rune_array |= array_element == XR_LIR_RUNE;
    c->module->needs_u32_array |= array_element == XR_LIR_U32;
    if (xr_lir_task_handle(array_element)) {
        uint32_t family = xr_lir_internal_array_family(array_element);
        c->module->task_array_families[family - XR_LIR_ARRAY_VALUE_FAMILIES] = true;
    }
    if (type == XR_XIR_JSON_VALUE)
        return c->json_scalar || lower_build(c, xr_lir_internal_json_scalar_type(c->module, &c->json_scalar));
    if (type == XR_XIR_BUFFER_STORAGE)
        return lower_receive_buffer_carrier(c, XR_NATIVE_DECLARATION_BUFFER_STORAGE,
            XR_NATIVE_BUFFER_STORAGE_NAME, sizeof(XR_NATIVE_BUFFER_STORAGE_NAME) - 1, &c->buffer_storage);
    if (lower_json_map_type(c, type)) return lower_receive_json_map(c);
    XrXirType nested = lower_nested_array_element(c, type);
    if (nested) return lower_receive_array_collection(c, nested);
    XrXirType map_item = xir_json_scalar_map_array_element(c->source->types, type);
    if (map_item) return lower_receive_array_collection(c, map_item);
    XrXirType map_cell = xr_xir_cell_element(c->source->types, type);
    if (xr_xir_type_is_class(c->source->types, map_cell)) {
        if (lower_constructed_type(c, type)) return true;
        if (!lower_receive_type(c, map_cell) || !c->constructed_types) return false;
        return lower_build(c, xr_lir_class_ref_type(c->module, lower_type(c, map_cell),
            &c->constructed_types[type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
    }
    if (lower_local_map_type(c, map_cell)) {
        if (lower_constructed_type(c, type)) return true;
        if (!lower_receive_type(c, map_cell)) return false;
        if (!c->constructed_types)
            c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
        if (!c->constructed_types) return false;
        return lower_build(c, xr_lir_local_map_binding_type(c->module, lower_type(c, map_cell),
            &c->constructed_types[type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
    }
    XrXirType map_row = lower_record_map_row(c, type);
    if (map_row != XR_XIR_UNIT) {
        c->maps = true;
        if (lower_constructed_type(c, type)) return true;
        if (!lower_receive_type(c, map_row) || !c->constructed_types)
            return lower_unsupported(c, "ordered Map requires its exact named record layout");
        return lower_build(c, xr_lir_record_map_type(c->module, lower_type(c, map_row),
            &c->constructed_types[type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
    }
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (node && node->kind == XR_XIR_TYPE_MUT_PTR && node->element == XR_XIR_U8)
        return lower_receive_buffer_carrier(c, XR_NATIVE_DECLARATION_BUFFER_MUT_PTR,
            XR_NATIVE_BUFFER_MUT_PTR_NAME, sizeof(XR_NATIVE_BUFFER_MUT_PTR_NAME) - 1, &c->buffer_pointer);
    if (node && node->kind == XR_XIR_TYPE_PTR && node->element == XR_XIR_U8)
        return lower_receive_buffer_carrier(c, XR_NATIVE_DECLARATION_BUFFER_PTR,
            XR_NATIVE_BUFFER_PTR_NAME, sizeof(XR_NATIVE_BUFFER_PTR_NAME) - 1, &c->readonly_pointer);
    if (node && node->kind == XR_XIR_TYPE_UNION) return lower_receive_error_union(c, type, node);
    if (node && node->kind == XR_XIR_TYPE_DATA_UNION) {
        /* A Class-identity data union is physically one nominal class handle.
         * It therefore reuses the first admitted member's Class physical type;
         * every member is materialized so an `is` target always has a class
         * identity row in the receiving value image. */
        if (xr_xir_data_union_all_classes(c->source->types, type)) {
            if (node->parameter_count < 2 || !node->parameters) return lower_unsupported(c, "empty data union");
            if (!c->constructed_types)
                c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
            if (!c->constructed_types) return false;
            uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (c->constructed_types[index]) return true;
            for (uint32_t p = 0; p < node->parameter_count; ++p)
                if (!lower_receive_type(c, node->parameters[p].type)) return false;
            XrLirType physical = lower_type(c, node->parameters[0].type);
            if (!physical) return lower_unsupported(c, "data union member has no physical class identity");
            c->constructed_types[index] = physical;
            return true;
        }
        return lower_receive_data_union_sum(c, type);
    }
    if (node && node->kind == XR_XIR_TYPE_NOMINAL && xr_xir_type_is_enum(c->source->types, type))
        return lower_receive_enum_sum(c, type);
    XrXirType inline_element = lower_inline_array_source_element(c, type);
    if (inline_element) {
        bool received = lower_receive_type(c, inline_element);
        if (!received) return false;
        c->arrays = true;
        return lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, inline_element)));
    }
    if (node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE)) {
        XrLirType element = lower_type(c, node->element);
        bool exclusive = node->kind == XR_XIR_TYPE_MUT_SLICE;
        if (!xr_lir_array_window_element(element))
            return lower_unsupported(c, "Array view element type");
        if (!c->constructed_types)
            c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
        if (!c->constructed_types) return false;
        uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
        return c->constructed_types[index] || lower_build(c,
            exclusive ? xr_lir_mutable_window_type(c->module, element, &c->constructed_types[index]) :
                xr_lir_slice_type(c->module, element, &c->constructed_types[index]));
    }
    if (node && node->kind == XR_XIR_TYPE_CALLABLE) {
        if (lower_string_map_type(c, node->result))
            return lower_unsupported(c, "String Map callable signature");
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (lower_string_map_type(c, node->parameters[p].type))
                return lower_unsupported(c, "String Map callable signature");
        return lower_receive_callable(c, type, node);
    }
    if (node && node->kind == XR_XIR_TYPE_NULLABLE) {
        const XrXirTypeNode *child = xr_xir_type_node(c->source->types, node->element);
        if (child && (child->kind == XR_XIR_TYPE_SLICE || child->kind == XR_XIR_TYPE_MUT_SLICE))
            return lower_unsupported(c, "Nullable Slice requires a checked optional loan");
    }
    XrXirTypeDescription description = {0};
    if (node && (node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_TUPLE ||
        (node->kind == XR_XIR_TYPE_NOMINAL && (xr_xir_type_is_class(c->source->types, type) ||
            lower_record_description(c, type, &description)))))
        return lower_receive_record_shapes(c, type);
    if (!node || node->kind != XR_XIR_TYPE_FIXED_ARRAY) return true;
    if (!c->constructed_types) {
        c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
        if (!c->constructed_types) return false;
    }
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    return c->constructed_types[index] || lower_build(c, xr_lir_fixed_array_type(c->module,
        lower_type(c, node->element), node->parameter_count, &c->constructed_types[index]));
}

static XrLirOp lower_terminator_op(XrXirOp op) {
    switch (op) {
        case XR_XIR_RETURN: return XR_LIR_RET;
        case XR_XIR_JUMP: case XR_XIR_CLEANUP_REGISTER: case XR_XIR_CLEANUP_LEAVE:
        case XR_XIR_CLEANUP_ERROR:
        case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH: case XR_XIR_ITERATOR_CLOSE:
            return XR_LIR_BR;
        case XR_XIR_BRANCH: case XR_XIR_TASK_TIMEOUT: return XR_LIR_CONDBR;
        case XR_XIR_INVOKE: return XR_LIR_INVOKE;
        case XR_XIR_INVOKE_INDIRECT: return XR_LIR_INVOKE_INDIRECT;
        case XR_XIR_TASK_AWAIT: return XR_LIR_TASK_AWAIT;
        case XR_XIR_TASK_AWAIT_RESULT: return XR_LIR_TASK_WAIT_RESULT;
        case XR_XIR_SCOPE_JOIN: return XR_LIR_SCOPE_JOIN;
        case XR_XIR_THROW: return XR_LIR_RETURN_ERROR;
        case XR_XIR_PANIC_ERROR: return XR_LIR_PANIC_ERROR;
        default: return XR_LIR_OP_INVALID;
    }
}

static XrLirOp lower_checked_terminator_op(Lower *c, XrXirOp op) {
    XrLirOp result = lower_terminator_op(op);
    if (result == XR_LIR_OP_INVALID) {
        const char *name = xr_xir_op_name(op);
        char feature[96];
        snprintf(feature, sizeof(feature), "block terminator %s", name ? name : "with unknown opcode");
        lower_unsupported(c, feature);
    }
    return result;
}

/* The three predicates share one operation; their selector is the declaration's
 * intrinsic implementation ordinal in runtime order. */
static uint32_t lower_string_test_selector(XrNativeIntrinsicImplementation implementation) {
    switch (implementation) {
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_CONTAINS: return 0;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_STARTS_WITH: return 1;
    case XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_ENDS_WITH: return 2;
    default: return UINT32_MAX;
    }
}

static XrLirOp lower_intrinsic_operation(const XrXirInstruction *instruction) {
    const XrNativeIntrinsicDeclaration *call = xr_xir_intrinsic(instruction->immediate);
    if (!call) return XR_LIR_OP_INVALID;
    if (xr_xir_intrinsic_math_id(call))
        return instruction->type == XR_XIR_F64 && instruction->args[1] == call->member->parameter_count + 1
            ? XR_LIR_CALL : XR_LIR_OP_INVALID;
    if (call->implementation == XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE)
        return instruction->type == XR_XIR_STRING && instruction->args[1] == 3 ? XR_LIR_STRING_SLICE : XR_LIR_OP_INVALID;
    if (lower_string_test_selector(call->implementation) != UINT32_MAX)
        return instruction->type == XR_XIR_BOOL && instruction->args[1] == 2 ? XR_LIR_STRING_TEST : XR_LIR_OP_INVALID;
    return XR_LIR_OP_INVALID;
}

static bool lower_known(const XrXirInstruction *instruction) {
    switch (instruction->op) {
        case XR_XIR_CALL_INTRINSIC: return lower_intrinsic_operation(instruction) != XR_LIR_OP_INVALID;
        case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_DISCARD: case XR_XIR_INVOKE_ERROR:
            return true;
        case XR_XIR_STRUCT_NEW: case XR_XIR_STRUCT_GET:
        case XR_XIR_PROTECTED_SLOT_NEW: case XR_XIR_PROTECTED_SLOT_READ: case XR_XIR_PROTECTED_SLOT_REF:
        case XR_XIR_CLASS_NEW: case XR_XIR_CLASS_GET:
        case XR_XIR_OBJECT_PLACE: case XR_XIR_FIELD_PLACE: case XR_XIR_CELL_PROJECT: case XR_XIR_CLASS_SET:
        case XR_XIR_FUNCTION_REF: case XR_XIR_FUNCTION_WEAKEN: case XR_XIR_CALL_INDIRECT:
        case XR_XIR_RANGE_CHECK:
        case XR_XIR_ASSERT_CONDITION:
        case XR_XIR_TUPLE_NEW: case XR_XIR_TUPLE_FIELD: case XR_XIR_SLOT_GROUP_INIT:
        case XR_XIR_CLOCK_NANOS: case XR_XIR_UTC_OFFSET_AT:
        case XR_XIR_VIEW_NEW: case XR_XIR_VIEW_REBORROW: case XR_XIR_VIEW_LEN:
        case XR_XIR_VIEW_GET: case XR_XIR_VIEW_SET: case XR_XIR_VIEW_COPY: case XR_XIR_VIEW_END:
        case XR_XIR_VIEW_CLEANUP: case XR_XIR_VIEW_MOVE:
        case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME:
        case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_NULLABLE_UNWRAP:
        case XR_XIR_JSON_NULL: case XR_XIR_JSON_VALUE_INJECT:
        case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN:
        case XR_XIR_FIXED_ARRAY_UPDATE:
        case XR_XIR_ARRAY_NEW: case XR_XIR_STRING_COPY_BYTES:
        case XR_XIR_BYTE_ARRAY_APPEND: case XR_XIR_BYTE_ARRAY_REPEAT:
        case XR_XIR_SET_NEW: case XR_XIR_SET_ADD:
        case XR_XIR_MAP_NEW: case XR_XIR_MAP_LITERAL: case XR_XIR_MAP_GET: case XR_XIR_MAP_INDEX: case XR_XIR_MAP_SET:
        case XR_XIR_HASH_LEN: case XR_XIR_HASH_CONTAINS: case XR_XIR_HASH_DELETE: case XR_XIR_HASH_CLEAR:
        case XR_XIR_HASH_KEYS: case XR_XIR_HASH_VALUES:
        case XR_XIR_HASH_KEY_AT: case XR_XIR_MAP_VALUE_AT:
        case XR_XIR_ARRAY_REPEAT:
        case XR_XIR_ARRAY_WITH_CAPACITY:
        case XR_XIR_ARRAY_LEN: case XR_XIR_ARRAY_CAPACITY: case XR_XIR_ARRAY_RESERVE:
        case XR_XIR_ARRAY_GET:
        case XR_XIR_ARRAY_SET:
        case XR_XIR_CLASS_ARRAY_SHIFT:
        case XR_XIR_ARRAY_PUSH:
        case XR_XIR_CELL_PLACE:
        case XR_XIR_SLOT_PLACE:
        case XR_XIR_PLACE_READ:
        case XR_XIR_PLACE_WRITE:
        case XR_XIR_SLOT_INIT:
        case XR_XIR_SLOT_LOAD:
        case XR_XIR_CELL_STRING_APPEND:
        case XR_XIR_CONST_STRING:
        case XR_XIR_CONST_BOOL:
        case XR_XIR_CONST_INT:
        case XR_XIR_CONST_FLOAT:
        case XR_XIR_CONST_RUNE:
        case XR_XIR_INTEGER_TO_RUNE:
        case XR_XIR_RUNE_IS_LETTER:
        case XR_XIR_RUNE_IS_NUMBER:
        case XR_XIR_RUNE_IS_ALPHANUMERIC:
        case XR_XIR_RUNE_IS_WHITESPACE:
        case XR_XIR_RUNE_TO_INTEGER:
        case XR_XIR_COPY:
        case XR_XIR_TO_STRING:
        case XR_XIR_CONCAT_STRING:
        case XR_XIR_LT_STRING: case XR_XIR_LE_STRING: case XR_XIR_GT_STRING: case XR_XIR_GE_STRING:
        case XR_XIR_STRING_REPLACE:
        case XR_XIR_STRING_LEN: case XR_XIR_STRING_INDEX_OF: case XR_XIR_STRING_LAST_INDEX_OF:
        case XR_XIR_I64_TRY_PARSE: case XR_XIR_F64_TRY_PARSE: case XR_XIR_BOOL_TRY_PARSE:
        case XR_XIR_ADD_INT:
        case XR_XIR_SUB_INT:
        case XR_XIR_MUL_INT:
        case XR_XIR_DIV_INT:
        case XR_XIR_REM_INT:
        case XR_XIR_AND_INT: case XR_XIR_OR_INT: case XR_XIR_XOR_INT:
        case XR_XIR_SHL_INT: case XR_XIR_SHR_INT:
        case XR_XIR_EQ_INT:
        case XR_XIR_NE_INT:
        case XR_XIR_LT_INT:
        case XR_XIR_LE_INT:
        case XR_XIR_GT_INT:
        case XR_XIR_GE_INT:
        case XR_XIR_EQUAL:
        case XR_XIR_ADD_FLOAT:
        case XR_XIR_SUB_FLOAT:
        case XR_XIR_MUL_FLOAT:
        case XR_XIR_DIV_FLOAT:
        case XR_XIR_NEG_FLOAT:
        case XR_XIR_EQ_FLOAT:
        case XR_XIR_NE_FLOAT:
        case XR_XIR_LT_FLOAT:
        case XR_XIR_LE_FLOAT:
        case XR_XIR_GT_FLOAT:
        case XR_XIR_GE_FLOAT:
        case XR_XIR_CONVERT_NUMBER:
        case XR_XIR_CALL:
        case XR_XIR_GO: case XR_XIR_GO_MAIN: case XR_XIR_SCOPED_GO: case XR_XIR_SCOPED_GO_MAIN: case XR_XIR_SCOPE_BEGIN:
        case XR_XIR_GO_BACKGROUND: case XR_XIR_GO_MAIN_BACKGROUND:
        case XR_XIR_GO_PINNED: case XR_XIR_SCOPED_GO_PINNED: case XR_XIR_GO_PINNED_BACKGROUND:
        case XR_XIR_ATOMIC_NEW: case XR_XIR_ATOMIC_LOAD: case XR_XIR_ATOMIC_STORE:
        case XR_XIR_ATOMIC_ADD: case XR_XIR_ATOMIC_SUB: case XR_XIR_ATOMIC_FETCH_ADD:
        case XR_XIR_ATOMIC_TOGGLE: case XR_XIR_ATOMIC_COMPARE_EXCHANGE:
        case XR_XIR_ATOMIC_FETCH_SUB: case XR_XIR_ATOMIC_SWAP:
        case XR_XIR_CHANNEL_NEW: case XR_XIR_CHANNEL_TRY_SEND: case XR_XIR_CHANNEL_TRY_RECV:
        case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_RECV_TIMEOUT:
        case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_RECV: case XR_XIR_CHANNEL_RECV_OR: case XR_XIR_CHANNEL_SELECT:
        case XR_XIR_PANIC_CODE: case XR_XIR_PANIC_MESSAGE: case XR_XIR_PANIC_REPLACED_ERROR:
        case XR_XIR_TASK_LOCAL_LOOKUP: case XR_XIR_TASK_LOCAL_PUSH: case XR_XIR_TASK_LOCAL_POP:
        case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD:
        case XR_XIR_TASK_POLL: case XR_XIR_TASK_CANCEL: case XR_XIR_TASK_CHECK_CANCELLED: case XR_XIR_TASK_IS_MAIN:
        case XR_XIR_SUSPEND:
        case XR_XIR_THREAD_JOIN: case XR_XIR_THREAD_DONE:
        case XR_XIR_TIMER_AFTER_MS: case XR_XIR_TASK_YIELD:
        case XR_XIR_CHANNEL_CAPACITY: case XR_XIR_CHANNEL_IS_CLOSED: case XR_XIR_CHANNEL_CLOSE:
        case XR_XIR_CHANNEL_PRODUCE: case XR_XIR_CHANNEL_MERGE:
        case XR_XIR_PRINT:
        case XR_XIR_PHI:
        case XR_XIR_CELL_NEW:
        case XR_XIR_CELL_READ:
        case XR_XIR_CELL_WRITE:
        case XR_XIR_LOCAL_NEW:
        case XR_XIR_LOCAL_UNINIT:
        case XR_XIR_LOCAL_READ:
        case XR_XIR_LOCAL_WRITE:
        case XR_XIR_DATA_UNION_INJECT:
        case XR_XIR_DATA_UNION_IS: case XR_XIR_DATA_UNION_GET:
        case XR_XIR_ENUM_NEW: case XR_XIR_ENUM_TAG: case XR_XIR_ENUM_GET:
            return true;
        default:
            return lower_terminator_op(instruction->op) != XR_LIR_OP_INVALID;
    }
}

static bool lower_empty_error(XrXirType);
static bool lower_cleanup_pipe_endpoint_site(const Lower *, const XrXirFunction *, uint32_t, uint32_t);
static bool lower_cleanup_pipe_read_site(const Lower *, const XrXirFunction *, uint32_t, uint32_t);
static bool lower_cleanup_process_wait_site(const void *, const XrXirFunction *, uint32_t, uint32_t);
static bool lower_invoke_array_ref(const Lower *c, XrXirType type) {
    return lower_type(c, type) == XR_LIR_ARRAY_CELL &&
        xr_lir_invoke_array_ref_element(lower_array_element(c, xr_xir_cell_element(c->source->types, type)));
}

#include "xlir_lower_class_calls.inc.c"

typedef struct LowerStorageCall { uint32_t caller; size_t next; } LowerStorageCall;

static bool lower_storage_call(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op, uint32_t *target) {
    if ((f->parameter_count && !f->parameters) ||
        op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
        op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0] ||
        (op->args[1] && !f->operands)) return false;
    uint32_t callee = (uint32_t)op->immediate;
    const XrXirFunction *to = &c->source->functions[callee];
    bool reference = op->op == XR_XIR_FUNCTION_REF;
    uint32_t count = reference ? c->source->declarations->functions[callee].capture_count : to->parameter_count;
    if (c->initializer_owner[callee] != UINT32_MAX || (!reference && op->type != to->result) ||
        op->args[1] != count || count > to->parameter_count || (to->parameter_count && !to->parameters)) return false;
    for (uint32_t a = 0; a < op->args[1]; ++a) {
        uint32_t value = f->operands[op->args[0] + a];
        if ((uint64_t)value >= (uint64_t)f->parameter_count + f->instruction_count) return false;
        XrXirType actual = xr_xir_operand_type(f, value), formal = to->parameters[a];
        /* Contextual callback effects can produce different IDs on a verified call.
         * That weakening does not change which declaration needs module state. */
        if (actual != formal && xr_xir_compile_callable_weakening(xr_xir_compile_artifact_context(c->request->closed),
                c->source->types, actual, formal) != XR_XIR_OK) return false;
    }
    *target = callee;
    return true;
}

static bool lower_storage_target(const Lower *c, uint32_t caller, uint32_t instruction, uint32_t *target) {
    const LowerClassCall *method = lower_class_call(c,caller,instruction);
    if (method) {
        *target = method->callee - 1;
        return true;
    }
    const XrXirFunction *body = &c->source->functions[caller];
    const XrXirInstruction *op = &body->instructions[instruction];
    return (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE || op->op == XR_XIR_FUNCTION_REF) &&
        lower_storage_call(c,body,op,target);
}

/* One trailing capability follows the reverse call and code-reference graph. Local SSA
 * Cells do not require module storage, and storage-free helpers keep their ABI. */
static bool lower_storage_closures(Lower *c) {
    uint32_t count = c->source->function_count;
    size_t *heads = lower_alloc(c, count, sizeof(*heads));
    uint32_t *queue = lower_alloc(c, count, sizeof(*queue));
    LowerStorageCall *calls = NULL;
    size_t edges = 0, queued = 0;
    c->state_required = lower_alloc(c, count, 1);
    bool good = heads && queue && c->state_required;
    if (!good) goto done;
    for (uint32_t f = 0; f < count; ++f) {
        heads[f] = SIZE_MAX;
        if (c->active_modules[c->source->declarations->functions[f].module] && !lower_class_calls_plan(c,f)) {
            good = false;
            goto done;
        }
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op == XR_XIR_SLOT_INIT || op->op == XR_XIR_SLOT_GROUP_INIT || op->op == XR_XIR_SLOT_LOAD ||
                op->op == XR_XIR_SLOT_PLACE)
                c->state_required[f] = 1;
            uint32_t target;
            if (lower_storage_target(c,f,i,&target)) {
                const LowerClassCall *method = lower_class_call(c, f, i);
                size_t extra = method ? method->override_count : 0;
                if (extra >= SIZE_MAX - edges) {
                    lower_error(c, XR_LIR_OUT_OF_MEMORY, "module call edge count overflow");
                    good = false;
                    goto done;
                }
                edges += 1 + extra;
            }
        }
    }
    calls = lower_alloc(c, edges, sizeof(*calls));
    if (edges && !calls) { good = false; goto done; }
    size_t at = 0;
    for (uint32_t f = 0; f < count; ++f) {
        const XrXirFunction *body = &c->source->functions[f];
        if (c->state_required[f]) queue[queued++] = f;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            uint32_t target;
            if (!lower_storage_target(c,f,i,&target)) continue;
            XR_DCHECK(at < edges, "the immutable call graph retains its counted edges");
            calls[at] = (LowerStorageCall){f, heads[target]};
            heads[target] = at++;
            const LowerClassCall *method = lower_class_call(c, f, i);
            for (uint32_t j = 0; method && j < method->override_count; ++j) {
                target = method->overrides[j];
                calls[at] = (LowerStorageCall){f, heads[target]};
                heads[target] = at++;
            }
        }
    }
    XR_DCHECK(at == edges && queued <= count, "each initial state user is queued once");
    for (size_t cursor = 0; cursor < queued; ++cursor)
        for (size_t edge = heads[queue[cursor]]; edge != SIZE_MAX; edge = calls[edge].next) {
            uint32_t caller = calls[edge].caller;
            if (c->state_required[caller]) continue;
            XR_DCHECK(queued < count, "each function receives its capability once");
            c->state_required[caller] = 1;
            queue[queued++] = caller;
        }
done:
    xr_free(calls);
    xr_free(queue);
    xr_free(heads);
    return good;
}

static uint32_t lower_hidden_state(const Lower *c, uint32_t function) {
    return c->state_layout.slot_count && c->state_required[function] ? 1u : 0u;
}

static bool lower_synthetic_status_projected(Lower *, XrLirFunction, XrLirBlock *,
    XrLirType, XrLirValue *, XrLirSource, XrLirValue *, uint32_t);
#include "xlir_lower_class_dispatch.inc.c"

/* Constructors retain their declaration identity until publication. Readers
 * use the actual reference produced at the source SLOT_LOAD instruction. */
static uint32_t lower_module_cell(const Lower *c, uint32_t function, uint32_t value) {
    if (!c->module_cells) return UINT32_MAX;
    const XrXirFunction *f = &c->source->functions[function];
    if (value < f->parameter_count || value - f->parameter_count >= f->instruction_count)
        return UINT32_MAX;
    uint32_t index = value - f->parameter_count;
    if (c->module_cells[function] && c->module_cells[function][index] != UINT32_MAX)
        return c->module_cells[function][index];
    const XrXirInstruction *op = &f->instructions[index];
    const XrXirDeclarations *d = c->source->declarations;
    if (op->op == XR_XIR_SLOT_LOAD && op->immediate >= 0 &&
        (uint64_t)op->immediate < d->slot_count && d->slots[op->immediate].mutable)
        return (uint32_t)op->immediate;
    return UINT32_MAX;
}

static void lower_modules_free(Lower *c) {
    lower_class_calls_free(c);
    xr_free(c->error_types);
    xr_xir_class_cycles_free(c->class_cycles);
    xr_free(c->class_types);
    xr_free(c->constructed_types);
    xr_free(c->constructed_frames);
    if (c->module_cells)
        for (uint32_t f = 0; f < c->source->function_count; ++f)
            xr_free(c->module_cells[f]);
    xr_free(c->module_cells);
    xr_free(c->state_slots);
    xr_free(c->script_locals);
    xr_free((void *)c->state_layout.modules);
    xr_free((void *)c->state_layout.dependencies);
    xr_free((void *)c->state_layout.slots);
    xr_free(c->state_required);
    xr_free(c->worker_modes);
    xr_free(c->module_order);
    xr_free(c->active_modules);
    xr_free(c->initializer_owner);
    xr_free(c->initializer_errors);
}
static bool lower_modules(Lower *c) {
    const XrXirDeclarations *d = c->source->declarations;
    c->module_order = lower_alloc(c, d->module_count, sizeof(*c->module_order));
    c->active_modules = lower_alloc(c, d->module_count, 1);
    c->initializer_owner = lower_alloc(c, c->source->function_count, sizeof(*c->initializer_owner));
    if (!c->module_order || !c->active_modules || !c->initializer_owner)
        return false;
    for (uint32_t f = 0; f < c->source->function_count; ++f) c->initializer_owner[f] = UINT32_MAX;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        uint32_t init = d->modules[m].initializer;
        if (init >= c->source->function_count || c->initializer_owner[init] != UINT32_MAX ||
            d->modules[m].storage != XR_XIR_MODULE_FRESH_STORAGE)
            return lower_unsupported(c, "module initializer or receiving storage");
        c->initializer_owner[init] = m;
    }
    XrXirStatus status = xr_xir_compile_declarations_active(
        xr_xir_compile_artifact_context(c->request->closed), d, c->module_order,
        c->active_modules, &c->initialization_count);
    if (status != XR_XIR_OK) {
        lower_error(c, status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_UNSUPPORTED,
                    "cannot read Checked module initialization order");
        return false;
    }
    return true;
}
/* The receiving LIR owner copies the layout after declaration slots have
 * been assigned their canonical payload sizes and dense physical ordinals. */
static bool lower_state_layout(Lower *c) {
    const XrXirDeclarations *d = c->source->declarations;
    if (!d->slot_count) return true;
    c->state_slots = lower_alloc(c, d->slot_count, sizeof(*c->state_slots));
    XrLirStateSlot *slots = lower_alloc(c, d->slot_count, sizeof(*slots));
    c->state_layout.slots = slots;
    if (!c->state_slots || !slots) return false;
    uint64_t end = 0;
    uint32_t alignment = 1;
    for (uint32_t s = 0; s < d->slot_count; ++s) {
        c->state_slots[s] = UINT32_MAX;
        const XrXirSlot *slot = &d->slots[s];
        if (!c->active_modules[slot->module]) continue;
        XrXirType type = slot->type;
        if (slot->mutable) {
            if (!xr_xir_type_is_cell(c->source->types, type))
                return lower_unsupported(c, "mutable module slot without a Cell");
            type = xr_xir_cell_element(c->source->types, type);
        }
        if (!lower_receive_type(c, type)) return false;
        XrLirStateSlot physical = {.module = slot->module, .payload = lower_type(c, type),
            .mutable = slot->mutable != 0, .array_element = lower_array_element(c, type)};
        /* A root-module Task or Iterator is script-local: the entry keeps
         * its producing owner and every read names that owner directly. */
        if ((xr_lir_task_handle(physical.payload) || xr_lir_iterator_handle(physical.payload)) &&
            slot->module == d->root_module) {
            if (!c->script_locals)
                c->script_locals = lower_alloc(c, d->slot_count, sizeof(*c->script_locals));
            if (!c->script_locals) return false;
            c->script_locals[s] = UINT32_MAX;
            continue;
        }
        /* A script-local task cell reads its producing go. A stored handle
         * would lose the go that names its worker's business error. */
        if (xr_lir_task_handle(physical.payload) && lower_task_error(c, type) != XR_XIR_NEVER)
            return lower_unsupported(c, "module slot holding a task whose worker may throw");
        if ((xr_lir_internal_local_channel_type(c->module, physical.array_element) &&
                !xr_lir_internal_state_byte_sender_array(c->module, physical.array_element, physical.mutable)) ||
            !xr_lir_internal_state_payload(c->module, physical.payload, &physical.size, &physical.alignment)) {
            XrLirSource source = lower_slot_source(c, s);
            lower_error_source(c, XR_LIR_UNSUPPORTED,
                "module slot payload type is not supported by LIR lowering yet", &source);
            return false;
        }
        uint64_t padding = (physical.alignment - end % physical.alignment) % physical.alignment;
        if (end > UINT64_MAX - padding || end + padding > UINT64_MAX - physical.size) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "module payload size overflow");
            return false;
        }
        physical.offset = end + padding;
        end = physical.offset + physical.size;
        if (physical.alignment > alignment) alignment = physical.alignment;
        c->state_slots[s] = c->state_layout.slot_count;
        slots[c->state_layout.slot_count++] = physical;
    }
    if (!c->state_layout.slot_count) return true;
    uint64_t padding = (alignment - end % alignment) % alignment;
    if (end > UINT64_MAX - padding) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "aligned module payload size overflow");
        return false;
    }
    c->state_layout.payload_size = end + padding;
    c->state_layout.payload_alignment = alignment;
    XrLirStateModule *modules = lower_alloc(c, d->module_count, sizeof(*modules));
    c->state_layout.modules = modules;
    c->state_layout.module_count = d->module_count;
    if (!modules) return false;
    uint64_t dependencies = 0;
    for (uint32_t m = 0; m < d->module_count; ++m) {
        modules[m].first_dependency = (uint32_t)dependencies;
        dependencies += d->modules[m].dependency_count;
        if (dependencies > UINT32_MAX) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "module dependency count overflow");
            return false;
        }
        modules[m].dependency_count = d->modules[m].dependency_count;
    }
    c->state_layout.dependency_count = (uint32_t)dependencies;
    uint32_t *targets = lower_alloc(c, (size_t)dependencies, sizeof(*targets));
    c->state_layout.dependencies = targets;
    if (dependencies && !targets) return false;
    for (uint32_t m = 0; m < d->module_count; ++m)
        if (modules[m].dependency_count)
            memcpy(targets + modules[m].first_dependency, d->modules[m].dependencies,
                (size_t)modules[m].dependency_count * sizeof(*targets));
    return true;
}

/* A script-local slot, or the Cell of a mutable one, can use its producing
 * SSA owner only if the Closed program cannot observe the storage's identity
 * or a later write. Check every physical slot reference, including references
 * from unselected functions. */
static XrLirType lower_script_local_iterator(const Lower *c, uint32_t slot) {
    const XrXirSlot *declared = &c->source->declarations->slots[slot];
    XrXirType payload = declared->mutable ? xr_xir_cell_element(c->source->types, declared->type) : declared->type;
    return lower_iterator_type(c, payload);
}
static bool lower_script_local_uses(Lower *c) {
    if (!c->script_locals) return true;
    const XrXirDeclarations *d = c->source->declarations;
    uint32_t init = d->modules[d->root_module].initializer;
    for (uint32_t f = 0; f < c->source->function_count; ++f) {
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op == XR_XIR_SLOT_LOAD || op->op == XR_XIR_SLOT_PLACE) {
                if (c->script_locals[op->immediate] && (f != init || op->op != XR_XIR_SLOT_LOAD)) {
                    c->function = f;
                    c->instruction = i;
                    return lower_unsupported(c, lower_script_local_iterator(c, (uint32_t)op->immediate) ?
                        "observable module Iterator storage" : "observable module task storage");
                }
            }
            if (f != init || xr_xir_op_uses_owner_slots(op->op)) continue;
            uint32_t count = xir_instruction_operand_count(body, op, c->source);
            bool table = xr_xir_op_uses_operand_table(op->op);
            bool phi = op->op == XR_XIR_PHI;
            for (uint32_t a = phi ? 1 : 0; a < count; a += phi ? 2 : 1) {
                uint32_t value = table ? body->operands[op->args[0] + a] : op->args[a];
                uint32_t slot = lower_module_cell(c, f, value);
                if (slot == UINT32_MAX || !c->script_locals[slot]) continue;
                const XrXirInstruction *cell = &body->instructions[value - body->parameter_count];
                if (op->op == XR_XIR_SLOT_INIT && (uint32_t)op->immediate == slot &&
                    cell->op == XR_XIR_CELL_NEW) continue;
                if (op->op == XR_XIR_CELL_READ && cell->op == XR_XIR_SLOT_LOAD) continue;
                c->function = f;
                c->instruction = i;
                return lower_unsupported(c, lower_script_local_iterator(c, slot) ?
                    "escaping or writable module Iterator cell" : "escaping or writable module task cell");
            }
        }
    }
    return true;
}

static bool lower_channel_slot_pair(const Lower *c, uint32_t first, uint32_t count) {
    const XrXirSlot *slots = c->source->declarations->slots + first;
    return count == 2 && !slots[0].mutable && !slots[1].mutable &&
        xr_lir_channel_element_for_pair(lower_type(c, slots[0].type), lower_type(c, slots[1].type)) != XR_LIR_TYPE_INVALID;
}
/* The value a script-local slot publishes is a fresh owner defined before
 * the publication: a go that is not a scope member, or a call that returns
 * an Iterator, such as a generator's factory. */
static bool lower_script_local_producer(const Lower *c, const XrXirFunction *function, uint32_t value,
    uint32_t before) {
    if (value < function->parameter_count || value - function->parameter_count >= before) return false;
    const XrXirInstruction *producer = &function->instructions[value - function->parameter_count];
    if (producer->op == XR_XIR_GENERATOR_NEW || producer->op == XR_XIR_STRING_RUNES || producer->op == XR_XIR_CALL)
        return xr_lir_iterator_handle(lower_type(c, producer->type));
    return xr_xir_op_is_spawn(producer->op) && !xr_xir_op_is_scoped_spawn(producer->op);
}
static bool lower_state_constructors(Lower *c) {
    const XrXirDeclarations *d = c->source->declarations;
    if (!c->state_layout.slot_count && !c->script_locals) return true;
    c->module_cells = lower_alloc(c, c->source->function_count, sizeof(*c->module_cells));
    uint8_t *published = lower_alloc(c, d->slot_count, 1);
    if (!c->module_cells || !published) { xr_free(published); return false; }
    bool good = true;
    for (uint32_t m = 0; m < c->initialization_count && good; ++m) {
        uint32_t module = c->module_order[m], init = d->modules[module].initializer;
        const XrXirFunction *function = &c->source->functions[init];
        uint32_t *constructors = lower_alloc(c, function->instruction_count, sizeof(*constructors));
        c->module_cells[init] = constructors;
        if (!constructors) { good = false; break; }
        for (uint32_t i = 0; i < function->instruction_count; ++i) constructors[i] = UINT32_MAX;
        for (uint32_t i = 0; i < function->instruction_count && good; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            bool group = op->op == XR_XIR_SLOT_GROUP_INIT;
            if (op->op != XR_XIR_SLOT_INIT && !group) continue;
            c->function = init;
            c->instruction = i;
            uint64_t packed = (uint64_t)op->immediate;
            uint32_t first = group ? (uint32_t)(packed >> 32) : (uint32_t)packed;
            uint32_t count = group ? (uint32_t)packed : 1;
            if (!count || first >= d->slot_count || count > d->slot_count - first ||
                (!group && (op->immediate < 0 || packed > UINT32_MAX)) ||
                (group && (op->args[1] != count || op->args[0] > function->operand_count ||
                    count > function->operand_count - op->args[0]))) {
                good = lower_unsupported(c, "module slot publication ordinal");
                break;
            }
            for (uint32_t n = 0; n < count && good; ++n) {
                uint32_t slot = first + n;
                if (d->slots[slot].module != module || published[slot]) {
                    good = lower_unsupported(c, "module slot publication owner");
                    break;
                }
                published[slot] = 1;
                XrXirType payload = d->slots[slot].mutable ?
                    xr_xir_cell_element(c->source->types, d->slots[slot].type) : d->slots[slot].type;
                if (group && !xr_lir_internal_state_group_leaf(c->module, lower_type(c, payload)) &&
                    !lower_channel_slot_pair(c, first, count)) {
                    good = lower_unsupported(c, "module group requires scalar or channel pair slot payloads");
                    break;
                }
                uint32_t value = group ? function->operands[op->args[0] + n] : op->args[0];
                if (!d->slots[slot].mutable) {
                    /* An immutable script-local slot publishes its producer's owner directly. */
                    if (!c->script_locals || !c->script_locals[slot]) continue;
                    if (group || !lower_script_local_producer(c, function, value, i)) {
                        good = lower_unsupported(c, "module task or Iterator without its direct producer");
                        break;
                    }
                    c->script_locals[slot] = function->parameter_count + i + 1;
                    continue;
                }
                if (value < function->parameter_count ||
                    value - function->parameter_count >= function->instruction_count) {
                    good = lower_unsupported(c, "module Cell constructor identity");
                    break;
                }
                uint32_t at = value - function->parameter_count;
                const XrXirInstruction *constructor = &function->instructions[at];
                if (constructor->op != XR_XIR_CELL_NEW || constructor->type != d->slots[slot].type ||
                    constructors[at] != UINT32_MAX) {
                    good = lower_unsupported(c, "module Cell publication without its direct constructor");
                    break;
                }
                if (c->script_locals && c->script_locals[slot]) {
                    if (group || !lower_script_local_producer(c, function, constructor->args[0], at)) {
                        good = lower_unsupported(c, "module task or Iterator without its direct producer");
                        break;
                    }
                    c->script_locals[slot] = function->parameter_count + i + 1;
                }
                constructors[at] = slot;
            }
        }
    }
    for (uint32_t s = 0; s < d->slot_count && good; ++s)
        if ((c->state_slots[s] != UINT32_MAX || (c->script_locals && c->script_locals[s])) && !published[s])
            good = lower_unsupported(c, "module slot without publication");
    xr_free(published);
    return good && lower_script_local_uses(c) && (!c->state_layout.slot_count || lower_storage_closures(c));
}

static const XrXirInstruction *lower_directory_cleanup_call(const Lower *, uint32_t function);

/* Reuse the bounded function worklist without changing the retained root set.
 * The second visit bit belongs only to this structural local-call walk. */
static bool lower_local_pure(Lower *c, uint32_t selected) {
    c->function = selected < c->source->function_count ? selected : c->function;
    c->block = 0;
    c->instruction = UINT32_MAX;
    if (selected >= c->source->function_count || !c->active[selected])
        return lower_unsupported(c, "local function outside the retained program closure");
    c->queued = 1;
    c->queue[0] = selected;
    c->active[selected] |= 2;
    for (uint32_t at = 0; at < c->queued; ++at) {
        c->function = c->queue[at];
        const XrXirFunction *f = &c->source->functions[c->function];
        for (uint32_t b = 0; b < f->block_count; ++b) {
            c->block = b;
            for (uint32_t i = f->blocks[b].first; i < f->blocks[b].first + f->blocks[b].count;
                 ++i) {
                c->instruction = i;
                const XrXirInstruction *op = &f->instructions[i];
                if (op->op == XR_XIR_PRINT || op->op == XR_XIR_ASSERT_CONDITION || op->op == XR_XIR_CLOCK_NANOS ||
                    op->op == XR_XIR_INVOKE || op->op == XR_XIR_PANIC_ERROR || op->op == XR_XIR_THROW ||
                    op->op == XR_XIR_UTC_OFFSET_AT || !lower_known(op) ||
                    (op->op == XR_XIR_CLEANUP_REGISTER &&
                     lower_directory_cleanup_call(c, (uint32_t)op->immediate)))
                    return lower_unsupported(c, "effect in local function closure");
                if (op->op != XR_XIR_CALL)
                    continue;
                if (op->immediate < 0 || (uint64_t) op->immediate >= c->source->function_count ||
                    !(c->active[(uint32_t) op->immediate] & 1))
                    return lower_unsupported(c, "local call outside the retained program closure");
                uint32_t callee = (uint32_t) op->immediate;
                if (!(c->active[callee] & 2)) {
                    c->active[callee] |= 2;
                    c->queue[c->queued++] = callee;
                }
            }
        }
    }
    return true;
}
/* Compiler-only locals, including short-circuit results, obey the same SSA
 * state equations as nonescaping Cells but have no heap identity. */
static bool lower_state_new(XrXirOp op) {
    return op == XR_XIR_CELL_NEW || op == XR_XIR_CELL_NEW_TAKE ||
        op == XR_XIR_LOCAL_NEW || op == XR_XIR_LOCAL_UNINIT;
}
static bool lower_state_read(XrXirOp op) {
    return op == XR_XIR_CELL_READ || op == XR_XIR_CELL_TAKE || op == XR_XIR_LOCAL_READ;
}
static bool lower_state_write(XrXirOp op) {
    return op == XR_XIR_CELL_WRITE || op == XR_XIR_LOCAL_WRITE;
}
static bool lower_binding_storage(const LowerFunction *function, const XrXirInstruction *op) {
    if (!function->frame_bindings || (op->op != XR_XIR_CELL_NEW &&
        op->op != XR_XIR_CELL_READ && op->op != XR_XIR_CELL_WRITE)) return false;
    uint32_t value = op->op == XR_XIR_CELL_NEW ? function->source->parameter_count +
        (uint32_t)(op - function->source->instructions) : op->args[0];
    return value < function->value_count && function->frame_bindings[value];
}
static bool lower_managed_storage(const LowerFunction *lower, const XrXirInstruction *op) {
    if (lower_binding_storage(lower, op)) return false;
    const Lower *c = lower->owner;
    const XrXirFunction *f = lower->source;
    uint32_t id = op->op == XR_XIR_CELL_NEW ? f->parameter_count + (uint32_t)(op - f->instructions) : op->args[0];
    if (lower->promoted_arrays && id < lower->value_count && lower->promoted_arrays[id]) return false;
    XrXirType type;
    if (op->op == XR_XIR_CELL_NEW) type = op->type;
    else if (op->op == XR_XIR_CELL_READ || op->op == XR_XIR_CELL_WRITE || op->op == XR_XIR_CELL_STRING_APPEND)
        type = xr_xir_operand_type(f, op->args[0]);
    else return false;
    return xr_xir_type_is_cell(c->source->types, type) &&
        (lower_array_element(c, xr_xir_cell_element(c->source->types, type)) ||
         lower_map_type(c, xr_xir_cell_element(c->source->types, type)) ||
         lower_json_map_type(c, xr_xir_cell_element(c->source->types, type)) ||
         lower_local_map_type(c, xr_xir_cell_element(c->source->types, type)) ||
         lower_set_type(c, xr_xir_cell_element(c->source->types, type)) ||
         xr_xir_cell_element(c->source->types, type) == XR_XIR_STRING);
}
static const LowerCatchPlan *lower_catch_plan(const Lower *c, const XrXirFunction *f) {
    if (!c->catch_errors) return NULL;
    const LowerCatchPlan *plan = &c->catch_errors[f - c->source->functions];
    return plan->types ? plan : NULL;
}

static const XrXirInstruction *lower_term(Lower *c, const XrXirFunction *f, uint32_t b) {
    if (b >= f->block_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked block target");
        return NULL;
    }
    const XrXirBlock *block = &f->blocks[b];
    if (!block->count || block->first >= f->instruction_count ||
        block->count > f->instruction_count - block->first) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked block range");
        return NULL;
    }
    const LowerCatchPlan *plan = lower_catch_plan(c, f);
    if (plan && plan->branches[b].op == XR_XIR_JUMP) return &plan->branches[b];
    return &f->instructions[block->first + block->count - 1];
}
static bool lower_empty_error(XrXirType type) {
    return type==XR_XIR_NEVER || type==XR_XIR_UNIT;
}

static XrLirType lower_initializer_error(const Lower *c, uint32_t function) {
    uint32_t owner = c->initializer_owner[function];
    return owner != UINT32_MAX && c->initializer_errors ?
        c->initializer_errors[owner] : XR_LIR_TYPE_INVALID;
}

static bool lower_function_error(const Lower *c, uint32_t function) {
    return c->initializer_owner[function] != UINT32_MAX ? lower_initializer_error(c, function) != 0 :
        !lower_empty_error(c->source->functions[function].error_type);
}

static XrLirType lower_function_error_type(const Lower *c, uint32_t function) {
    return c->initializer_owner[function] != UINT32_MAX ? lower_initializer_error(c, function) :
        lower_type(c, c->source->functions[function].error_type);
}

static bool lower_exact_error_bound(const Lower *c, uint32_t function, XrXirType error) {
    if (c->initializer_owner[function] == UINT32_MAX)
        return error == c->source->functions[function].error_type;
    XrLirType bound = lower_initializer_error(c, function);
    return bound && lower_type(c, error) == bound;
}

/* A thrown or propagated error reaches its function's bound unchanged, or
 * through SUM_WIDEN into an error union bound that holds all of it. */
static bool lower_error_reaches(const Lower *c, XrXirType error, uint32_t function) {
    if (lower_empty_error(error)) return false;
    if (c->initializer_owner[function] != UINT32_MAX) {
        XrLirType bound = lower_initializer_error(c, function);
        XrLirType actual = lower_type(c, error);
        if (!bound || !actual) return false;
        if (actual == bound) return true;
        uint32_t variants = 1;
        if (xr_lir_error_union(c->module, actual)) {
            XrLirTypeView shape;
            if (xr_lir_type_view(c->module, actual, &shape) != XR_LIR_OK) return false;
            variants = shape.count;
        }
        for (uint32_t n = 0; n < variants; ++n) {
            uint32_t widened;
            if (!xr_lir_sum_widen_variant(c->module, actual, bound, n, &widened)) return false;
        }
        return true;
    }
    XrXirType bound = c->source->functions[function].error_type;
    if (lower_empty_error(bound)) return false;
    if (error == bound) return true;
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, bound);
    if (!node || node->kind != XR_XIR_TYPE_UNION) return false;
    const LowerCatchUnion *extra = lower_extra_catch_union(c, error);
    if (!extra) return xr_xir_error_bound_accepts(c->source->types, error, bound);
    for (uint32_t p = 0; p < extra->node.parameter_count; ++p)
        if (!xr_xir_error_bound_accepts(c->source->types, extra->node.parameters[p].type, bound)) return false;
    return true;
}

static bool lower_buffer_scoped_call(const Lower *, const XrXirInstruction *);
static const XrXirTypeNode *lower_invoke_callable(const Lower *, const XrXirFunction *,
    const XrXirInstruction *);

/* A closed assertion recipe has an impossible business-error edge when its
 * specialised action does not throw. It still executes the action. */
static bool lower_core_empty_invoke(const Lower *c, const XrXirFunction *f, const XrXirInstruction *call) {
    uint32_t builtin = call->op == XR_XIR_INVOKE_INDIRECT ?
        lower_core_builtin(c, (uint32_t)(f - c->source->functions)) : 0;
    if (builtin != XR_CORE_BUILTIN_ASSERT_THROWS && builtin != XR_CORE_BUILTIN_ASSERT_PANICS)
        return false;
    const XrXirTypeNode *signature = lower_invoke_callable(c, f, call);
    return signature && signature->element == XR_XIR_NEVER;
}

static const XrXirInstruction *lower_place_definition(const XrXirFunction *f, uint32_t value) {
    if (value < f->parameter_count || value - f->parameter_count >= f->instruction_count) return NULL;
    return &f->instructions[value - f->parameter_count];
}

static bool lower_product_has_tls(void) {
#ifdef XR_PRODUCT_NET_TLS
    return true;
#else
    return false;
#endif
}

/* Without the static provider, the canonical negative capability guard
 * always takes its first edge. Its condition remains ordinary Checked code. */
static bool lower_missing_tls_guard(const Lower *c, const XrXirFunction *f, const XrXirInstruction *term) {
    if (lower_product_has_tls() || term->op != XR_XIR_BRANCH) return false;
    const XrXirInstruction *condition = lower_place_definition(f, term->args[0]);
    if (!condition || condition->op != XR_XIR_EQUAL || condition->type != XR_XIR_BOOL) return false;
    const XrXirInstruction *call = lower_place_definition(f, condition->args[0]);
    const XrXirInstruction *zero = lower_place_definition(f, condition->args[1]);
    if (!zero || zero->op != XR_XIR_CONST_BOOL || zero->immediate || !call || call->op != XR_XIR_CALL ||
        call->type != XR_XIR_BOOL || call->args[1] ||
        call->immediate < 0 || (uint64_t)call->immediate >= c->source->function_count) return false;
    uint32_t target = (uint32_t)call->immediate;
    return c->source->declarations->functions[target].native_callable == XR_NATIVE_CALLABLE_NET_HAS_TLS &&
        xir_native_callable_verify(c->source, target) == XR_XIR_OK;
}

/* An await of a worker that may throw leaves on its business error too. */
static uint32_t lower_edge_count(const Lower *c, const XrXirFunction *f, const XrXirInstruction *term) {
    switch (lower_terminator_op(term->op)) {
        case XR_LIR_TASK_AWAIT:
            return term->op == XR_XIR_TASK_AWAIT &&
                lower_task_error(c, xr_xir_operand_type(f, term->args[0])) != XR_XIR_NEVER ? 2 : 1;
        /* A group whose members may throw reports the first business error
         * on its second edge, as an await of a throwing worker does. */
        case XR_LIR_SCOPE_JOIN:
            return lower_task_error(c, xr_xir_operand_type(f, term->args[0])) != XR_XIR_NEVER ? 2 : 1;
        case XR_LIR_TASK_WAIT_RESULT: case XR_LIR_BR: return 1;
        case XR_LIR_CONDBR: return lower_missing_tls_guard(c, f, term) ? 1 : 2;
        case XR_LIR_INVOKE_INDIRECT: return lower_core_empty_invoke(c,f,term) ? 1 : 2;
        case XR_LIR_INVOKE:
            return lower_empty_error(c->source->functions[term->immediate].error_type) ? 1 : 2;
        default: return 0;
    }
}
static XrLirArrayOperation lower_task_aggregate(const Lower *c, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CALL || op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count)
        return XR_LIR_ARRAY_OP_INVALID;
    uint32_t target = (uint32_t)op->immediate;
    uint32_t native = c->source->declarations->functions[target].native_callable;
    if ((native != XR_NATIVE_CALLABLE_TASK_FIRST_BEGIN && native != XR_NATIVE_CALLABLE_TASK_ALL_BEGIN) ||
        xir_native_callable_verify(c->source,target) != XR_XIR_OK) return XR_LIR_ARRAY_OP_INVALID;
    if (native == XR_NATIVE_CALLABLE_TASK_FIRST_BEGIN) return XR_LIR_ARRAY_OP_TASK_FIRST;
    return lower_type(c,op->type) == XR_LIR_TASK_ARRAY_I64 ? XR_LIR_ARRAY_OP_TASK_ALL_I64 : XR_LIR_ARRAY_OP_INVALID;
}
/* A source wrapper with a ref parameter cannot own the caller's parked Cell.
 * Bypass its frame only for this exact forwarding body in the standard module. */
static bool lower_net_read_into_wrapper(const XrXirModule *module, uint32_t index) {
    const XrXirFunctionIdentity *identity = &module->declarations->functions[index];
    const XrXirFunction *function = &module->functions[index];
    const XrXirSourceModule *owner = &module->declarations->modules[identity->module];
    static const char canonical[] = "stdlib-module-v1:module=3:net:path=10:net/net.xr";
    if (!identity->exported || identity->native_callable || identity->nominal_owner ||
        identity->capture_owner || identity->cleanup_owner ||
        owner->name_length != sizeof(canonical) - 1 || memcmp(owner->name, canonical, sizeof(canonical) - 1) ||
        function->name_length != 8 || memcmp(function->name, "readInto", 8) ||
        function->block_count != 1 || function->instruction_count != 2 ||
        function->parameter_count != 3 || function->result != XR_XIR_I64 ||
        function->error_type != XR_XIR_NEVER || function->blocks[0].panic || function->blocks[0].frontier)
        return false;
    const XrXirInstruction *call = &function->instructions[0];
    const XrXirInstruction *ret = &function->instructions[1];
    if (call->op != XR_XIR_CALL || call->immediate < 0 || (uint64_t)call->immediate >= module->function_count ||
        call->args[0] != 0 || call->args[1] != 3 || function->operand_count != 3 ||
        function->operands[0] != 0 || function->operands[1] != 1 || function->operands[2] != 2 ||
        ret->op != XR_XIR_RETURN || ret->args[0] != 3)
        return false;
    const uint32_t target = (uint32_t)call->immediate;
    const XrXirFunctionIdentity *callee = &module->declarations->functions[target];
    return callee->module == identity->module && callee->native_callable == XR_NATIVE_CALLABLE_NET_READ_INTO &&
        xir_native_callable_verify(module, target) == XR_XIR_OK;
}

/* A forwarding receive computes its deadline, borrows the caller's own Cell
 * for one datagram, then calls ordinary source code to construct its result.
 * Preserve all three checked calls and their order at the borrow site. */
typedef struct LowerUdpWrapper {
    uint32_t deadline;
    uint32_t result;
} LowerUdpWrapper;

static bool lower_udp_receive_wrapper(const Lower *c, uint32_t index, LowerUdpWrapper *out) {
    const XrXirModule *m = c->source;
    const XrXirFunction *f = &m->functions[index];
    const XrXirFunctionIdentity *id = &m->declarations->functions[index];
    const XrXirSourceModule *owner = &m->declarations->modules[id->module];
    static const char canonical[] = "stdlib-module-v1:module=3:net:path=10:net/net.xr";
    if (!id->exported || id->native_callable || id->nominal_owner || id->capture_owner || id->cleanup_owner ||
        owner->name_length != sizeof(canonical) - 1 || memcmp(owner->name, canonical, sizeof(canonical) - 1) ||
        f->name_length != 8 || memcmp(f->name, "recvFrom", 8) || f->parameter_count != 3 ||
        f->error_type != XR_XIR_NEVER || f->block_count != 1 || f->instruction_count != 4 ||
        f->blocks[0].panic || f->blocks[0].frontier || f->operand_count != 6)
        return false;
    const XrXirInstruction *op = f->instructions;
    static const uint32_t args[] = {2, 0, 1, 3, 0, 4};
    if (memcmp(f->operands, args, sizeof(args)) ||
        op[0].args[0] != 0 || op[0].args[1] != 1 ||
        op[1].args[0] != 1 || op[1].args[1] != 3 ||
        op[2].args[0] != 4 || op[2].args[1] != 2 ||
        op[3].op != XR_XIR_RETURN || op[3].args[0] != 5)
        return false;
    for (uint32_t i = 0; i < 3; ++i) {
        if (op[i].op != XR_XIR_CALL || op[i].immediate < 0 || (uint64_t)op[i].immediate >= m->function_count)
            return false;
        const uint32_t callee = (uint32_t)op[i].immediate;
        const XrXirFunctionIdentity *target = &m->declarations->functions[callee];
        if (target->module != id->module || (i != 1 &&
                (target->native_callable || target->nominal_owner || target->capture_owner || target->cleanup_owner ||
                 m->functions[callee].error_type != XR_XIR_NEVER)))
            return false;
    }
    const uint32_t leaf = (uint32_t)op[1].immediate;
    if (m->declarations->functions[leaf].native_callable != XR_NATIVE_CALLABLE_NET_UDP_RECEIVE ||
        xir_native_callable_verify(m, leaf) != XR_XIR_OK) return false;
    *out = (LowerUdpWrapper){(uint32_t)op[0].immediate, (uint32_t)op[2].immediate};
    return true;
}

static uint32_t lower_net_wait_target(const Lower *c, uint32_t function) {
    uint32_t id = c->source->declarations->functions[function].native_callable;
    LowerUdpWrapper wrapper;
    if (!id && lower_udp_receive_wrapper(c, function, &wrapper)) return XR_NATIVE_CALLABLE_NET_UDP_RECEIVE;
    if (!id && lower_net_read_into_wrapper(c->source, function)) return XR_NATIVE_CALLABLE_NET_READ_INTO;
    return (id == XR_NATIVE_CALLABLE_NET_ACCEPT || id == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE ||
            id == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT ||
            xir_net_owned_read(id) || xir_net_write(id) || xir_net_udp_send(id) || xir_net_read_into(id)) &&
        xir_native_callable_verify(c->source, function) == XR_XIR_OK ? id : 0;
}

static uint32_t lower_net_wait_call(const Lower *c, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CALL || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return 0;
    return lower_net_wait_target(c, (uint32_t)op->immediate);
}

static uint32_t lower_once_target(const Lower *c, uint32_t function) {
    const uint32_t id = c->source->declarations->functions[function].native_callable;
    return xir_sys_once_id(id) && xir_native_callable_verify(c->source, function) == XR_XIR_OK ? id : 0;
}

static uint32_t lower_once_call(const Lower *c, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CALL || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return 0;
    return lower_once_target(c, (uint32_t)op->immediate);
}

static bool lower_mark(Lower *c, uint32_t function) {
    if (function >= c->source->function_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked callee");
        return false;
    }
    if (lower_net_wait_target(c, function))
        return lower_unsupported(c, "Net wait requires a direct call");
    if (lower_once_target(c, function))
        return lower_unsupported(c, "Sys Once primitives require direct calls");
    if (!c->active[function]) {
        XR_DCHECK(c->queued < c->source->function_count, "each function is queued once");
        c->active[function] = 1;
        c->queue[c->queued++] = function;
    }
    return true;
}

static bool lower_atomic_fetch_rmw(const XrXirInstruction *op) {
    return op->op == XR_XIR_ATOMIC_FETCH_ADD || op->op == XR_XIR_ATOMIC_FETCH_SUB;
}

/* Certain instructions can consume the producer in place. A unique
 * same-block use is recorded only for the matching consuming operation. */
static void lower_local_use(const XrXirFunction *f, const XrXirInstruction *user,
    uint32_t ordinal, uint32_t value, bool local, uint8_t *uses) {
    if (value < f->parameter_count || value - f->parameter_count >= f->instruction_count) return;
    uint32_t index = value - f->parameter_count;
    XrXirOp producer = f->instructions[index].op;
    bool direct;
    if (producer == XR_XIR_CLASS_GET) direct = (lower_atomic_fetch_rmw(user) || user->op == XR_XIR_PROTECTED_SLOT_READ ||
        user->op == XR_XIR_PROTECTED_SLOT_REF) && !ordinal;
    else return;
    uses[index] = direct && local && !uses[index] ? 1 : 2;
}
static uint8_t *lower_local_uses(Lower *c, const XrXirFunction *f) {
    uint8_t *uses = lower_alloc(c, f->instruction_count, 1);
    if (!uses) return NULL;
    static const uint8_t arity[] = {0,
#define XR_XIR_OP(name, stages, rule, operands, edges, terminal) operands,
#include "../xir/xxir_ops.def"
#undef XR_XIR_OP
    };
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            if (!lower_known(op)) continue;
            /* Owner-slot tables describe retired loans. */
            if (!xr_xir_op_uses_owner_slots(op->op) && xr_xir_op_uses_operand_table(op->op)) {
                if (op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0]) {
                    lower_unsupported(c, "local operand range");
                    xr_free(uses);
                    return NULL;
                }
                uint32_t first = op->op == XR_XIR_PHI ? 1u : 0u;
                uint32_t step = op->op == XR_XIR_PHI ? 2u : 1u;
                for (uint32_t a = first; a < op->args[1]; a += step) {
                    uint32_t value = f->operands[op->args[0] + a];
                    bool local = value >= f->parameter_count && value - f->parameter_count >= block->first &&
                        value - f->parameter_count < i;
                    lower_local_use(f, op, a, value, local, uses);
                }
            } else {
                uint32_t count = op->op == XR_XIR_RETURN ? f->result != XR_XIR_UNIT : arity[op->op];
                for (uint32_t a = 0; a < count; ++a) {
                    bool local = (op->op == XR_XIR_PROTECTED_SLOT_READ || op->op == XR_XIR_PROTECTED_SLOT_REF) && i > block->first &&
                        op->args[a] == f->parameter_count + i - 1;
                    lower_local_use(f, op, a, op->args[a], local, uses);
                }
            }
        }
    }
    return uses;
}
static bool lower_literal_valid(Lower *c, const XrXirFunction *f, uint32_t index) {
    const XrXirInstruction *literal = &f->instructions[index];
    const XrXirDeclarations *d = c->source->declarations;
    if (literal->type != XR_XIR_STRING || literal->immediate < 0 ||
        (uint64_t)literal->immediate >= d->literal_count || !d->literals ||
        (d->literals[literal->immediate].length && !d->literals[literal->immediate].bytes))
        return lower_unsupported(c, "invalid literal identity");
    return true;
}

static bool lower_net_task_argument(Lower *c, XrXirType type, XrLirType formal) {
    uint32_t storage = xr_lir_net_argument_storage(c->module, formal);
    return storage && xir_net_wrapper(c->source->types, type,
        storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE, true);
}

static bool lower_net_task_placement(XrXirOp op) {
    return op == XR_XIR_GO || op == XR_XIR_GO_MAIN || op == XR_XIR_SCOPED_GO || op == XR_XIR_SCOPED_GO_MAIN;
}

/* The packet retains the exact socket owner taken from this formal's source Cell. */
static bool lower_net_launch_move(Lower *c, const XrXirInstruction *op, uint32_t parameter,
    const XrXirInstruction *take) {
    if ((op->op != XR_XIR_GO && op->op != XR_XIR_GO_MAIN) || !take || take->op != XR_XIR_CELL_TAKE ||
        op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count) return false;
    const XrXirFunction *worker = &c->source->functions[(uint32_t)op->immediate];
    return parameter < worker->parameter_count && worker->parameters[parameter] == take->type &&
        xr_xir_declared_parameter_mode(c->source->types, take->type, worker->consume_parameters,
            worker->consume_parameter_count, parameter) == XR_PARAM_MOVE &&
        lower_net_task_argument(c, take->type, lower_type(c, take->type));
}

/* Preserve the Checked root value and declaration ordinal through the
 * mutation point. No interior address or Array snapshot is a place. */
static const XrXirInstruction *lower_class_place_root(const XrXirFunction *f, uint32_t value,
    const XrXirInstruction **intermediate) {
    if (intermediate) *intermediate = NULL;
    const XrXirInstruction *field = lower_place_definition(f, value);
    if (!field || field->op != XR_XIR_FIELD_PLACE) return NULL;
    const XrXirInstruction *parent = lower_place_definition(f, field->args[0]);
    if (parent && parent->op == XR_XIR_FIELD_PLACE) {
        const XrXirInstruction *root = lower_place_definition(f, parent->args[0]);
        if (!root || root->op != XR_XIR_OBJECT_PLACE) return NULL;
        if (intermediate) *intermediate = parent;
        return root;
    }
    return parent && parent->op == XR_XIR_OBJECT_PLACE ? parent : NULL;
}

static bool lower_class_reference_place(Lower *c, XrXirType owner, const XrXirInstruction *field) {
    XrLirType type = lower_type(c, owner), payload;
    XrLirType child = lower_type(c, field->type);
    const XrLirRecordField *fields;
    uint32_t count;
    if (!xr_lir_class_reference_field_type(c->module, type) ||
        !xr_lir_class_reference_field_type(c->module, child) ||
        !xr_lir_class_payload(c->module, type, &payload) ||
        xr_lir_aggregate_fields(c->module, payload, &fields, &count) != XR_LIR_OK ||
        (uint64_t)field->immediate >= count) return false;
    const XrLirRecordField *declared = &fields[field->immediate];
    return declared->type == child && (declared->flags & XR_LIR_RECORD_MUTABLE);
}

static bool lower_record_place(const Lower *, const XrXirFunction *, const XrXirInstruction *);
static const XrXirInstruction *lower_record_field_place(const Lower *, const XrXirFunction *,
    const XrXirInstruction *);

static bool lower_class_reference_clear(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CLASS_SET) return false;
    const XrXirInstruction *rhs = lower_place_definition(f, op->args[1]);
    return rhs && rhs->op == XR_XIR_NULLABLE_NONE && xr_lir_class_reference_clear_field(c->module,
        lower_type(c, xr_xir_operand_type(f, op->args[0])), (uint64_t)op->immediate);
}

static bool lower_writable_class_field(Lower *c, XrXirType type, uint64_t index, bool whole) {
    XrLirType payload;
    const XrLirRecordField *fields;
    uint32_t count;
    if (!xr_lir_class_payload(c->module, lower_type(c, type), &payload) ||
        xr_lir_aggregate_fields(c->module, payload, &fields, &count) != XR_LIR_OK || index >= count)
        return false;
    const XrLirRecordField *field = &fields[index];
    return (field->flags & XR_LIR_RECORD_MUTABLE) &&
        ((whole && (xr_lir_class_scalar_field_supported(c->module, field->type) ||
            xr_lir_class_string_field_supported(c->module, field->type))) ||
            xr_lir_writable_class_map(c->module, field->type) ||
            (field->type == XR_LIR_ARRAY && (xr_lir_writable_class_array_element_supported(field->array_element) ||
                (whole ? xr_lir_class_replaceable_inline_element(c->module, field->array_element) :
                    xr_lir_class_inline_array_element(c->module, field->array_element)))));
}

/* A field ref is an owner and an ordinal until the synchronous call starts.
 * No raw address becomes an SSA value or a local binding. */
static const XrXirInstruction *lower_class_i64_projection(Lower *c, const XrXirFunction *f,
    const XrXirInstruction *project, const XrXirInstruction **field_out) {
    if (!project || project->op != XR_XIR_CELL_PROJECT ||
        !xr_xir_type_is_cell(c->source->types, project->type) ||
        xr_xir_cell_element(c->source->types, project->type) != XR_XIR_I64) return NULL;
    const XrXirInstruction *field = lower_place_definition(f, project->args[0]);
    const XrXirInstruction *intermediate = NULL;
    const XrXirInstruction *root = lower_class_place_root(f, project->args[0], &intermediate);
    if (!root || intermediate || field->type != XR_XIR_I64 ||
        !lower_writable_class_field(c, root->type, (uint64_t)field->immediate, true)) return NULL;
    if (field_out) *field_out = field;
    return root;
}

static bool lower_narrow_scalar(XrXirType type) {
    return type == XR_XIR_I8 || type == XR_XIR_I16 || type == XR_XIR_I32 ||
        type == XR_XIR_U16 || type == XR_XIR_U32 || type == XR_XIR_F32;
}
#include "xlir_lower_string_length.inc.c"

/* Checked XIR places the cleanup of temporary loans after the receiving
 * marker on each selected edge. No user operation belongs to this prefix. */
static const XrXirInstruction *lower_invoke_landing_exit(const XrXirFunction *f,
    const XrXirBlock *landing) {
    if (landing->count < 2) return NULL;
    const XrXirInstruction *first = &f->instructions[landing->first];
    const XrXirInstruction *exit = first + landing->count - 1;
    for (const XrXirInstruction *cleanup = first + 1; cleanup < exit; ++cleanup)
        if (cleanup->op != XR_XIR_VIEW_CLEANUP) return NULL;
    return exit;
}

/* The checked Core recipe consumes the call's business error by returning
 * from its dedicated error landing. No ordinary return gains this role. */
static bool lower_invoke_consumes_error(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *call, const XrXirBlock *failure, const XrXirInstruction *exit) {
    return call->op == XR_XIR_INVOKE_INDIRECT && exit->op == XR_XIR_RETURN &&
        failure->count == 2 && lower_core_builtin(c, (uint32_t)(f - c->source->functions)) ==
            XR_CORE_BUILTIN_ASSERT_THROWS;
}

#include "xlir_lower_optional_error.inc.c"

static void lower_scope_note_reference(const XrXirFunction *body, uint8_t *uses, uint32_t value) {
    if (value >= body->parameter_count && value - body->parameter_count < body->instruction_count)
        uses[value - body->parameter_count] = 2;
}

/* Direct scope submission receives the worker declaration and its arguments.
 * Elide only an unobserved, nonallocating reference. Count indirect callees and
 * lexical uses too, since neither is an ordinary instruction operand. */
static bool lower_scope_reference_uses(Lower *c, const XrXirFunction *body, uint8_t **cache) {
    if (*cache) return true;
    uint8_t *uses = *cache = lower_alloc(c, body->instruction_count, 1);
    if (!uses) return false;
    lower_count_operand_uses(c, body, uses);
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT)
            lower_scope_note_reference(body, uses, (uint32_t)op->immediate);
    }
    XirLexicalFunction lexical = {0};
    XrXirStatus status = xr_xir_compile_lexical_function(c->request->closed, c->function, &lexical);
    if (status != XR_XIR_OK && status != XR_XIR_UNRESOLVED)
        return lower_unsupported(c, "scope worker binding provenance");
    for (uint32_t i = 0; i < lexical.binding_count; ++i)
        lower_scope_note_reference(body, uses, lexical.bindings[i].value);
    for (uint32_t i = 0; i < lexical.event_count; ++i)
        lower_scope_note_reference(body, uses, lexical.events[i].value);
    return true;
}

static bool lower_unused_scope_reference(Lower *c, const XrXirFunction *body, uint32_t instruction,
    const uint8_t *uses) {
    XirClosureStorage storage;
    return !uses[instruction] && xr_xir_compile_closure_placement(c->request->closed, c->function,
        body->parameter_count + instruction, &storage) == XR_XIR_OK && storage == XIR_CLOSURE_FRAME;
}

#include "xlir_lower_catch.inc.c"
static XrNativeHostShape lower_host_abi(const Lower *, uint32_t, uint32_t fields[2]);
static XrLirPredicate lower_predicate(const XrXirInstruction *op);
#define LOWER_FAIL_NO_OUTER UINT32_MAX
static bool lower_fail_shapes(LowerFunction *, XrLirBlock, const XrLirValue *, uint32_t, uint32_t);
static bool lower_assert_lands(LowerFunction *, uint32_t);
static bool lower_fail_landing_from(LowerFunction *, uint32_t, XrLirBlock, const XrLirType *, const XrLirValue *,
    uint32_t, uint32_t, uint32_t, bool);
#include "xlir_cleanup_lower.inc.c"
#include "xlir_lower_recovery.inc.c"
#include "xlir_lower_fail.inc.c"
#include "xlir_sleep_lower.inc.c"
static bool lower_scope_checked(const LowerFunction *, uint32_t frontier);

static const XrLirScopePlan *lower_scope_observation_plan(LowerFunction *f, uint32_t frontier) {
    if (f->observation_frontier != frontier) {
        f->observation_frontier = frontier;
        f->observation_plan = (XrLirScopePlan){0};
        uint32_t body = f->source->instructions[frontier - 1].targets[0];
        (void)xr_lir_scope_plan(f->owner->source,f->source,body,lower_cleanup_process_wait_site,
            f->owner,lower_task_recovered(f),&f->observation_plan);
    }
    return &f->observation_plan;
}

static uint32_t lower_scope_observation(LowerFunction *f, uint32_t frontier, uint32_t instruction) {
    const XrLirScopePlan *scope = lower_scope_observation_plan(f,frontier);
    for (uint32_t slot = 0; slot < scope->observed_count; ++slot)
        if (instruction == scope->watched_spawn[slot] || instruction == scope->observed_await[slot]) return slot + 1;
    return 0;
}

static bool lower_scope_observer_binding(LowerFunction *f, uint32_t frontier, uint32_t i) {
    const XrXirInstruction *op = &f->source->instructions[i];
    if ((op->op != XR_XIR_CELL_NEW && op->op != XR_XIR_CELL_READ) || !frontier ||
        f->source->instructions[frontier].op != XR_XIR_SCOPE_BEGIN) return false;
    const XrLirScopePlan *scope = lower_scope_observation_plan(f,frontier);
    for (uint32_t slot = 0; slot < scope->observed_count; ++slot)
        if (scope->observer_cell[slot] && (scope->observer_cell[slot] == i || scope->observer_read[slot] == i))
            return true;
    return false;
}
static LowerGuardOwners lower_scope_guard_owners(LowerFunction *f, uint32_t frontier) {
    const XrLirScopePlan *scope = lower_scope_observation_plan(f,frontier);
    bool capture = scope->observed_count &&
        lower_task_type(f->owner,f->source->instructions[scope->watched_spawn[0]].type) == XR_LIR_TASK_CAPTURE;
    bool exec = scope->process_wait || (capture && lower_scope_pipe_chain(f->owner,f->source,frontier));
    bool scalar = scope->observed_count && lower_task_type(f->owner,f->source->instructions[scope->watched_spawn[0]].type) == XR_LIR_TASK_I64;
    return (LowerGuardOwners){.capture_carriers=capture,.process_class=exec,.net_handles=scalar};
}

/* Managed operands admitted to checked calls borrow their caller owner,
 * which the selected edges move or retire. */
static bool lower_invoke_owner_parameter(const Lower *c, XrXirType type) {
    XrLirType carrier = lower_type(c, type);
    if (xr_lir_invoke_string_array_enum(c->module, carrier))
        return xr_xir_type_is_enum(c->source->types, type);
    if ((xr_lir_invoke_scalar_union(c->module, carrier) || xr_lir_invoke_collection_union(c->module, carrier) ||
            xr_lir_invoke_record_union(c->module, carrier)) &&
        !xir_json_encoding_union(c->source->types, type)) return false;
    return type == XR_XIR_STRING || xr_lir_invoke_edge_owner_type(c->module, carrier);
}

static const XrXirTypeNode *lower_invoke_callable(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *call) {
    if (call->op != XR_XIR_INVOKE_INDIRECT || call->immediate < 0 ||
        (uint64_t)call->immediate >= (uint64_t)f->parameter_count + f->instruction_count) return NULL;
    return xr_xir_callable_signature(c->source->types, xr_xir_operand_type(f, (uint32_t)call->immediate));
}

static bool lower_invoke_borrows_formal(const Lower *c, const XrXirFunction *caller,
    uint32_t argument, XrXirType type) {
    return argument < caller->parameter_count && lower_invoke_owner_parameter(c, type);
}

static bool lower_invoke_local_owner(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *call) {
    /* Recoverable terminators share landing blocks but only calls carry an
     * argument slice in the function operand table. */
    if (call->op != XR_XIR_INVOKE && call->op != XR_XIR_INVOKE_INDIRECT) return false;
    const LowerClassCall *method = lower_invoke_method(c, f, call);
    uint32_t count = call->args[1] + (method != NULL);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t argument = lower_invoke_argument(f, call, method, a);
        if (argument >= f->parameter_count &&
            lower_invoke_owner_parameter(c, xr_xir_operand_type(f, argument))) return true;
    }
    return false;
}

static bool lower_invoke_value_enum(const Lower *c, XrXirType type, bool allow_payload) {
    if (!xr_xir_type_is_enum(c->source->types, type)) return false;
    XrLirType carrier = lower_type(c, type);
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    if (!xr_lir_sum_variants(c->module, carrier, &fields, &field_count, &variants, &variant_count) ||
        !variant_count) return false;
    if (!field_count) return true;
    /* Direct calls use the ordinary fixed inline value copy. */
    XrLirTypeLayout layout;
    return allow_payload && xr_lir_type_layout(c->module, carrier, &layout) == XR_LIR_OK &&
        layout.size && !layout.managed;
}

static bool lower_invoke_ordinary_result(const Lower *c, XrXirType type, XrLirType result) {
    if ((type == XR_XIR_RUNE && result == XR_LIR_RUNE) || lower_invoke_value_enum(c, type, true)) return true;
    if (xr_xir_type_is_enum(c->source->types, type) &&
        xr_lir_invoke_string_array_enum(c->module, result)) return true;
    XrLirTypeView shape;
    return xr_lir_type_view(c->module, result, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE && xr_lir_class_payload(c->module, shape.element, NULL) &&
        xr_lir_invoke_edge_owner_type(c->module, result);
}

static bool lower_invoke_scoped_callback(const XrLirCallableType *callback) {
    if ((callback->flags & ~XR_LIR_CALLABLE_SENDABLE) != XR_LIR_CALLABLE_NO_SUSPEND || callback->result_element ||
        (callback->result != XR_LIR_STRING && lir_pod_scalar(callback->result) >= XR_POD_SCALAR_COUNT)) return false;
    for (uint32_t p = 0; p < callback->parameter_count; ++p) {
        XrLirCallableParameter parameter = callback->parameters[p];
        if (parameter.mode != XR_PARAM_READ || parameter.escaping || parameter.array_element ||
            lir_pod_scalar(parameter.type) >= XR_POD_SCALAR_COUNT) return false;
    }
    return true;
}

/* Closed XIR verifies each marker's unique predecessor and recoverable error. */
static bool lower_invoke_contract(Lower *c, const XrXirFunction *f, const XrXirInstruction *call) {
    const LowerClassCall *method = lower_invoke_method(c, f, call);
    bool indirect = call->op == XR_XIR_INVOKE_INDIRECT && !method;
    const XrXirTypeNode *signature = indirect ? lower_invoke_callable(c, f, call) : NULL;
    uint32_t target = method ? method->callee - 1 : (uint32_t)call->immediate;
    if (call->targets[0] == call->targets[1] ||
        (indirect ? !signature : target >= c->source->function_count ||
            (!method && (call->immediate < 0 || (uint64_t)call->immediate > UINT32_MAX))))
        return false;
    const XrXirFunction *callee = indirect ? NULL : &c->source->functions[target];
    XrXirType error = indirect ? signature->element : callee->error_type;
    XrLirType result = lower_type(c,call->type);
    if (xr_lir_recursive_array_sum_type(c->module, result)) {
        XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
        if (indirect || xr_xir_compile_specialization_suspend(c->request->closed, target, &suspend) != XR_XIR_OK ||
            suspend != XR_XIR_EFFECT_NONE) return false;
    }
    /* An empty error bound uses the ordinary CALL result path. This includes
     * declaration defaults and function calls evaluated inside the arguments. */
    bool empty_error = lower_empty_error(error);
    bool ordinary_result = !indirect && empty_error && lower_invoke_ordinary_result(c, call->type, result);
    bool typed_result = xr_lir_internal_invoke_result_type(c->module, result) &&
        (!empty_error || !xr_lir_invoke_owned_sum_type(c->module, result));
    if ((!indirect && !callee->block_count && !xir_strict_utf8_callable(c->source, target)) ||
        (!ordinary_result && !typed_result) ||
        call->type != (indirect ? signature->result : callee->result) ||
        (uint64_t)call->args[1] + (method != NULL) !=
            (indirect ? signature->parameter_count : callee->parameter_count) ||
        call->args[0] > f->operand_count || call->args[1] > f->operand_count - call->args[0])
        return false;
    bool string_reference = false;
    uint32_t count = indirect ? signature->parameter_count : callee->parameter_count;
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t argument = lower_invoke_argument(f, call, method, a);
        XrXirType type = indirect ? signature->parameters[a].type : callee->parameters[a];
        if (indirect && (signature->parameters[a].mode != XR_PARAM_READ ||
            xr_xir_operand_type(f, argument) != type)) return false;
        XrLirType carrier = lower_type(c, type);
        if (carrier == XR_LIR_STRING_CELL) {
            const XrXirInstruction *cell = lower_place_definition(f, argument);
            XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
            if (indirect || method || string_reference || lower_empty_error(error) || call->type != XR_XIR_UNIT ||
                !cell || cell->op != XR_XIR_CELL_NEW || cell->type != type ||
                lower_module_cell(c, (uint32_t)(f - c->source->functions), argument) != UINT32_MAX ||
                xr_xir_compile_specialization_suspend(c->request->closed, (uint32_t)call->immediate,
                    &suspend) != XR_XIR_OK || suspend != XR_XIR_EFFECT_NONE) return false;
            string_reference = true;
            continue;
        }
        if (lir_pod_scalar(carrier) < XR_POD_SCALAR_COUNT) continue;
        /* Rune already has exact scalar call transport on both backends.
         * It is distinct from every scalar in the module POD catalog. */
        if (!indirect && type == XR_XIR_RUNE &&
            xr_xir_operand_type(f, argument) == type) continue;
        if (!indirect && xr_lir_invoke_scalar_union(c->module, carrier) && !xr_lir_boxed_type(c->module, carrier) &&
            xir_json_encoding_union(c->source->types, type) &&
            xr_xir_operand_type(f, argument) == type &&
            xr_xir_declared_parameter_mode(c->source->types, type, callee->consume_parameters,
                callee->consume_parameter_count, a) == XR_PARAM_READ) continue;
        if (!indirect && !lower_empty_error(error) && lower_invoke_array_ref(c, type)) {
            if (xr_xir_operand_type(f, argument) != type) return false;
            continue;
        }
        if (lower_invoke_owner_parameter(c, type)) {
            if ((indirect || lower_empty_error(error)) && xr_lir_invoke_string_array_enum(c->module, carrier))
                return false;
            const XrXirTypes *types = c->source->types;
            if (xr_xir_operand_type(f, argument) != type ||
                (!indirect && xr_xir_declared_parameter_mode(types,type,callee->consume_parameters,
                    callee->consume_parameter_count,a) != XR_PARAM_READ)) return false;
            if (argument < f->parameter_count && xr_xir_declared_parameter_mode(types,type,
                f->consume_parameters,f->consume_parameter_count,argument) != XR_PARAM_READ) return false;
            continue;
        }
        if (lower_invoke_value_enum(c, type, !indirect && !lower_empty_error(error))) {
            if (xr_xir_operand_type(f, argument) != type ||
                (!indirect && xr_xir_declared_parameter_mode(c->source->types, type, callee->consume_parameters,
                    callee->consume_parameter_count, a) != XR_PARAM_READ)) return false;
            continue;
        }
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types,type);
        if (!indirect && node && node->kind == XR_XIR_TYPE_CALLABLE) {
            XrLirCallableType callback;
            XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
            /* This call may be checked before the target's formals are received. */
            if (node->element == XR_XIR_NEVER && (node->flags & XR_XIR_CALLABLE_NO_SUSPEND) &&
                !lower_receive_type(c, type)) return false;
            XrLirType formal = lower_type(c, type);
            if (xr_lir_callable_type_view(c->module, formal, &callback) == XR_LIR_OK &&
                (callback.throws ? xr_lir_internal_throwing_callable_abi(c->module, &callback) :
                    lower_invoke_scoped_callback(&callback) &&
                    xr_xir_compile_specialization_suspend(c->request->closed, target, &suspend) == XR_XIR_OK &&
                    suspend == XR_XIR_EFFECT_NONE) &&
                xr_lir_callable_accepts(c->module, formal,
                    lower_type(c, xr_xir_operand_type(f, argument))) &&
                xr_xir_declared_parameter_mode(c->source->types, type, callee->consume_parameters,
                    callee->consume_parameter_count, a) == XR_PARAM_READ &&
                !xr_xir_function_parameter_escaping(callee, a)) continue;
        }
        if (!node || !xr_lir_unsigned_window_element(lower_type(c, node->element))) return false;
        if (node->kind == XR_XIR_TYPE_SLICE) continue;
        if (indirect && node->kind == XR_XIR_TYPE_MUT_SLICE && node->element == XR_XIR_U8) {
            const XrXirInstruction *begin = lower_place_definition(f, argument);
            if (begin && lower_buffer_scoped_call(c, begin)) continue;
        }
        if (indirect || node->kind != XR_XIR_TYPE_MUT_SLICE ||
            xr_xir_operand_type(f, f->operands[call->args[0] + a]) != type ||
            xr_xir_declared_parameter_mode(c->source->types, type, callee->consume_parameters,
                callee->consume_parameter_count, a) != XR_PARAM_READ ||
            xr_xir_function_parameter_escaping(callee, a)) return false;
    }
    if (!lower_term(c,f,call->targets[0]) || !lower_term(c,f,call->targets[1])) return false;
    const XrXirBlock *normal = &f->blocks[call->targets[0]], *failure = &f->blocks[call->targets[1]];
    if (indirect && (normal->frontier || failure->frontier || normal->panic ||
        (!lower_core_empty_invoke(c, f, call) &&
            !(call->type == XR_XIR_UNIT ? lower_is_plain_error_enum(c, error) :
                xr_lir_fieldless_error(c->module, lower_type(c, error), NULL))))) return false;
    /* Where a panic handler can be active the call lands its other
     * failures through its error dispatch. */
    bool recovered = lower_source_recovered(c, (uint32_t)(f - c->source->functions));
    /* A direct recovered call borrows its local arguments through
     * dispatch. Both receivers retire them before the enclosing defer
     * runs. The frontier and error type are checked below. */
    if (lower_invoke_local_owner(c, f, call) &&
        (empty_error || ((normal->frontier || failure->frontier) && (!recovered || indirect)) ||
            (normal->panic && !recovered))) return false;
    uint32_t origin = (uint32_t)(call - f->instructions);
    const XrXirInstruction *first = &f->instructions[normal->first];
    if (call->type != XR_XIR_UNIT &&
        (first->immediate != origin || !((first->op == XR_XIR_INVOKE_RESULT && first->type == call->type) ||
            (first->op == XR_XIR_INVOKE_DISCARD && first->type == XR_XIR_UNIT)))) return false;
    const XrXirInstruction *marker = &f->instructions[failure->first];
    const XrXirInstruction *exit=lower_invoke_landing_exit(f,failure);
    if (!exit || (failure->panic && !recovered) || marker->op!=XR_XIR_INVOKE_ERROR ||
        marker->type!=XR_XIR_ERROR || marker->immediate!=origin) return false;
    bool original_error = exit->args[0] == f->parameter_count + failure->first;
    bool asserted = exit->op == XR_XIR_PANIC_ERROR && original_error;
    bool propagated = exit->op == XR_XIR_THROW && original_error &&
        lower_error_reaches(c, error, (uint32_t)(f - c->source->functions));
    if (failure->frontier || normal->frontier) {
        /* The failure reaches a proved catch: outside the active scope after its
         * cleanups run, or, when the error owns nothing, by an ordinary jump to
         * a catch inside the same scope. */
        bool caught = lower_invoke_failure_predecessor(c,f,call->targets[1]) != 0 &&
            ((exit->op==XR_XIR_CLEANUP_ERROR && original_error) ||
             (exit->op==XR_XIR_JUMP && lower_is_scalar_error_enum(c,callee->error_type)));
        bool dispatched = recovered && lower_source_recovered(c, target);
        return failure->frontier == normal->frontier && (!normal->panic || recovered) &&
            (propagated || asserted || caught) &&
            (call->type == XR_XIR_UNIT || lower_cleanup_scalar(call->type) ||
                (call->type == XR_XIR_STRING && dispatched)) &&
            /* A default argument specialized to an empty error set
             * reaches the handler only through the call's status edge. */
            (lower_is_plain_error_enum(c, callee->error_type) || (empty_error && asserted && dispatched)) &&
            /* The verifier requires the dispatched failure edge when
             * either the immediate call or its resumed step may fail. */
            (dispatched || lower_cleanup_direct_leaf(c, target));
    }
    if (exit->op==XR_XIR_JUMP)
        return lower_invoke_failure_predecessor(c,f,call->targets[1]) != 0;
    /* An assertion's impossible error edge is never lowered. */
    return propagated || asserted || (indirect && lower_invoke_consumes_error(c, f, call, failure, exit)) ||
        lower_core_empty_invoke(c, f, call);
}

/* The exact business error a checked call, an await of a worker that may
 * throw, or a timeout delivers on its failure edge. Unit means none. */
static XrXirType lower_origin_error(const Lower *c, const XrXirFunction *f, const XrXirInstruction *origin) {
    if (origin->op == XR_XIR_INVOKE_INDIRECT) {
        const XrXirTypeNode *signature = lower_invoke_callable(c, f, origin);
        return signature ? signature->element : XR_XIR_UNIT;
    }
    if (origin->op == XR_XIR_TASK_TIMEOUT) return origin->type;
    if (origin->op == XR_XIR_TASK_AWAIT || origin->op == XR_XIR_SCOPE_JOIN) {
        XrXirType error = lower_task_error(c, xr_xir_operand_type(f, origin->args[0]));
        return error == XR_XIR_NEVER ? XR_XIR_UNIT : error;
    }
    if (origin->op != XR_XIR_INVOKE || origin->immediate < 0 ||
        (uint64_t)origin->immediate >= c->source->function_count) return XR_XIR_UNIT;
    return c->source->functions[origin->immediate].error_type;
}
static bool lower_timeout_typed(const Lower *c, const XrXirFunction *f, const XrXirInstruction *term) {
    return lower_task_error(c, xr_xir_operand_type(f, term->args[0])) != XR_XIR_NEVER;
}
/* The input's lane. A worker that may throw is admitted for a Unit result,
 * whose business error joins Timeout in the bound. */
static XrLirType lower_timeout_task(const Lower *c, const XrXirFunction *f, const XrXirInstruction *term) {
    XrLirType type = lower_type(c,xr_xir_operand_type(f,term->args[0]));
    if (lower_timeout_typed(c, f, term)) {
        if (type != XR_LIR_TASK_UNIT) return XR_LIR_TYPE_INVALID;
        const XrXirTypeNode *bound = xr_xir_type_node(c->source->types,term->type);
        return bound && bound->kind == XR_XIR_TYPE_UNION && bound->parameter_count == 2 ?
            type : XR_LIR_TYPE_INVALID;
    }
    return (type == XR_LIR_TASK_UNIT || type == XR_LIR_TASK_I64) && lower_is_scalar_error_enum(c,term->type) ?
        type : XR_LIR_TYPE_INVALID;
}

static const XrXirInstruction *lower_invoke_origin(Lower *c, const XrXirFunction *f, uint32_t block,
    const XrXirInstruction *marker, bool error) {
    if (marker->immediate < 0 || (uint64_t)marker->immediate >= f->instruction_count) return NULL;
    const XrXirInstruction *call = &f->instructions[marker->immediate];
    if (call->op == XR_XIR_TASK_AWAIT_RESULT && !error && call->targets[0] == block &&
        marker == &f->instructions[f->blocks[block].first] && marker->op == XR_XIR_INVOKE_RESULT &&
        xr_xir_task_result_matches_task(c->source->types, marker->type, xr_xir_operand_type(f,call->args[0]))) return call;
    if (call->op == XR_XIR_TASK_AWAIT && !error && call->targets[0] == block &&
        marker == &f->instructions[f->blocks[block].first] &&
        xr_lir_task_handle(lower_type(c, xr_xir_operand_type(f, call->args[0]))) &&
        marker->op == XR_XIR_INVOKE_RESULT && marker->type == xr_xir_task_element(c->source->types, xr_xir_operand_type(f, call->args[0]))) return call;
    if (call->op == XR_XIR_TASK_AWAIT && error && call->targets[1] == block &&
        marker == &f->instructions[f->blocks[block].first] && marker->op == XR_XIR_INVOKE_ERROR &&
        xr_lir_task_handle(lower_type(c, xr_xir_operand_type(f, call->args[0]))) &&
        lower_task_error(c, xr_xir_operand_type(f, call->args[0])) != XR_XIR_NEVER) return call;
    if (call->op == XR_XIR_SCOPE_JOIN && error && call->targets[1] == block &&
        marker == &f->instructions[f->blocks[block].first] && marker->op == XR_XIR_INVOKE_ERROR &&
        lower_task_error(c, xr_xir_operand_type(f, call->args[0])) != XR_XIR_NEVER) return call;
    if (call->op == XR_XIR_TASK_TIMEOUT) {
        XrLirType task = lower_timeout_task(c,f,call);
        return task && (error || task == XR_LIR_TASK_I64) && call->targets[error ? 1 : 0] == block &&
            marker == &f->instructions[f->blocks[block].first] ? call : NULL;
    }
    /* An Iterator<T, Never> pull leaves only on its normal edge. */
    if (lower_iterator_pull(call->op))
        return !error && call->targets[0] == block && marker == &f->instructions[f->blocks[block].first] &&
            lower_iterator_type(c, xr_xir_operand_type(f, call->args[0])) ? call : NULL;
    return (call->op == XR_XIR_INVOKE || call->op == XR_XIR_INVOKE_INDIRECT) &&
        call->targets[error ? 1 : 0] == block &&
        marker == &f->instructions[f->blocks[block].first] && lower_invoke_contract(c,f,call) ? call : NULL;
}

static bool lower_cleanup_channel_send(const Lower *c, const XrXirFunction *f, uint32_t b,
    const XrXirInstruction *op) {
    uint32_t frontier = f->blocks[b].frontier;
    if (op->op != XR_XIR_CHANNEL_SEND || !frontier || op->args[1] != 2 ||
        f->operand_count < 2 || op->args[0] > f->operand_count - 2 ||
        f->instructions[frontier - 1].op != XR_XIR_CLEANUP_REGISTER ||
        (frontier < f->instruction_count && f->instructions[frontier].op == XR_XIR_SCOPE_BEGIN)) return false;
    XrLirType sender = lower_type(c, xr_xir_operand_type(f, f->operands[op->args[0]]));
    return sender == XR_LIR_SENDER_STRING || sender == XR_LIR_SENDER_I64;
}

static bool lower_cleanup_channel_field(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op) {
    if (op->op != XR_XIR_TUPLE_FIELD || op->immediate < 0 || op->immediate >= 2) return false;
    const XrXirTypes *types = c->source->types;
    const XrXirTypeNode *pair = xr_xir_tuple_signature(types, xr_xir_operand_type(f, op->args[0]));
    return pair && pair->parameter_count == 2 && pair->parameters[op->immediate].type == op->type &&
        xr_lir_channel_element_for_pair(lower_type(c, pair->parameters[0].type),
            lower_type(c, pair->parameters[1].type)) != XR_LIR_TYPE_INVALID;
}

static bool lower_cleanup_receive_candidate(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CHANNEL_RECV || !lower_lexical_defer_frontier(f, frontier)) return false;
    XrLirType receiver = lower_type(c, xr_xir_operand_type(f, op->args[0]));
    return receiver == XR_LIR_RECEIVER_I64 || receiver == XR_LIR_RECEIVER_STRING;
}

static bool lower_cleanup_string_receive(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op) {
    bool timed = op->op == XR_XIR_CHANNEL_RECV_TIMEOUT;
    if ((op->op != XR_XIR_CHANNEL_RECV && !timed) || !lower_lexical_defer_frontier(f, frontier) ||
        (timed && (op->args[1] != 2 || f->operand_count < 2 || op->args[0] > f->operand_count - 2)))
        return false;
    uint32_t receiver = timed ? f->operands[op->args[0]] : op->args[0];
    if (lower_type(c, xr_xir_operand_type(f, receiver)) != XR_LIR_RECEIVER_STRING) return false;
    uint32_t parent, handler;
    if (xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || parent || handler)
        return false;
    const XrXirInstruction *registration = &f->instructions[frontier - 1];
    return registration->op == XR_XIR_CLEANUP_REGISTER && registration->immediate >= 0 &&
        (uint64_t)registration->immediate < c->source->function_count &&
        lower_cleanup_channel_closer(c, &c->source->functions[registration->immediate]);
}

static bool lower_cleanup_discard_await(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op, const uint8_t *uses) {
    if (op->op != XR_XIR_TASK_AWAIT || !lower_lexical_defer_frontier(f, frontier)) return false;
    XrLirType task = lower_type(c, xr_xir_operand_type(f, op->args[0]));
    /* The guarded discard has no receiver for a worker's business error. */
    if (!xr_lir_task_handle(task) || lower_task_error(c, xr_xir_operand_type(f, op->args[0])) != XR_XIR_NEVER) return false;
    if (task == XR_LIR_TASK_UNIT) return true;
    const XrXirBlock *normal = &f->blocks[op->targets[0]];
    if (!uses || !normal->count || normal->frontier != frontier || uses[normal->first]) return false;
    const XrXirInstruction *success = &f->instructions[normal->first];
    return success->op == XR_XIR_INVOKE_RESULT && success->immediate == op - f->instructions;
}

/* An await under a lexical defer whose Int result its normal block reads
 * first. Its guard parks for the task, runs the cleanup code when the task or
 * the awaiting one failed, and otherwise leaves the result to read. */
static bool lower_cleanup_value_await(const Lower *c, const XrXirFunction *f, uint32_t frontier,
    const XrXirInstruction *op) {
    if (op->op != XR_XIR_TASK_AWAIT || !lower_lexical_defer_frontier(f, frontier)) return false;
    XrXirType handle = xr_xir_operand_type(f, op->args[0]);
    if (lower_type(c, handle) != XR_LIR_TASK_I64 || lower_task_error(c, handle) != XR_XIR_NEVER) return false;
    const XrXirBlock *normal = &f->blocks[op->targets[0]];
    if (!normal->count || normal->frontier != frontier) return false;
    const XrXirInstruction *success = &f->instructions[normal->first];
    return success->op == XR_XIR_INVOKE_RESULT && success->immediate == op - f->instructions;
}

/* Only an adjacent, unobserved literal can share the aggregate's landing. */
static bool lower_cleanup_task_aggregate(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block, uint32_t index, const uint8_t *uses) {
    if (!uses || !lower_lexical_defer_frontier(f, block->frontier)) return false;
    bool call_site = f->instructions[index].op == XR_XIR_CALL;
    if (call_site && index == block->first) return false;
    uint32_t literal = index - call_site;
    if (literal < block->first || literal >= block->first + block->count - 1 || uses[literal] != 1) return false;
    const XrXirInstruction *array = &f->instructions[literal], *call = array + 1;
    if (array->op != XR_XIR_ARRAY_NEW || call->args[1] != 1 || !lower_task_aggregate(c, call) ||
        f->operands[call->args[0]] != f->parameter_count + literal) return false;
    XrLirType item = lower_array_element(c, array->type);
    if (item != XR_LIR_TASK_I64 && item != XR_LIR_TASK_UNIT && item != XR_LIR_TASK_STRING) return false;
    const XrXirSourceDebugFunction *debug = lower_debug_body(c);
    if (!debug || !debug->points || literal + 1 >= debug->instruction_count) return false;
    XrXirSourceRange a = debug->points[literal].range, b = debug->points[literal + 1].range;
    return a.module == b.module && a.line > 0 && a.column > 0 && a.line == b.line && a.column == b.column &&
        a.end_line == b.end_line && a.end_column == b.end_column;
}

static bool lower_checked_task_aggregate(LowerFunction *f, uint32_t block, uint32_t result,
    const XrXirInstruction *op) {
    Lower *c = f->owner;
    const XrXirInstruction *literal = op - 1;
    uint32_t count = literal->args[1];
    XrLirValue *items = lower_alloc(c, count, sizeof(*items));
    if (count && !items) return false;
    LowerGuardOwners owners = {0};
    bool ok = true;
    for (uint32_t i = 0; i < count && ok; ++i)
        ok = lower_value(f, f->source->operands[literal->args[0] + i], &items[i]);
    XrLirInstruction check = {.op=XR_LIR_CHECKED_TASK_AGGREGATE,.type=lower_type(c, op->type),
        .bits=lower_task_aggregate(c, op),.operands=items,.operand_count=count,.source=lower_source(c)};
    ok = ok && lower_guard_owners(f, f->blocks[block], &owners) &&
        lower_checked_managed(f, block, result, check, &owners);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    xr_free(items);
    return ok;
}

/* Checked field operations already prove the nominal and field ordinal.
 * A plain i64 changes no owner and can borrow the live formal directly. */
static bool lower_cleanup_class_i64_field(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op) {
    bool i64 = (op->op == XR_XIR_CLASS_GET && op->type == XR_XIR_I64) ||
        (op->op == XR_XIR_CLASS_SET && xr_xir_operand_type(f, op->args[1]) == XR_XIR_I64);
    return i64 && !op->args[0] && lower_cleanup_class_receiver(c, f);
}

static bool lower_class_i64_atomic_field(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *field) {
    return field && field->op == XR_XIR_CLASS_GET && !field->args[0] &&
        xr_xir_atomic_element(c->source->types, field->type) == XR_XIR_I64 &&
        lower_cleanup_class_receiver(c, f);
}

/* A read or write under one defer borrows its slot from an immutable receiver
 * field. The fused operation owns every failure from that access onwards. */
static const XrXirInstruction *lower_guarded_slot_field(const Lower *c, const XrXirFunction *f,
    uint32_t b, const XrXirInstruction *op, const uint8_t *uses) {
    const XrXirBlock *block = &f->blocks[b];
    uint32_t at = (uint32_t)(op - f->instructions);
    if (!uses || !block->frontier || !lower_cleanup_class_receiver(c, f)) return NULL;
    if (op->op == XR_XIR_CALL_INDIRECT) {
        if (at - block->first < 2) return NULL;
        at -= 2;
    } else if (op->op == XR_XIR_PROTECTED_SLOT_READ || op->op == XR_XIR_PROTECTED_SLOT_REF) {
        if (at == block->first) return NULL;
        --at;
    }
    if (at + 1 >= block->first + block->count || uses[at] != 1) return NULL;
    const XrXirInstruction *field = &f->instructions[at], *slot = field + 1;
    bool write = slot->op == XR_XIR_PROTECTED_SLOT_REF;
    if (write) {
        if (at + 2 >= block->first + block->count || f->parameter_count != 2 ||
            xr_xir_cell_element(c->source->types, slot->type) != XR_XIR_I64) return NULL;
        const XrXirInstruction *call = slot + 1;
        if (call->op != XR_XIR_CALL_INDIRECT || call->immediate != 1 || call->args[1] != 1 ||
            (call->type != XR_XIR_I64 && call->type != XR_XIR_BOOL) ||
            f->operands[call->args[0]] != f->parameter_count + at + 1) return NULL;
    } else if (slot->op != XR_XIR_PROTECTED_SLOT_READ || op->op == XR_XIR_CALL_INDIRECT ||
        (slot->type != XR_XIR_I64 && slot->type != XR_XIR_STRING && lower_array_element(c, slot->type) != XR_LIR_I64))
        return NULL;
    uint32_t parent, handler;
    if (field->op != XR_XIR_CLASS_GET || field->args[0] || field->immediate < 0 ||
        slot->args[0] != f->parameter_count + at ||
        !xr_lir_class_protected_slot_field(c->module, lower_type(c, f->parameters[0]), (uint64_t)field->immediate) ||
        xr_xir_cleanup_frontier(f, block->frontier, &parent, &handler) != XR_XIR_OK || parent || handler ||
        !lower_class_release_chain(c, f, block->frontier, !write)) return NULL;
    return field;
}

static bool lower_cleanup_class_shift_result(const Lower *, const XrXirFunction *,
    uint32_t, const XrXirInstruction *);

/* Resolve the immutable field at its unique RMW. Reading and checking the
 * operand may fail, but neither action can rebind the field or issue the RMW. */
static const XrXirInstruction *lower_class_atomic_rmw_site(const Lower *c, const XrXirFunction *f, uint32_t b,
    const XrXirInstruction *field, const uint8_t *uses) {
    uint32_t i = (uint32_t)(field - f->instructions);
    const XrXirBlock *block = &f->blocks[b];
    if (!uses || uses[i] != 1 || i < block->first || i >= block->first + block->count) return NULL;
    uint32_t unwrap_value = UINT32_MAX, end = block->first + block->count;
    for (uint32_t next = i + 1; next < end; ++next) {
        const XrXirInstruction *op = &f->instructions[next];
        if (lower_atomic_fetch_rmw(op) && op->args[1] >= 2 && f->operand_count >= 2 &&
            op->args[0] <= f->operand_count - 2 && f->operands[op->args[0]] == f->parameter_count + i)
            return unwrap_value == UINT32_MAX || f->operands[op->args[0] + 1] == unwrap_value ? op : NULL;
        if (unwrap_value == UINT32_MAX && op->op == XR_XIR_CELL_READ && next + 1 < end &&
            op[1].op == XR_XIR_NULLABLE_UNWRAP && op[1].args[0] == f->parameter_count + next &&
            lower_cleanup_class_shift_result(c, f, block->frontier, op)) continue;
        if (unwrap_value == UINT32_MAX && op->op == XR_XIR_NULLABLE_UNWRAP &&
            lower_cleanup_class_shift_result(c, f, block->frontier, op)) {
            unwrap_value = f->parameter_count + next;
            continue;
        }
        if (op->op == XR_XIR_CONST_INT) continue;
        if (op->op == XR_XIR_ENUM_NEW && !op->args[1] &&
            xr_xir_nominal_native_ordering(c->source->types, op->type)) continue;
        if (op->op == XR_XIR_NULLABLE_SOME &&
            xr_xir_nominal_native_ordering(c->source->types, xr_xir_nullable_element(c->source->types, op->type)))
            continue;
        break;
    }
    return NULL;
}

static const XrXirInstruction *lower_class_atomic_rmw_field(const Lower *c, const XrXirFunction *f,
    uint32_t b, const XrXirInstruction *op, const uint8_t *uses) {
    if (!lower_atomic_fetch_rmw(op) || !op->args[1] || op->args[0] >= f->operand_count) return NULL;
    const XrXirInstruction *field = lower_place_definition(f, f->operands[op->args[0]]);
    if (!lower_class_i64_atomic_field(c, f, field) || lower_class_atomic_rmw_site(c, f, b, field, uses) != op)
        return NULL;
    return field;
}

static bool lower_cleanup_class_array_place(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *field) {
    if (!field || field->op != XR_XIR_FIELD_PLACE || !lower_cleanup_class_receiver(c, f) ||
        !lower_empty_error(f->error_type)) return false;
    const XrXirInstruction *root = lower_place_definition(f, field->args[0]);
    return root && root->op == XR_XIR_OBJECT_PLACE && !root->args[0] &&
        xr_xir_array_element(c->source->types, field->type) == XR_XIR_I64;
}
static bool lower_cleanup_class_array_edit(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op) {
    return (op->op == XR_XIR_ARRAY_PUSH || op->op == XR_XIR_CLASS_ARRAY_SHIFT) &&
        lower_lexical_defer_frontier(f, frontier) &&
        lower_cleanup_class_array_place(c, f, lower_place_definition(f, op->args[0])) &&
        lower_class_bool_cleanup_chain(c, f, frontier);
}

/* These results use an existing owner-free SSA carrier throughout the defer. */
static bool lower_cleanup_optional_i64(const Lower *c, XrXirType type) {
    return xr_xir_nullable_element(c->source->types, type) == XR_XIR_I64;
}

static bool lower_cleanup_class_shift_result(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op) {
    const XrXirTypes *types = c->source->types;
    XrXirType type = op->type;
    switch (op->op) {
    case XR_XIR_CELL_NEW: case XR_XIR_CELL_READ: case XR_XIR_CELL_WRITE: {
        XrXirType cell = op->op == XR_XIR_CELL_NEW ? type : xr_xir_operand_type(f, op->args[0]);
        if (!lower_cleanup_optional_i64(c, xr_xir_cell_element(types, cell))) return false;
        break;
    }
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME:
        if (!lower_cleanup_optional_i64(c, type)) return false;
        break;
    case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_NULLABLE_UNWRAP:
        if (!lower_cleanup_optional_i64(c, xr_xir_operand_type(f, op->args[0]))) return false;
        break;
    case XR_XIR_TUPLE_NEW: case XR_XIR_RETURN: {
        if (op->op == XR_XIR_RETURN) type = f->result;
        if (op->op == XR_XIR_RETURN && lower_cleanup_optional_i64(c, type)) break;
        const XrXirTypeNode *tuple = xr_xir_type_node(types, type);
        if (!tuple || tuple->kind != XR_XIR_TYPE_TUPLE || tuple->parameter_count != 2 ||
            !lower_cleanup_optional_i64(c, tuple->parameters[0].type) ||
            tuple->parameters[1].type != XR_XIR_BOOL) return false;
        break;
    }
    default:
        return false;
    }
    return lower_cleanup_class_receiver(c, f) && lower_class_bool_cleanup_chain(c, f, frontier);
}

/* A closed, forward-only READ Class body may contain fixed i64 field
 * operations and fallible Array<i64> appends. Its only calls are the guarded
 * caller's private entry and the exact bound field operations it lowers to. */
static bool lower_managed_append_body(const Lower *c, const XrXirFunction *body) {
    bool append = false;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b];
        if (block->frontier || block->panic) return false;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            switch (op->op) {
            case XR_XIR_OBJECT_PLACE:
                if (op->args[0]) return false;
                break;
            case XR_XIR_FIELD_PLACE:
                if (!lower_cleanup_class_array_place(c, body, op)) return false;
                break;
            case XR_XIR_CLASS_GET: case XR_XIR_CLASS_SET:
                if (!lower_cleanup_class_i64_field(c, body, op)) return false;
                break;
            case XR_XIR_CONST_INT:
                if (op->type != XR_XIR_I64) return false;
                break;
            case XR_XIR_EQUAL:
                if (op->immediate || xr_xir_operand_type(body, op->args[0]) != XR_XIR_I64 ||
                    xr_xir_operand_type(body, op->args[1]) != XR_XIR_I64) return false;
                break;
            case XR_XIR_ARRAY_PUSH:
                if (!lower_cleanup_class_array_place(c, body, lower_place_definition(body, op->args[0])) ||
                    xr_xir_operand_type(body, op->args[1]) != XR_XIR_I64) return false;
                append = true;
                break;
            case XR_XIR_BRANCH:
                if (op->targets[1] <= b) return false;
                /* Both source successors advance through the closed scalar body. */
                if (op->targets[0] <= b) return false;
                break;
            case XR_XIR_JUMP:
                if (op->targets[0] <= b) return false;
                break;
            case XR_XIR_RETURN:
                break;
            default:
                return false;
            }
        }
    }
    return append;
}

static uint32_t lower_managed_append_target(const Lower *c, const XrXirFunction *caller,
    const XrXirInstruction *op, uint32_t frontier) {
    if ((op->op != XR_XIR_CALL && op->op != XR_XIR_CALL_INDIRECT) || op->type != XR_XIR_UNIT ||
        !lower_cleanup_class_receiver(c, caller) || !lower_class_bool_cleanup_chain(c, caller, frontier)) return 0;
    const LowerClassCall *method = lower_class_call(c, c->function, (uint32_t)(op - caller->instructions));
    uint32_t target;
    if (method) {
        if (method->override_count || method->receiver || op->args[1]) return 0;
        target = method->callee - 1;
    } else {
        if (op->op != XR_XIR_CALL || op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            op->args[1] != 1 || op->args[0] >= caller->operand_count || caller->operands[op->args[0]]) return 0;
        target = (uint32_t)op->immediate;
    }
    const XrXirFunction *callee = &c->source->functions[target];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[target];
    return !identity->cleanup_owner && !identity->capture_owner && !identity->native_callable &&
        lower_cleanup_class_receiver(c, callee) && callee->parameter_count == 1 &&
        callee->parameters[0] == caller->parameters[0] && callee->result == XR_XIR_UNIT &&
        lower_empty_error(callee->error_type) && !lower_hidden_state(c, target) &&
        lower_managed_append_body(c, callee) ? target + 1 : 0;
}

static bool lower_guarded_call(Lower *c, const XrXirFunction *f, const XrXirInstruction *op,
    uint32_t frontier) {
    uint32_t parent, handler;
    bool reader = op->type == XR_XIR_I64 || op->type == XR_XIR_BOOL;
    if (op->op != XR_XIR_CALL_INDIRECT ||
        f->parameter_count != 2 || op->immediate != 1 || !frontier ||
        xr_xir_function_parameter_escaping(f, 1) ||
        xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || parent || handler ||
        !lower_class_release_chain(c, f, frontier, reader)) return false;
    const XrXirTypeNode *callable = xr_xir_type_node(c->source->types, f->parameters[1]);
    bool supported = callable && callable->kind == XR_XIR_TYPE_CALLABLE &&
        !(callable->flags & (XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_REST)) &&
        callable->element == XR_XIR_NEVER && callable->result == op->type && callable->parameter_count == op->args[1] &&
        ((!op->args[1] && op->type == XR_XIR_UNIT) ||
         (op->args[1] == 1 && reader && callable->parameters[0].type == XR_XIR_I64 &&
          callable->parameters[0].mode == XR_PARAM_READ && !callable->parameters[0].escaping));
    if (supported && op->type == XR_XIR_BOOL) {
        if (callable->flags & XR_XIR_CALLABLE_SENDABLE) return false;
        if (!(callable->flags & XR_XIR_CALLABLE_NO_SUSPEND)) c->guarded_predicate = lower_type(c, f->parameters[1]);
    }
    return supported;
}

static bool lower_cleanup_pipe_open(const Lower *c, const XrXirInstruction *op) {
    uint32_t fields[2] = {0};
    return op && op->op == XR_XIR_CALL && !op->args[1] && op->immediate >= 0 &&
        (uint64_t)op->immediate < c->source->function_count &&
        lower_host_abi(c, (uint32_t)op->immediate, fields) == XR_NATIVE_HOST_PIPE_OPEN;
}

static bool lower_cleanup_pipe_close_write(const Lower *c, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CALL || op->args[1] != 1 || op->type != XR_XIR_BOOL || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return false;
    uint32_t target = (uint32_t)op->immediate, fields[2];
    return c->source->declarations->functions[target].native_callable == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE &&
        lower_host_abi(c, target, fields) == XR_NATIVE_HOST_PIPE_CLOSE;
}

static uint32_t lower_cleanup_exec_spawn(const Lower *c, const XrXirInstruction *op) {
    static const char name[] = "_spawnExecChild";
    if (!op || op->op != XR_XIR_CALL || op->args[1] != 3 || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return 0;
    uint32_t target = (uint32_t)op->immediate;
    const XrXirFunction *body = &c->source->functions[target];
    const XrXirDeclarations *declarations = c->source->declarations;
    const XrXirFunctionIdentity *identity = &declarations->functions[target];
    XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
    return xir_os_native_scope(declarations, target, c->source->function_count) &&
        body->name_length == sizeof(name) - 1 && !memcmp(body->name, name, sizeof(name) - 1) &&
        !identity->capture_owner && !identity->cleanup_owner && !identity->native_callable && !identity->nominal_owner &&
        body->parameter_count == 3 && body->parameters[0] == XR_XIR_STRING &&
        body->parameters[1] == XR_XIR_I64 && body->parameters[2] == XR_XIR_I64 &&
        body->result == op->type && xr_xir_type_is_nullable(c->source->types, body->result) &&
        !body->consume_parameter_count && lower_empty_error(body->error_type) && !lower_hidden_state(c, target) &&
        xr_xir_compile_specialization_suspend(c->request->closed, target, &suspend) == XR_XIR_OK &&
        suspend == XR_XIR_EFFECT_NONE ? target + 1 : 0;
}

static uint32_t lower_cleanup_pipe_wrapper(const Lower *c, const XrXirInstruction *op) {
    if (!op || op->op != XR_XIR_CALL || op->args[1] || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return 0;
    uint32_t target = (uint32_t)op->immediate;
    const XrXirFunction *body = &c->source->functions[target];
    const XrXirDeclarations *declarations = c->source->declarations;
    const XrXirTypes *types = c->source->types;
    if (!types || !xir_sys_native_scope(declarations, target, c->source->function_count)) return 0;
    const XrXirFunctionIdentity *identity = &declarations->functions[target];
    const XrXirNominalTable *nominals = types->nominals;
    if (!identity->nominal_owner || !nominals || !nominals->declarations || identity->nominal_owner > nominals->count ||
        identity->method_kind != XR_XIR_STATIC_METHOD || identity->member_access != XR_XIR_MEMBER_PUBLIC ||
        identity->cleanup_owner || identity->capture_owner || identity->native_callable) return 0;
    const XrXirNominalDeclaration *nominal = &nominals->declarations[identity->nominal_owner - 1];
    XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
    if (nominal->name.length != 4 || memcmp(nominal->name.bytes, "Pipe", 4) ||
        !body->name || body->name_length != 4 || memcmp(body->name,"open",4) ||
        !body->block_count || body->parameter_count || body->result != op->type ||
        !lower_empty_error(body->error_type) || lower_hidden_state(c, target) ||
        xr_xir_compile_specialization_suspend(c->request->closed, target, &suspend) != XR_XIR_OK ||
        suspend != XR_XIR_EFFECT_NONE) return 0;
    return target + 1;
}

static uint32_t lower_cleanup_pipe_constructor(const Lower *c, const XrXirInstruction *op) {
    if (!op || op->op != XR_XIR_CALL || op->args[1] != 2 || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return 0;
    uint32_t target = (uint32_t)op->immediate;
    const XrXirFunction *body = &c->source->functions[target];
    const XrXirDeclarations *declarations = c->source->declarations;
    const XrXirTypes *types = c->source->types;
    if (!types || !xir_sys_native_scope(declarations, target, c->source->function_count)) return 0;
    const XrXirFunctionIdentity *identity = &declarations->functions[target];
    const XrXirTypeNode *type = xr_xir_type_node(types, op->type);
    const XrXirNominalTable *nominals = types->nominals;
    if (!type || !xr_xir_type_is_class(types, op->type) || !nominals || !nominals->declarations ||
        type->nominal.declaration >= nominals->count || identity->nominal_owner != type->nominal.declaration + 1 ||
        identity->method_kind != XR_XIR_CONSTRUCTOR || identity->cleanup_owner || identity->capture_owner ||
        identity->native_callable || body->result != op->type || body->parameter_count != 2 ||
        body->parameters[0] != XR_XIR_I64 || body->parameters[1] != XR_XIR_I64 ||
        !lower_empty_error(body->error_type) || lower_hidden_state(c, target)) return 0;
    const XrXirNominalDeclaration *nominal = &nominals->declarations[type->nominal.declaration];
    return nominal->name.length == 4 && !memcmp(nominal->name.bytes, "Pipe", 4) ? target + 1 : 0;
}

/* An adjacent checked constructor has already furnished the return owner.
 * Carry that owner through cleanup without retaining after the callbacks. */
static bool lower_pipe_constructor_return(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block, const XrXirInstruction *ret) {
    return block->frontier && block->count >= 2 && ret->op == XR_XIR_RETURN &&
        lower_place_definition(f, ret->args[0]) == ret - 1 && lower_cleanup_pipe_constructor(c, ret - 1);
}

static bool lower_cleanup_pipe_endpoint_site(const Lower *c, const XrXirFunction *caller,
    uint32_t frontier, uint32_t producer) {
    if (!lower_lexical_defer_frontier(caller, frontier)) return false;
    const XrXirInstruction *ref = &caller->instructions[producer], *call = ref + 1;
    const XrXirInstruction *opened = lower_place_definition(caller, ref->args[0]);
    return call->op == XR_XIR_CALL_INDIRECT && !call->args[1] && call->type == XR_XIR_I64 &&
        opened && opened->op == XR_XIR_NULLABLE_UNWRAP &&
        lower_cleanup_pipe_wrapper(c, lower_place_definition(caller, opened->args[0]));
}

/* A freshly checked Pipe already has its class bound. Project the getter's
 * scalar field in the caller so reading it does not open a call frame. */
static uint32_t lower_cleanup_pipe_endpoint(const Lower *c, const XrXirFunction *caller,
    uint32_t consumer, uint32_t *receiver) {
    const LowerClassCall *method = lower_class_call(c, c->function, consumer);
    if (!method || method->override_count) return 0;
    const XrXirInstruction *call = &caller->instructions[consumer];
    const XrXirInstruction *opened = lower_place_definition(caller, method->receiver);
    if (call->op != XR_XIR_CALL_INDIRECT || call->args[1] || call->type != XR_XIR_I64 ||
        !opened || opened->op != XR_XIR_NULLABLE_UNWRAP ||
        !lower_cleanup_pipe_wrapper(c, lower_place_definition(caller, opened->args[0]))) return 0;
    uint32_t target = method->callee - 1;
    const XrXirFunction *getter = &c->source->functions[target];
    const XrXirDeclarations *declarations = c->source->declarations;
    if (!xir_sys_native_scope(declarations, target, c->source->function_count) ||
        getter->parameter_count != 1 || getter->parameters[0] != opened->type || getter->result != XR_XIR_I64 ||
        !lower_empty_error(getter->error_type) || lower_hidden_state(c, target) ||
        getter->block_count != 1 || getter->instruction_count != 2) return 0;
    bool read = getter->name_length == 7 && !memcmp(getter->name, "readEnd", 7);
    bool write = getter->name_length == 8 && !memcmp(getter->name, "writeEnd", 8);
    const XrXirInstruction *get = getter->instructions, *ret = get + 1;
    if ((!read && !write) || get->op != XR_XIR_CLASS_GET || get->type != XR_XIR_I64 ||
        get->args[0] || get->immediate != (int64_t)write || ret->op != XR_XIR_RETURN || ret->args[0] != 1) return 0;
    if (receiver) *receiver = method->receiver;
    return 1u + write;
}

static bool lower_pipe_read_field(const XrXirInstruction *field) {
    return field->op == XR_XIR_CLASS_GET && field->type == XR_XIR_I64 &&
        !field->args[0] && !field->immediate;
}

static bool lower_pipe_read_lt_zero(const XrXirInstruction *code, uint32_t first, uint32_t operand) {
    return code[0].op == XR_XIR_CONST_INT && code[0].type == XR_XIR_I64 && !code[0].immediate &&
        code[1].op == XR_XIR_LT_INT && code[1].args[0] == operand && code[1].args[1] == first;
}

/* Split only the verified public method. Its negative length and closed
 * handle paths do not start a wait or deliver a cancellation checkpoint. */
static bool lower_pipe_read_body(const Lower *c, const XrXirFunction *f) {
    static const uint32_t width[] = {5, 4, 2, 2, 1, 3};
    uint32_t first = 0;
    if (f->block_count != sizeof(width) / sizeof(width[0]) || f->instruction_count != 17) return false;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        if (f->blocks[b].first != first || f->blocks[b].count != width[b] ||
            f->blocks[b].frontier || f->blocks[b].panic) return false;
        first += width[b];
    }
    const XrXirInstruction *v = f->instructions;
    const XrXirInstruction *entry = v + 4, *merge = v + 10, *call = v + 15;
    if (!lower_pipe_read_field(v) || !lower_pipe_read_lt_zero(v + 1, 3, 2) ||
        v[3].op != XR_XIR_LOCAL_NEW || v[3].args[0] != 4 ||
        entry->op != XR_XIR_BRANCH || entry->args[0] != 4 || entry->targets[0] != 2 || entry->targets[1] != 1 ||
        !lower_pipe_read_lt_zero(v + 5, 7, 1) ||
        v[7].op != XR_XIR_LOCAL_WRITE || v[7].args[0] != 5 || v[7].args[1] != 8 ||
        v[8].op != XR_XIR_JUMP || v[8].targets[0] != 2 ||
        v[9].op != XR_XIR_LOCAL_READ || v[9].args[0] != 5 ||
        merge->op != XR_XIR_BRANCH || merge->args[0] != 11 || merge->targets[0] != 3 || merge->targets[1] != 4 ||
        v[11].op != XR_XIR_NULLABLE_NONE || v[11].type != f->result ||
        v[12].op != XR_XIR_RETURN || v[12].args[0] != 13 ||
        v[13].op != XR_XIR_JUMP || v[13].targets[0] != 5 || !lower_pipe_read_field(v + 14) ||
        call->op != XR_XIR_CALL || call->immediate < 0 || (uint64_t)call->immediate >= c->source->function_count ||
        call->type != f->result || call->args[1] != 2 || call->args[0] > f->operand_count ||
        f->operand_count - call->args[0] < 2 || f->operands[call->args[0]] != 16 ||
        f->operands[call->args[0] + 1] != 1 || v[16].op != XR_XIR_RETURN || v[16].args[0] != 17)
        return false;
    uint32_t fields[2];
    return lower_host_abi(c, (uint32_t)call->immediate, fields) == XR_NATIVE_HOST_PIPE_READ;
}

static bool lower_cleanup_pipe_read_site(const Lower *c, const XrXirFunction *caller,
    uint32_t frontier, uint32_t producer) {
    if (!lower_lexical_defer_frontier(caller, frontier)) return false;
    const XrXirInstruction *registration = &caller->instructions[frontier - 1];
    const XrXirInstruction *ref = &caller->instructions[producer];
    if (registration->immediate < 0 || !lower_pipe_cleanup_call(c, (uint32_t)registration->immediate) ||
        ref->immediate < 0 || (uint64_t)ref->immediate >= c->source->function_count ||
        ref[1].op != XR_XIR_CALL_INDIRECT || ref[1].args[1] != 1) return false;
    const uint32_t target = (uint32_t)ref->immediate;
    const XrXirFunction *body = &c->source->functions[target];
    return xir_sys_native_scope(c->source->declarations, target, c->source->function_count) &&
        body->name && body->name_length == 4 && !memcmp(body->name, "read", 4) && lower_pipe_read_body(c, body);
}

static const LowerClassCall *lower_cleanup_pipe_read(const Lower *c, const XrXirFunction *caller,
    uint32_t consumer, uint32_t frontier) {
    if (!consumer || consumer >= caller->instruction_count ||
        !lower_cleanup_pipe_read_site(c, caller, frontier, consumer - 1)) return NULL;
    const LowerClassCall *method = lower_class_call(c, c->function, consumer);
    const XrXirInstruction *call = &caller->instructions[consumer];
    if (!method || method->override_count || call->op != XR_XIR_CALL_INDIRECT || call->args[1] != 1) return NULL;
    uint32_t target = method->callee - 1;
    const XrXirFunction *f = &c->source->functions[target];
    const XrXirDeclarations *d = c->source->declarations;
    const XrXirTypes *types = c->source->types;
    if (!types || !xir_sys_native_scope(d, target, c->source->function_count) || !f->name || f->name_length != 4 ||
        memcmp(f->name, "read", 4) || f->parameter_count != 2 || f->parameters[1] != XR_XIR_I64 ||
        f->result != call->type || !lower_empty_error(f->error_type) || lower_hidden_state(c, target) ||
        d->functions[target].method_kind != XR_XIR_READ_METHOD ||
        d->functions[target].member_access != XR_XIR_MEMBER_PUBLIC || !lower_pipe_read_body(c, f)) return NULL;
    const XrXirTypeNode *pipe = xr_xir_type_node(types, f->parameters[0]);
    const XrXirNominalTable *nominals = types->nominals;
    if (!pipe || !xr_xir_type_is_class(types, f->parameters[0]) || !nominals || !nominals->declarations ||
        pipe->nominal.declaration >= nominals->count ||
        d->functions[target].nominal_owner != pipe->nominal.declaration + 1) return NULL;
    const XrXirNominalDeclaration *nominal = &nominals->declarations[pipe->nominal.declaration];
    return nominal->name.length == 4 && !memcmp(nominal->name.bytes, "Pipe", 4) ? method : NULL;
}

static bool lower_pipe_read_return(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block, const XrXirInstruction *ret) {
    return block->count >= 2 && ret->op == XR_XIR_RETURN &&
        lower_place_definition(f, ret->args[0]) == ret - 1 &&
        lower_cleanup_pipe_read(c, f, (uint32_t)(ret - f->instructions - 1), block->frontier);
}

/* A checked constructor may replace only a field-for-field initializer. */
static uint32_t lower_capture_constructor(const Lower *c, const XrXirInstruction *op) {
    if (!op || op->op != XR_XIR_CALL || (op->args[1] != 2 && op->args[1] != 5) || op->immediate < 0 ||
        (uint64_t)op->immediate >= c->source->function_count) return 0;
    uint32_t target = (uint32_t)op->immediate;
    uint32_t count = op->args[1];
    const XrXirFunction *f = &c->source->functions[target];
    const XrXirDeclarations *d = c->source->declarations;
    if (!xir_os_native_scope(d, target, c->source->function_count)) return 0;
    const XrXirFunctionIdentity *identity = &d->functions[target];
    const XrXirTypes *types = c->source->types;
    const XrXirTypeNode *type = xr_xir_type_node(types, op->type);
    XrLirType result = lower_type(c, op->type);
    if (identity->method_kind != XR_XIR_CONSTRUCTOR || identity->cleanup_owner || identity->capture_owner ||
        identity->native_callable || f->parameter_count != count || f->consume_parameter_count ||
        f->result != op->type || !lower_empty_error(f->error_type) || lower_hidden_state(c, target) ||
        !type || !xr_xir_type_is_class(types, op->type) || identity->nominal_owner != type->nominal.declaration + 1 ||
        lower_array_element(c, f->parameters[0]) != XR_LIR_U8 ||
        f->block_count != 1 || f->instruction_count != 3 * count + 2 || f->blocks[0].frontier || f->blocks[0].panic)
        return 0;
    if (count == 2 ? !xr_lir_capture_class(c->module, result) || f->parameters[1] != XR_XIR_BOOL :
        !xr_lir_exec_result_class(c->module, result) || lower_array_element(c, f->parameters[1]) != XR_LIR_U8 ||
        f->parameters[2] != XR_XIR_I64 || f->parameters[3] != XR_XIR_BOOL || f->parameters[4] != XR_XIR_BOOL)
        return 0;
    const XrXirInstruction *v = f->instructions;
    const XrXirInstruction *create = &v[3 * count];
    if (create->op != XR_XIR_CLASS_NEW || create->type != f->result || create->args[1] != count ||
        create->args[0] > f->operand_count || count > f->operand_count - create->args[0] ||
        create[1].op != XR_XIR_RETURN || create[1].args[0] != 4 * count) return 0;
    for (uint32_t p = 0; p < count; ++p) {
        if (v[p].op != XR_XIR_LOCAL_UNINIT || v[p].type != f->parameters[p] ||
            v[count + p].op != XR_XIR_LOCAL_WRITE ||
            v[count + p].args[0] != count + p || v[count + p].args[1] != p ||
            v[2 * count + p].op != XR_XIR_LOCAL_READ || v[2 * count + p].args[0] != count + p ||
            v[2 * count + p].type != f->parameters[p] || f->operands[create->args[0] + p] != 3 * count + p) return 0;
    }
    return count;
}

static bool lower_capture_constructor_return(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block, const XrXirInstruction *ret) {
    if (!lower_lexical_defer_frontier(f, block->frontier) || block->count < 2 ||
        ret->op != XR_XIR_RETURN || lower_place_definition(f, ret->args[0]) != ret - 1) return false;
    const XrXirInstruction *value = ret - 1;
    if (value->op != XR_XIR_NULLABLE_SOME) return lower_capture_constructor(c, value) == 2;
    return block->count >= 3 && lower_place_definition(f, value->args[0]) == value - 1 &&
        lower_capture_constructor(c, value - 1);
}

static bool lower_capture_defer(const Lower *c, const XrXirFunction *f, uint32_t frontier) {
    if (!lower_lexical_defer_frontier(f, frontier) ||
        !xir_os_native_scope(c->source->declarations, c->function, c->source->function_count)) return false;
    const XrXirInstruction *registration = &f->instructions[frontier - 1];
    return registration->immediate >= 0 && lower_pipe_cleanup_call(c, (uint32_t)registration->immediate);
}

static bool lower_capture_byte(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op) {
    return op && op->op == XR_XIR_ARRAY_GET && op->type == XR_XIR_U8 && lower_capture_defer(c, f, frontier) &&
        lower_array_element(c, xr_xir_operand_type(f, op->args[0])) == XR_LIR_U8 &&
        xr_xir_operand_type(f, op->args[1]) == XR_XIR_I64;
}

typedef struct LowerProcessInstruction {
    XrXirOp op;
    uint32_t first, second;
    int64_t immediate;
    uint32_t target, other;
} LowerProcessInstruction;

static bool lower_process_body(const XrXirFunction *f, const uint8_t *blocks, uint32_t count,
    const LowerProcessInstruction *expected, uint32_t instructions) {
    if (f->parameter_count != 1 || !lower_empty_error(f->error_type) || f->consume_parameter_count ||
        f->block_count != count || f->instruction_count != instructions) return false;
    uint32_t first = 0;
    for (uint32_t b = 0; b < count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        if (block->first != first || block->count != blocks[b] || block->frontier || block->panic) return false;
        first += blocks[b];
    }
    for (uint32_t n = 0; n < instructions; ++n) {
        const XrXirInstruction *op = &f->instructions[n];
        const LowerProcessInstruction *shape = &expected[n];
        if (op->op != shape->op || op->args[0] != shape->first || op->args[1] != shape->second) return false;
        if (op->op != XR_XIR_CALL && op->op != XR_XIR_CLASS_METHOD_REF && op->immediate != shape->immediate)
            return false;
        if (op->op == XR_XIR_BRANCH && op->targets[1] != shape->other) return false;
        if ((op->op == XR_XIR_JUMP || op->op == XR_XIR_BRANCH) && op->targets[0] != shape->target) return false;
    }
    return true;
}

static bool lower_process_wait_body(const Lower *c, uint32_t target) {
    static const uint8_t waiting[] = {4,2,1,1,2,6,3,1,3,2}, polling[] = {4,3,1,6,3,1,2},
        sleeping[] = {3,1,1,3,2,1,3};
    static const LowerProcessInstruction wait[] = {
        { .op = XR_XIR_CLASS_GET, .immediate = 1 },
        { .op = XR_XIR_CONST_BOOL },
        { .op = XR_XIR_EQUAL, .first = 1, .second = 2 },
        { .op = XR_XIR_BRANCH, .first = 3, .target = 1, .other = 2 },
        { .op = XR_XIR_CONST_INT, .immediate = -1 },
        { .op = XR_XIR_RETURN, .first = 5 },
        { .op = XR_XIR_JUMP, .target = 3 },
        { .op = XR_XIR_JUMP, .target = 4 },
        { .op = XR_XIR_CONST_BOOL, .immediate = 1 },
        { .op = XR_XIR_BRANCH, .first = 9, .target = 5, .other = 9 },
        { .op = XR_XIR_CLASS_METHOD_REF },
        { .op = XR_XIR_CALL_INDIRECT, .immediate = 11 },
        { .op = XR_XIR_CELL_NEW, .first = 12 },
        { .op = XR_XIR_CELL_READ, .first = 13 },
        { .op = XR_XIR_NULLABLE_IS_SOME, .first = 14 },
        { .op = XR_XIR_BRANCH, .first = 15, .target = 6, .other = 7 },
        { .op = XR_XIR_CELL_READ, .first = 13 },
        { .op = XR_XIR_NULLABLE_UNWRAP, .first = 17 },
        { .op = XR_XIR_RETURN, .first = 18 },
        { .op = XR_XIR_JUMP, .target = 8 },
        { .op = XR_XIR_CONST_INT, .immediate = 1 },
        { .op = XR_XIR_CALL, .second = 1 },
        { .op = XR_XIR_JUMP, .target = 4 },
        { .op = XR_XIR_CONST_INT, .immediate = -1 },
        { .op = XR_XIR_RETURN, .first = 24 }
    }, poll[] = {
        { .op = XR_XIR_CLASS_GET, .immediate = 1 },
        { .op = XR_XIR_CONST_BOOL },
        { .op = XR_XIR_EQUAL, .first = 1, .second = 2 },
        { .op = XR_XIR_BRANCH, .first = 3, .target = 1, .other = 2 },
        { .op = XR_XIR_CONST_INT, .immediate = -1 },
        { .op = XR_XIR_NULLABLE_SOME, .first = 5 },
        { .op = XR_XIR_RETURN, .first = 6 },
        { .op = XR_XIR_JUMP, .target = 3 },
        { .op = XR_XIR_CLASS_GET },
        { .op = XR_XIR_CALL, .second = 1 },
        { .op = XR_XIR_CELL_NEW, .first = 10 },
        { .op = XR_XIR_CELL_READ, .first = 11 },
        { .op = XR_XIR_NULLABLE_IS_SOME, .first = 12 },
        { .op = XR_XIR_BRANCH, .first = 13, .target = 4, .other = 5 },
        { .op = XR_XIR_CONST_BOOL },
        { .op = XR_XIR_CLASS_SET, .second = 15, .immediate = 1 },
        { .op = XR_XIR_JUMP, .target = 6 },
        { .op = XR_XIR_JUMP, .target = 6 },
        { .op = XR_XIR_CELL_READ, .first = 11 },
        { .op = XR_XIR_RETURN, .first = 19 }
    }, sleep[] = {
        { .op = XR_XIR_CONST_INT },
        { .op = XR_XIR_LE_INT, .second = 1 },
        { .op = XR_XIR_BRANCH, .first = 2, .target = 1, .other = 2 },
        { .op = XR_XIR_RETURN },
        { .op = XR_XIR_JUMP, .target = 3 },
        { .op = XR_XIR_CONST_INT, .immediate = 86400000 },
        { .op = XR_XIR_GT_INT, .second = 6 },
        { .op = XR_XIR_BRANCH, .first = 7, .target = 4, .other = 5 },
        { .op = XR_XIR_CONST_INT, .immediate = 86400000 },
        { .op = XR_XIR_JUMP, .target = 6 },
        { .op = XR_XIR_JUMP, .target = 6 },
        { .op = XR_XIR_PHI, .second = 4 },
        { .op = XR_XIR_TIMER_AFTER_MS, .first = 12 },
        { .op = XR_XIR_RETURN }
    };
    const XrXirModule *source = c->source;
    const XrXirFunctionIdentity *identities = source->declarations->functions;
    const XrXirFunction *method = &source->functions[target];
    if (!xir_sys_native_scope(source->declarations, target, source->function_count) ||
        method->name_length != 4 || memcmp(method->name, "wait", 4) || method->result != XR_XIR_I64 ||
        !lower_process_body(method, waiting, sizeof(waiting), wait, sizeof(wait) / sizeof(wait[0])) ||
        method->operand_count != 1 || method->operands[0] != 21) return false;
    int64_t poll_id = method->instructions[10].immediate, sleep_id = method->instructions[21].immediate;
    if (poll_id < 0 || (uint64_t)poll_id >= source->function_count ||
        sleep_id < 0 || (uint64_t)sleep_id >= source->function_count) return false;
    const XrXirFunction *try_wait = &source->functions[poll_id], *timer = &source->functions[sleep_id];
    const XrXirTypeNode *optional = xr_xir_type_node(source->types, try_wait->result);
    if (!lower_process_body(try_wait, polling, sizeof(polling), poll, sizeof(poll) / sizeof(poll[0])) ||
        identities[target].nominal_owner != identities[poll_id].nominal_owner ||
        try_wait->parameters[0] != method->parameters[0] || !optional || optional->kind != XR_XIR_TYPE_NULLABLE ||
        optional->element != XR_XIR_I64 || try_wait->operand_count != 1 || try_wait->operands[0] != 9) return false;
    int64_t host = try_wait->instructions[9].immediate;
    uint32_t fields[2];
    static const uint32_t timer_edges[] = {4,9,5,0};
    return host >= 0 && (uint64_t)host < source->function_count &&
        lower_host_abi(c, (uint32_t)host, fields) == XR_NATIVE_HOST_PROCESS_TRY_WAIT &&
        timer->result == XR_XIR_UNIT && lower_process_body(timer, sleeping, sizeof(sleeping), sleep, sizeof(sleep) / sizeof(sleep[0])) &&
        timer->parameters[0] == XR_XIR_I64 && timer->operand_count == 4 &&
        !memcmp(timer->operands, timer_edges, sizeof(timer_edges));
}

static bool lower_cleanup_process_wait_site(const void *context, const XrXirFunction *caller,
    uint32_t frontier, uint32_t producer) {
    const Lower *c = context;
    if (!lower_scope_pipe_chain(c, caller, frontier)) {
        if (!lower_lexical_defer_frontier(caller, frontier)) return false;
        for (uint32_t capture = frontier; capture;) {
            uint32_t parent, handler;
            if (xr_xir_cleanup_frontier(caller, capture, &parent, &handler) != XR_XIR_OK || handler ||
                !lower_pipe_cleanup_call(c, (uint32_t)caller->instructions[capture - 1].immediate)) return false;
            capture = parent;
        }
    }
    if (producer >= caller->instruction_count || caller->instruction_count - producer < 2) return false;
    const XrXirInstruction *ref = &caller->instructions[producer];
    return ref->op == XR_XIR_CLASS_METHOD_REF && ref->immediate >= 0 &&
        (uint64_t)ref->immediate < c->source->function_count && ref[1].op == XR_XIR_CALL_INDIRECT &&
        !ref[1].args[1] && lower_process_wait_body(c, (uint32_t)ref->immediate);
}

static const LowerClassCall *lower_cleanup_process_wait(const Lower *c, const XrXirFunction *caller,
    uint32_t consumer, uint32_t frontier) {
    if (!consumer || !lower_cleanup_process_wait_site(c, caller, frontier, consumer - 1)) return NULL;
    const LowerClassCall *method = lower_class_call(c, c->function, consumer);
    return method && !method->override_count &&
        method->callee == (uint32_t)caller->instructions[consumer - 1].immediate + 1 ? method : NULL;
}

static const XrXirInstruction *lower_capture_append(const Lower *c, const XrXirFunction *f,
    uint32_t frontier, const XrXirInstruction *op) {
    if (op->op != XR_XIR_ARRAY_PUSH || !lower_capture_defer(c, f, frontier) ||
        xr_xir_operand_type(f, op->args[1]) != XR_XIR_U8) return NULL;
    const XrXirInstruction *place = lower_place_definition(f, op->args[0]);
    if (!place || place->op != XR_XIR_CELL_PLACE || lower_array_element(c, place->type) != XR_LIR_U8) return NULL;
    const XrXirInstruction *cell = lower_place_definition(f, place->args[0]);
    return cell && cell->op == XR_XIR_CELL_NEW ? place : NULL;
}

static const XrXirInstruction *lower_cleanup_nil_return(const Lower *c, const XrXirFunction *f,
    const XrXirBlock *block) {
    if (block->count < 2 || !lower_lexical_defer_frontier(f, block->frontier) ||
        !xr_xir_type_is_nullable(c->source->types, f->result)) return NULL;
    uint32_t index = block->first + block->count - 2;
    const XrXirInstruction *none = &f->instructions[index], *ret = none + 1;
    if (none->op != XR_XIR_NULLABLE_NONE || none->type != f->result ||
        ret->op != XR_XIR_RETURN || ret->args[0] != f->parameter_count + index) return NULL;
    for (uint32_t frontier = block->frontier; frontier;) {
        uint32_t parent, handler;
        if (!lower_lexical_defer_frontier(f, frontier) ||
            xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || handler ||
            lower_directory_cleanup_call(c, (uint32_t)f->instructions[frontier - 1].immediate)) return NULL;
        frontier = parent;
    }
    return none;
}

/* Non-escaping Cell accesses become SSA owner transfers. The LIR cleanup
 * verifier requires a prepared frame for the capture carriers. */
static bool lower_capture_local_transfer(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (!xir_os_native_scope(c->source->declarations, c->function, c->source->function_count))
        return false;
    if (op->op == XR_XIR_NULLABLE_NONE)
        return lower_task_capture_result(c, op->type);
    if (op->op != XR_XIR_CELL_NEW && op->op != XR_XIR_CELL_READ && op->op != XR_XIR_CELL_WRITE)
        return false;
    const XrXirInstruction *cell = op->op == XR_XIR_CELL_NEW ? op : lower_place_definition(f, op->args[0]);
    return cell && cell->op == XR_XIR_CELL_NEW &&
        lower_task_capture_result(c, xr_xir_cell_element(c->source->types, cell->type));
}

static bool lower_transferable_formal(const Lower *c, const XrXirFunction *f, uint32_t value) {
    if (value >= f->parameter_count || !xr_xir_function_parameter_escaping(f, value)) return false;
    const XrXirTypeNode *type = xr_xir_callable_signature(c->source->types, f->parameters[value]);
    return type && (type->flags & XR_XIR_CALLABLE_SENDABLE) && !(type->flags & XR_XIR_CALLABLE_C_ABI);
}

/* Preserve the original owning binding of a checked, representation-identical
 * callable coercion in a group or while forwarding an escaping formal. */
static bool lower_identity_callable(Lower *c, const XrXirFunction *f, uint32_t block,
    const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_WEAKEN) return false;
    XrLirType to = lower_type(c, op->type);
    if (!to || to != lower_type(c, xr_xir_operand_type(f, op->args[0]))) return false;
    uint32_t frontier = f->blocks[block].frontier;
    if (frontier && frontier < f->instruction_count && f->instructions[frontier].op == XR_XIR_SCOPE_BEGIN)
        return true;
    uint32_t value = op->args[0];
    const XrXirInstruction *source = lower_place_definition(f, value);
    while (source && source->op == XR_XIR_FUNCTION_WEAKEN && source->args[0] < value) {
        value = source->args[0];
        source = lower_place_definition(f, value);
    }
    return !source && lower_transferable_formal(c, f, value);
}

static bool lower_cleanup_instruction(Lower *c, const XrXirFunction *f, uint32_t block,
    const XrXirInstruction *op, bool cleanup_body, uint8_t **local_uses) {
    if (op->op == XR_XIR_TASK_CHECK_CANCELLED || op->op == XR_XIR_TASK_YIELD) return true;
    if (!cleanup_body && lower_identity_callable(c, f, block, op)) return true;
    if (cleanup_body ? lower_iterator_cleanup_helper(c, c->function) :
        lower_iterator_frontier(c, f, f->blocks[block].frontier)) return true;
    if (op->op==XR_XIR_CALL && op->immediate>=0 && (uint64_t)op->immediate<c->source->function_count) {
        uint32_t work=4096;
        if (lower_cleanup_direct_call(c,(uint32_t)op->immediate,cleanup_body,0,&work)) return true;
    }
    bool direct_spawn = xr_xir_op_is_spawn(op->op) && !xr_xir_op_is_scoped_spawn(op->op);
    if (!cleanup_body && direct_spawn) return true;
    /* A resumed dependency may itself have failed. Its cleanup body
     * lands that failure before its caller proceeds to the next defer. */
    if (cleanup_body && (direct_spawn || op->op == XR_XIR_TASK_AWAIT || op->op == XR_XIR_TASK_AWAIT_RESULT ||
            op->op == XR_XIR_THREAD_JOIN) && lower_source_recovered(c, c->function)) return false;
    /* done never raises. */
    if (op->op == XR_XIR_THREAD_DONE) return true;
    uint32_t frontier = f->blocks[block].frontier;
    bool lexical_defer = !cleanup_body && lower_lexical_defer_frontier(f, frontier);
    if (!cleanup_body && (op->op == XR_XIR_CLASS_METHOD_REF || op->op == XR_XIR_CALL_INDIRECT)) {
        uint32_t consumer = (uint32_t)(op - f->instructions) + (op->op == XR_XIR_CLASS_METHOD_REF);
        if (lower_cleanup_process_wait(c, f, consumer, frontier)) return true;
    }
    if (!cleanup_body && lower_capture_local_transfer(c, f, op)) return true;
    if (lexical_defer && (op->op == XR_XIR_CELL_NEW || op->op == XR_XIR_CELL_READ)) {
        XrXirType cell = op->op == XR_XIR_CELL_NEW ? op->type : xr_xir_operand_type(f, op->args[0]);
        if (lower_task_type(c, xr_xir_cell_element(c->source->types, cell))) return true;
    }
    if (lexical_defer && op->op == XR_XIR_TASK_CANCEL) {
        const XrXirInstruction *owner = lower_place_definition(f, op->args[0]);
        if (owner && owner->op == XR_XIR_CELL_READ) {
            const XrXirInstruction *cell = lower_place_definition(f, owner->args[0]);
            owner = cell && cell->op == XR_XIR_CELL_NEW ? lower_place_definition(f, cell->args[0]) : NULL;
        }
        if (owner && xr_xir_op_is_spawn(owner->op) && !xr_xir_op_is_scoped_spawn(owner->op)) return true;
    }
    if (lower_cleanup_safe(c, f, op)) return true;
    if (!cleanup_body && frontier && frontier < f->instruction_count &&
        f->instructions[frontier].op == XR_XIR_SCOPE_BEGIN) {
        if ((op->op == XR_XIR_CELL_READ && xr_xir_task_element(c->source->types,op->type) == XR_XIR_I64) ||
            (op->op == XR_XIR_CELL_NEW && xr_xir_task_element(c->source->types,xr_xir_operand_type(f,op->args[0])) == XR_XIR_I64))
            return true; /* Scope admission authenticated every such cell against one observer. */
        if (xr_xir_op_is_scoped_spawn(op->op) || op->op == XR_XIR_SCOPE_JOIN || op->op == XR_XIR_CHANNEL_SEND ||
            xr_lir_scope_observed_await(c->source,f,block,op) ||
            op->op == XR_XIR_TIMER_AFTER_MS || xr_lir_checked_sleep_wrapper(c->source,op) ||
            op->op == XR_XIR_CHANNEL_CLOSE || (op->op == XR_XIR_SLOT_LOAD &&
                (xr_lir_channel_endpoint(lower_type(c,op->type)) || xr_lir_atomic_handle(lower_type(c,op->type))))) return true;
    }
    if (lexical_defer) {
        if (lower_capture_byte(c, f, frontier, op) || lower_capture_append(c, f, frontier, op)) return true;
        if (op->op == XR_XIR_CLASS_METHOD_REF || op->op == XR_XIR_CALL_INDIRECT) {
            uint32_t consumer = (uint32_t)(op - f->instructions) + (op->op == XR_XIR_CLASS_METHOD_REF);
            if (lower_cleanup_pipe_endpoint(c, f, consumer, NULL) ||
                lower_cleanup_pipe_read(c, f, consumer, frontier)) return true;
        }
        if (op->op == XR_XIR_NULLABLE_UNWRAP) {
            const XrXirInstruction *opened = lower_place_definition(f, op->args[0]);
            if (lower_cleanup_pipe_wrapper(c, opened) || lower_cleanup_pipe_open(c, opened) ||
                lower_cleanup_exec_spawn(c, opened) ||
                lower_task_capture_result(c, xr_xir_operand_type(f, op->args[0]))) return true;
            /* The LIR cleanup verifier checks this candidate's exact Some edge. */
            if (opened && lower_array_element(c, op->type) == XR_LIR_U8 &&
                lower_cleanup_pipe_read(c, f, (uint32_t)(opened - f->instructions), frontier)) return true;
        }
        if (op->op == XR_XIR_CLASS_GET && lower_os_capture_class(c, xr_xir_operand_type(f, op->args[0])))
            return true;
        if (op->op == XR_XIR_TUPLE_FIELD && op->type == XR_XIR_I64) {
            const XrXirInstruction *unwrapped = lower_place_definition(f, op->args[0]);
            if (unwrapped && unwrapped->op == XR_XIR_NULLABLE_UNWRAP &&
                lower_cleanup_pipe_open(c, lower_place_definition(f, unwrapped->args[0]))) return true;
        }
        if (op->op == XR_XIR_NULLABLE_NONE || op->op == XR_XIR_RETURN) {
            const XrXirInstruction *none = lower_cleanup_nil_return(c, f, &f->blocks[block]);
            if (none && (op == none || op == none + 1)) return true;
        }
        if (op->op == XR_XIR_NULLABLE_SOME && op > f->instructions + f->blocks[block].first &&
            lower_place_definition(f, op->args[0]) == op - 1 && lower_capture_constructor(c, op - 1)) return true;
        if (lower_capture_constructor(c, op) || lower_cleanup_pipe_open(c, op) || lower_cleanup_pipe_wrapper(c, op) ||
            lower_cleanup_pipe_constructor(c, op) || lower_cleanup_pipe_close_write(c, op) ||
            lower_cleanup_exec_spawn(c, op) || lower_guarded_call(c, f, op, frontier)) return true;
        if (op->op == XR_XIR_RETURN) {
            const XrXirInstruction *value = lower_place_definition(f, op->args[0]);
            if (value && value == op - 1 && value->op == XR_XIR_PROTECTED_SLOT_READ &&
                value->type == f->result && (f->result == XR_XIR_STRING || lower_array_element(c, f->result) == XR_LIR_I64)) {
                if (!*local_uses) *local_uses = lower_local_uses(c, f);
                if (lower_guarded_slot_field(c, f, block, value, *local_uses)) return true;
            }
            if (lower_cleanup_pipe_open(c, value) || lower_cleanup_exec_spawn(c, value) ||
                lower_pipe_constructor_return(c, f, &f->blocks[block], op) ||
                lower_pipe_read_return(c, f, &f->blocks[block], op) ||
                lower_capture_constructor_return(c, f, &f->blocks[block], op) ||
                (value == op - 1 && lower_capture_byte(c, f, frontier, value))) return true;
        }
        if ((op->op == XR_XIR_CALL || op->op == XR_XIR_CALL_INDIRECT) &&
            lower_managed_append_target(c, f, op, frontier)) return true;
        /* The object and field place instructions describe the receiver and
         * field ordinal. Only the subsequent mutation opens the guard. */
        if (op->op == XR_XIR_OBJECT_PLACE && !op->args[0] && lower_cleanup_class_receiver(c, f)) return true;
        if (lower_cleanup_class_array_place(c, f, op) || lower_cleanup_class_array_edit(c, f, frontier, op) ||
            lower_cleanup_class_i64_field(c, f, op) || lower_cleanup_class_shift_result(c, f, frontier, op))
            return true;
        if (op->op == XR_XIR_CLASS_GET || op->op == XR_XIR_PROTECTED_SLOT_READ ||
            op->op == XR_XIR_PROTECTED_SLOT_REF || op->op == XR_XIR_CALL_INDIRECT) {
            if (!*local_uses) *local_uses = lower_local_uses(c, f);
            if (lower_guarded_slot_field(c, f, block, op, *local_uses)) return true;
        }
        bool atomic_field = lower_class_i64_atomic_field(c, f, op);
        if (atomic_field || lower_atomic_fetch_rmw(op)) {
            if (!*local_uses) *local_uses = lower_local_uses(c, f);
            if (atomic_field ? lower_class_atomic_rmw_site(c, f, block, op, *local_uses) != NULL :
                lower_class_atomic_rmw_field(c, f, block, op, *local_uses) != NULL) return true;
        }
        if (op->op == XR_XIR_CHANNEL_NEW || lower_cleanup_channel_field(c, f, op)) return true;
        if (op->op == XR_XIR_CHANNEL_CLOSE &&
            xr_lir_channel_endpoint(lower_type(c, xr_xir_operand_type(f, op->args[0])))) return true;
    }
    if (!cleanup_body && lower_cleanup_channel_send(c,f,block,op)) return true;
    if (lexical_defer &&
        (op->op==XR_XIR_TIMER_AFTER_MS || xr_lir_checked_sleep_wrapper(c->source,op))) return true;
    if (cleanup_body) {
        if (f->blocks[block].frontier) return false;
        if (op == lower_pipe_cleanup_call(c, c->function)) return true;
        /* A join raises its body's panic as an await raises its task's. */
        if (direct_spawn || op->op == XR_XIR_TASK_AWAIT || op->op == XR_XIR_TASK_AWAIT_RESULT ||
            op->op == XR_XIR_THREAD_JOIN) return true;
        if (op->op == XR_XIR_INVOKE_RESULT)
            return lower_invoke_origin(c, f, block, op, false) != NULL;
        return false;
    }
    switch (op->op) {
    case XR_XIR_INVOKE:
        return lower_invoke_contract(c, f, op);
    case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_DISCARD:
        return lower_invoke_origin(c, f, block, op, false) != NULL;
    case XR_XIR_INVOKE_ERROR:
        return lower_invoke_origin(c, f, block, op, true) != NULL;
    case XR_XIR_ENUM_NEW: case XR_XIR_ERROR_ERASE:
        return lower_catch_type(c,f,f->parameter_count+(uint32_t)(op-f->instructions))!=XR_XIR_UNIT ||
            (op->op==XR_XIR_ENUM_NEW && lower_is_scalar_error_enum(c,op->type));
    /* A catch inside the active scope keeps control in that scope. Merging a
     * caught error that owns nothing, and testing or narrowing it, is a tag
     * comparison with no panic port, so no landing is needed. */
    case XR_XIR_PHI:
        return lower_is_scalar_error_enum(c,lower_catch_type(c,f,f->parameter_count+(uint32_t)(op-f->instructions)));
    case XR_XIR_ERROR_IS:
        return lower_is_scalar_error_enum(c,lower_catch_type(c,f,op->args[0]));
    case XR_XIR_ERROR_NARROW:
        return lower_is_scalar_error_enum(c,op->type) && lower_catch_type(c,f,op->args[0])==op->type;
    /* Reading the tag or a payload field of such an error is an in-place
     * scalar read with no panic port. */
    case XR_XIR_ENUM_TAG: case XR_XIR_ENUM_GET:
        if (xr_xir_nominal_native_recv(c->source->types, xr_xir_operand_type(f, op->args[0]), XR_XIR_STRING))
            return true;
        return lower_cleanup_scalar(op->type) && lower_is_scalar_error_enum(c,xr_xir_operand_type(f,op->args[0]));
    case XR_XIR_THROW: case XR_XIR_PANIC_ERROR: case XR_XIR_CLEANUP_ERROR: {
        if (op->op==XR_XIR_CLEANUP_ERROR && lower_catch_local_cleanup_exit(c,f,block,op))
            return true;
        const XrXirInstruction *marker = &f->instructions[f->blocks[block].first];
        return marker->op == XR_XIR_INVOKE_ERROR && lower_invoke_origin(c, f, block, marker, true) != NULL;
    }
    default:
        return false;
    }
}

/* Outside every recovery boundary a panic ends the program where it
 * happens, so an operation that can only panic needs no landing under an
 * active cleanup. Exits, business errors and suspension keep their cleanup
 * shapes: they still run the cleanups. */
static bool lower_fast_cleanup_operation(const Lower *c, const XrXirInstruction *op) {
    if (!lower_source_fast(c, c->function)) return false;
    switch (op->op) {
    case XR_XIR_INVOKE: case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_DISCARD: case XR_XIR_INVOKE_ERROR:
    case XR_XIR_THROW: case XR_XIR_PANIC_ERROR: case XR_XIR_RETURN:
    case XR_XIR_CLEANUP_ERROR: case XR_XIR_CLEANUP_LEAVE: case XR_XIR_CLEANUP_REGISTER:
        return false;
    default:
        break;
    }
    XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
    return xr_xir_compile_specialization_suspend(c->request->closed, c->function, &suspend) == XR_XIR_OK &&
        suspend == XR_XIR_EFFECT_NONE;
}

static bool lower_call_target_valid(Lower *c, uint32_t callee, bool invoke, bool checked_target) {
    const XrXirDeclarations *d = c->source->declarations;
    uint32_t owner = d->functions[c->function].module;
    uint32_t target = d->functions[callee].module;
    if (c->initializer_owner[callee] != UINT32_MAX)
        return lower_unsupported(c, "call back to module initializer");
    if (owner >= d->module_count || target >= d->module_count ||
        !c->active_modules[target] || (!checked_target && !xr_xir_imports_callee(d,owner,&d->functions[callee])))
        return lower_unsupported(c, "module call authority");
    if (!invoke && !lower_empty_error(c->source->functions[callee].error_type))
        return lower_unsupported(c,"error-capable CALL without INVOKE");
    return true;
}

static bool lower_direct_call_valid(Lower *c, uint32_t callee, bool invoke) {
    bool authorized = false;
    const XrXirDeclarations *declarations = c->source->declarations;
    if (!xr_xir_imports_callee(declarations, declarations->functions[c->function].module,
            &declarations->functions[callee])) {
        const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
        XrXirStatus status = xir_nominal_requirement_call_authorized(context,c->source,
            c->function,c->instruction,callee,&authorized);
        if (status == XR_XIR_OUT_OF_MEMORY) {
            lower_error(c,XR_LIR_OUT_OF_MEMORY,"cannot allocate requirement call proof");
            return false;
        }
        if (status != XR_XIR_OK) return lower_unsupported(c,"requirement call provenance");
        if (!authorized && xir_json_record_call_authorized(c->source,c->function,c->instruction,callee,&authorized) != XR_XIR_OK)
            return lower_unsupported(c,"JSON record call provenance");
    }
    return lower_call_target_valid(c,callee,invoke,authorized);
}

static bool lower_admit_json_encoder(Lower *c, XrXirType type, unsigned depth);
static bool lower_buffer_scoped_admit(Lower *, const XrXirFunction *, const XrXirInstruction *);

/* Checked certifies the direct receiver-to-storage return. Keep its natural
 * Slice in the caller's ownership plan instead of a second return keeper. */
static const XrXirBorrowReturn *lower_buffer_receiver_call(const Lower *c, const XrXirFunction *f,
    const XrXirInstruction *op, uint32_t callable, uint32_t *receiver) {
    uint32_t target;
    if (op->op == XR_XIR_CALL) {
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            op->args[1] != 1 || op->args[0] >= f->operand_count)
            return NULL;
        target = (uint32_t)op->immediate;
        *receiver = f->operands[op->args[0]];
    } else if (op->op == XR_XIR_CALL_INDIRECT) {
        const LowerClassCall *method = lower_class_call(c, c->function, (uint32_t)(op - f->instructions));
        if (!method || method->override_count || op->args[1]) return NULL;
        target = method->callee - 1;
        *receiver = method->receiver;
    } else return NULL;
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(c->request->closed);
    const XrXirBorrowReturn *row = xir_borrow_return_find(construction, target);
    if (!row || row->native_callable != callable || row->receiver || row->field)
        return NULL;
    XrXirType type = xr_xir_operand_type(f, *receiver);
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return xir_mem_buffer_type(c->source->types, type) && node->nominal.declaration == row->nominal &&
        op->type == c->source->functions[target].result ? row : NULL;
}

static bool lower_buffer_bytes_admit(Lower *c, XrXirType receiver, XrXirType result) {
    c->views = c->arrays = true;
    return lower_receive_type(c, receiver) && lower_receive_type(c, XR_XIR_BUFFER_STORAGE) &&
        lower_receive_type(c, result);
}

static XrLirOp lower_buffer_pointer_operation(XrXirOp op) {
    switch (op) {
    case XR_XIR_PTR_READONLY: return XR_LIR_BUFFER_PTR_READONLY;
    case XR_XIR_PTR_OFFSET: return XR_LIR_BUFFER_PTR_OFFSET;
    case XR_XIR_PTR_LOAD: return XR_LIR_BUFFER_PTR_LOAD;
    case XR_XIR_PTR_STORE: return XR_LIR_BUFFER_PTR_STORE;
    case XR_XIR_PTR_COPY: return XR_LIR_BUFFER_PTR_COPY;
    default: return XR_LIR_OP_INVALID;
    }
}

static bool lower_buffer_pointer_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    const uint32_t *arguments = xr_xir_op_uses_operand_table(op->op) ? f->operands + op->args[0] : op->args;
    uint32_t pointers = op->op == XR_XIR_PTR_COPY ? 2u : 1u;
    for (uint32_t n = 0; n < pointers; ++n) {
        XrXirType pointer = xr_xir_operand_type(f, arguments[n]);
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, pointer);
        if (!node || node->element != XR_XIR_U8 || !lower_receive_type(c, pointer))
            return lower_unsupported(c, "byte pointer operation requires its checked u8 type");
    }
    return lower_receive_type(c, op->type);
}

/* A resumable activation can park its owned frame. Keep the concrete
 * environment there when a root-independent local callback may be called
 * after the creator yields. Immutable i64 captures have no borrowed leaves. */
static bool lower_resumable_sendable_environment(const Lower *c, const XrXirInstruction *reference) {
    const XrXirTypeNode *type = xr_xir_type_node(c->source->types, reference->type);
    if (!type || type->kind != XR_XIR_TYPE_CALLABLE || !(type->flags & XR_XIR_CALLABLE_SENDABLE) ||
        (type->flags & XR_XIR_CALLABLE_C_ABI) || lower_hidden_state(c, (uint32_t)reference->immediate))
        return false;
    XrXirEffect effect;
    if (xr_xir_compile_specialization_suspend(c->request->closed, c->function, &effect) != XR_XIR_OK ||
        effect == XR_XIR_EFFECT_NONE) return false;
    const XrXirFunction *body = &c->source->functions[c->function];
    for (uint32_t p = 0; p < reference->args[1]; ++p)
        if (xr_xir_operand_type(body, body->operands[reference->args[0] + p]) != XR_XIR_I64) return false;
    return true;
}

static bool lower_capture_owns_atomic(const Lower *c, const XrXirInstruction *reference) {
    if (reference->immediate < 0 || (uint64_t)reference->immediate >= c->source->function_count) return false;
    const XrXirFunction *target = &c->source->functions[reference->immediate];
    if (reference->args[1] > target->parameter_count) return false;
    /* A managed environment keeps the Atomic alive when the original
     * binding's last use is the closure constructor. */
    for (uint32_t p = 0; p < reference->args[1]; ++p)
        if (lower_type(c, target->parameters[p]) == XR_LIR_ATOMIC_I64) return true;
    return false;
}

/* A direct go already carries the worker and its scalar captures. The
 * unobserved literal's Frame would only duplicate those values. Keep the
 * checked reference itself for lexical, placement and Sendable proofs. */
static bool lower_direct_worker_reference(Lower *c, const XrXirBlock *block,
    const XrXirFunction *f, const XrXirInstruction *op) {
    if (xr_lir_scope_worker_reference(block, f, op)) return true;
    if (op->op != XR_XIR_FUNCTION_REF || op + 1 >= f->instructions + block->first + block->count)
        return false;
    const XrXirInstruction *spawn = op + 1;
    if (!xr_xir_op_is_spawn(spawn->op) || xr_xir_op_is_scoped_spawn(spawn->op) ||
        spawn->immediate != op->immediate || op->args[1] > spawn->args[1] ||
        op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0] ||
        spawn->args[0] > f->operand_count || spawn->args[1] > f->operand_count - spawn->args[0])
        return false;
    for (uint32_t p = 0; p < op->args[1]; ++p) {
        uint32_t capture = f->operands[op->args[0] + p];
        if (capture != f->operands[spawn->args[0] + p] ||
            lir_pod_scalar(lower_type(c, xr_xir_operand_type(f, capture))) >= XR_POD_SCALAR_COUNT)
            return false;
    }
    XirLexicalFunction lexical = {0};
    return xr_xir_compile_lexical_function(c->request->closed, c->function, &lexical) == XR_XIR_OK;
}

/* Cell<Unit> carries no data operand. Keep the checked Cell in XIR and omit
 * its storage only when every use is a direct read or write. Inspect actual
 * operands once per affected function, including captures and phi inputs. */
static bool lower_unit_cell_uses(Lower *c, const XrXirFunction *f) {
    for (uint32_t b = 0; b < f->block_count; ++b) {
        const XrXirBlock *block = &f->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &f->instructions[i];
            uint32_t count = xir_instruction_operand_count(f, op, c->source);
            uint32_t stride = op->op == XR_XIR_PHI ? 2u : 1u;
            bool table = xr_xir_op_uses_operand_table(op->op);
            for (uint32_t a = stride - 1; a < count; a += stride) {
                if (!a && (op->op == XR_XIR_CELL_READ || op->op == XR_XIR_CELL_WRITE)) continue;
                uint32_t value = table ? f->operands[op->args[0] + a] : op->args[a];
                const XrXirInstruction *cell = lower_place_definition(f, value);
                if (!cell || cell->op != XR_XIR_CELL_NEW || !xr_xir_cell_is_unit(c->source->types, cell->type) ||
                    lower_module_cell(c, c->function, value) != UINT32_MAX) continue;
                c->block = b;
                c->instruction = i;
                return lower_unsupported(c, "observable local Unit Cell identity");
            }
        }
    }
    return true;
}

/* The caller has already excluded module storage. Never treat a parameter
 * or a borrowed Cell as a direct local definition. */
static bool lower_unit_cell_access(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_CELL_NEW && op->op != XR_XIR_CELL_READ && op->op != XR_XIR_CELL_WRITE) return false;
    const XrXirInstruction *cell = op->op == XR_XIR_CELL_NEW ? op : lower_place_definition(f, op->args[0]);
    return cell && cell->op == XR_XIR_CELL_NEW && xr_xir_cell_is_unit(c->source->types, cell->type);
}

static bool lower_admit_instruction(Lower *c, const XrXirFunction *f, const XrXirInstruction *op,
    bool *unit_cells_checked) {
    /* A handler's catch; its lowering checks that it starts the handler. */
    if (op->op == XR_XIR_PANIC_CATCH && c->recovery) return true;
    if (lower_buffer_pointer_operation(op->op)) return lower_buffer_pointer_admit(c, f, op);
    if (lower_buffer_scoped_call(c, op)) return lower_buffer_scoped_admit(c, f, op);
    uint32_t buffer_receiver;
    if (lower_buffer_receiver_call(c, f, op, XR_NATIVE_CALLABLE_BUFFER_AS_BYTES, &buffer_receiver))
        return lower_buffer_bytes_admit(c, xr_xir_operand_type(f, buffer_receiver), op->type);
    if (op->op == XR_XIR_JSON_VALUE_INJECT) {
        XrXirType input = xr_xir_operand_type(f, op->args[0]);
        if (xr_xir_json_scalar_array_element(c->source->types, input) != XR_XIR_UNIT ||
            xir_json_composite_array_element(c->source->types, input) != XR_XIR_UNIT ||
            xir_json_record_map_element(c->source->types, input) != XR_XIR_UNIT ||
            xr_xir_json_scalar_map_element(c->source->types, input) != XR_XIR_UNIT ||
            xir_json_nominal_record(c->source->types, input) || xr_xir_type_is_nullable(c->source->types, input) ||
            xr_xir_tuple_signature(c->source->types, input) || xir_json_encoding_union(c->source->types, input))
            return lower_admit_json_encoder(c, input, XIR_JSON_ENCODING_DEPTH);
    }
    if (op->op == XR_XIR_PROTECTED_SLOT_REF)
        return xr_xir_cell_element(c->source->types, op->type) == XR_XIR_I64 &&
            xr_lir_class_storage(c->module, lower_type(c, xr_xir_operand_type(f, op->args[0]))) ==
                XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE;
    if (op->op == XR_XIR_PROTECTED_SLOT_NEW || op->op == XR_XIR_PROTECTED_SLOT_READ) {
        bool create = op->op == XR_XIR_PROTECTED_SLOT_NEW;
        XrXirType input = xr_xir_operand_type(f, op->args[0]);
        XrXirType payload = create ? input : op->type;
        return (payload == XR_XIR_I64 || payload == XR_XIR_STRING || lower_array_element(c, payload) == XR_LIR_I64) &&
            xr_lir_class_storage(c->module, lower_type(c, create ? op->type : input)) ==
                XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE;
    }
    if (op->op == XR_XIR_STRING_RUNES) return lower_iterator_type(c, op->type) == XR_LIR_ITERATOR_RUNE;
    if (op->op == XR_XIR_GENERATOR_NEW || op->op == XR_XIR_GENERATOR_YIELD || lower_iterator_pull(op->op)) return lower_generator_admit(c, f, op);
    if (op->op == XR_XIR_CLASS_METHOD_REF) {
        /* Checked authorized the static slot. A selected override need not be
         * imported by the module that defines the base class. */
        const LowerClassCall *method = lower_class_call(c,c->function,c->instruction + 1);
        if (!method) return lower_unsupported(c,xr_xir_op_name(op->op));
        if (lower_buffer_receiver_call(c, f, op + 1, XR_NATIVE_CALLABLE_BUFFER_AS_BYTES, &buffer_receiver))
            return lower_buffer_bytes_admit(c, xr_xir_operand_type(f, buffer_receiver), op[1].type);
        bool invoke = op[1].op == XR_XIR_INVOKE_INDIRECT;
        if (!lower_receive_type(c,xr_xir_operand_type(f,method->receiver)) ||
            !lower_call_target_valid(c,method->callee - 1,invoke,true) || !lower_mark(c,method->callee - 1)) return false;
        for (uint32_t j = 0; j < method->override_count; ++j)
            if (!lower_call_target_valid(c,method->overrides[j],false,true) || !lower_mark(c,method->overrides[j]))
                return false;
        return true;
    }
    if (op->op == XR_XIR_CLEANUP_REGISTER) return lower_cleanup_admit(c, f, op);
    if (op->op == XR_XIR_CLEANUP_LEAVE) return true;
    if (op->op == XR_XIR_CLEANUP_ERROR)
        return lower_invoke_failure_predecessor(c,f,c->block)!=0 || lower_catch_local_cleanup_exit(c,f,c->block,op) ||
            lower_unsupported(c,xr_xir_op_name(op->op));
    const LowerByteLength *byte_lengths = lower_byte_length_plan(c);
    if (byte_lengths && (byte_lengths[c->instruction].omit || byte_lengths[c->instruction].consumer)) return true;
    if (op->op==XR_XIR_ERROR_ERASE) {
        XrXirType exact=lower_catch_type(c,f,f->parameter_count+c->instruction);
        return exact ? lower_receive_type(c,exact) : lower_unsupported(c,xr_xir_op_name(op->op));
    }
    if (op->op == XR_XIR_ERROR_IS || op->op == XR_XIR_ERROR_NARROW) {
        XrXirType exact = lower_catch_type(c,f,op->args[0]);
        uint32_t variant = 0;
        if (exact == XR_XIR_ERROR) {
            XrXirType target = op->op == XR_XIR_ERROR_IS ? (XrXirType)op->immediate : op->type;
            return (lower_is_reportable_error_enum(c, target) && lower_receive_type(c, target)) ||
                lower_unsupported(c, "nominal error type in a dynamic catch");
        }
        if (exact && lower_is_error_union(c,exact))
            return lower_error_union_member(c,exact,op->op == XR_XIR_ERROR_IS ? (XrXirType)op->immediate : op->type,
                &variant) || lower_unsupported(c,"catch-all over an error union");
        return (exact && exact != XR_XIR_NEVER && (op->op == XR_XIR_ERROR_IS || op->type == exact)) ||
            lower_unsupported(c,xr_xir_op_name(op->op));
    }
    if (op->op == XR_XIR_CELL_TAKE || op->op == XR_XIR_CELL_NEW_TAKE) {
        const XrXirInstruction *take = op;
        if (op->op == XR_XIR_CELL_NEW_TAKE) {
            uint32_t input = op->args[0];
            if (input < f->parameter_count &&
                f->parameters[input] == xr_xir_cell_element(c->source->types, op->type) &&
                xr_xir_declared_parameter_mode(c->source->types, f->parameters[input], f->consume_parameters,
                    f->consume_parameter_count, input) == XR_PARAM_MOVE) {
                XrXirType type = f->parameters[input];
                if (xr_xir_type_is_class(c->source->types, type)) return lower_receive_type(c, type);
                if (lower_local_array_move_type(c, type)) {
                    c->arrays = true;
                    return true;
                }
            }
            take = lower_place_definition(f, input);
            if (!take || take->type != xr_xir_cell_element(c->source->types, op->type))
                return lower_unsupported(c, xr_xir_op_name(op->op));
        }
        if (take->op != XR_XIR_CELL_TAKE)
            return lower_unsupported(c, xr_xir_op_name(op->op));
        if (xr_xir_type_is_class(c->source->types, take->type))
            return lower_receive_type(c, take->type);
        if (!lower_local_array_move_type(c, take->type))
            return lower_unsupported(c, xr_xir_op_name(op->op));
        c->arrays = true;
        return true;
    }
    if (op->op == XR_XIR_SCOPE_JOIN) return true;
    if (xr_xir_op_is_spawn(op->op)) {
        uint32_t first, count;
        if (!xr_xir_direct_argument_range(op, &first, &count)) return lower_unsupported(c, "go argument range");
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            !xr_lir_task_handle(lower_type(c, op->type))) return lower_unsupported(c, "go Task result or error type");
        uint32_t target = (uint32_t)op->immediate;
        const XrXirFunction *worker = &c->source->functions[target];
        bool typed = lower_task_error(c, op->type) != XR_XIR_NEVER;
        if (typed && lower_task_error(c, op->type) != worker->error_type)
            return lower_unsupported(c,"go Task result or error type");
        if (!worker->block_count ||
            worker->result != xr_xir_task_element(c->source->types, op->type) ||
            worker->parameter_count != count || (!typed && !lower_empty_error(worker->error_type)))
            return lower_unsupported(c, "go requires a verified worker signature");
        if (!c->worker_modes) c->worker_modes = lower_alloc(c, c->source->function_count, 1);
        if (!c->worker_modes) return false;
        if (!c->worker_modes[target]) {
            XrXirEffect suspend;
            if (xr_xir_compile_specialization_suspend(c->request->closed, target, &suspend) != XR_XIR_OK)
                return lower_unsupported(c, "unresolved go worker suspension effect");
            /* An unconstrained Xray callback may park. Only a proved
             * no-suspend body uses the synchronous worker entry. */
            c->worker_modes[target] = 1 + (suspend == XR_XIR_EFFECT_NONE ? XR_LIR_GO_SYNC : XR_LIR_GO_MAY_SUSPEND);
        }
        if (xr_xir_type_is_thread(c->source->types, op->type) && c->worker_modes[target] != 1 + XR_LIR_GO_SYNC)
            return lower_unsupported(c, "sys.Thread.spawn body that may suspend");
        bool has_boolean = false, has_managed = false;
        for (uint32_t a = 0; a < worker->parameter_count; ++a) {
            if (worker->parameters[a] == XR_XIR_I64) continue;
            uint32_t value = f->operands[first + a];
            XrLirType formal = lower_type(c, worker->parameters[a]);
            if (formal == XR_LIR_I1 && xr_xir_operand_type(f, value) == XR_XIR_BOOL) {
                has_boolean = true;
                continue;
            }
            has_managed = true;
            if (xr_lir_channel_byte_array_endpoint(formal))
                return lower_unsupported(c, "go byte-array channel endpoint argument");
            if (xr_lir_task_callable_argument(c->module, formal)) {
                const XrXirTypeNode *shape = xr_xir_type_node(c->source->types, worker->parameters[a]);
                if ((op->op != XR_XIR_GO && op->op != XR_XIR_SCOPED_GO) || !shape ||
                    !(shape->flags & XR_XIR_CALLABLE_SENDABLE) ||
                    xr_xir_operand_type(f, value) != worker->parameters[a])
                    return lower_unsupported(c, "worker callable parameter");
                const XrXirInstruction *origin = lower_place_definition(f, value);
                while (origin && (origin->op == XR_XIR_COPY || origin->op == XR_XIR_FUNCTION_WEAKEN) &&
                    origin->args[0] < value) {
                    value = origin->args[0];
                    origin = lower_place_definition(f, value);
                }
                if (!origin && lower_transferable_formal(c, f, value)) continue;
                if (!origin || origin->op != XR_XIR_FUNCTION_REF || origin->immediate < 0 ||
                    (uint64_t)origin->immediate >= c->source->function_count ||
                    lower_hidden_state(c, (uint32_t)origin->immediate) || origin->args[0] > f->operand_count ||
                    origin->args[1] > f->operand_count - origin->args[0])
                    return lower_unsupported(c, "worker callable environment");
                for (uint32_t capture = 0; capture < origin->args[1]; ++capture) {
                    uint32_t incoming = f->operands[origin->args[0] + capture];
                    if (xr_xir_operand_type(f, incoming) != XR_XIR_I64)
                        return lower_unsupported(c, "worker callable capture type");
                }
                continue;
            }
            if (lower_net_launch_move(c, op, a, lower_place_definition(f, value))) continue;
            /* A direct go retains each Task argument for its worker. */
            bool task = xr_lir_task_handle(formal) &&
                (lower_task_error(c, worker->parameters[a]) == XR_XIR_NEVER || op->op == XR_XIR_GO);
            if (xr_xir_declared_parameter_mode(c->source->types, worker->parameters[a], worker->consume_parameters,
                    worker->consume_parameter_count, a) == XR_PARAM_READ &&
                (xr_lir_channel_endpoint(formal) || formal == XR_LIR_STRING ||
                xr_lir_task_atomic_argument(formal) || task ||
                (lower_net_task_placement(op->op) && lower_net_task_argument(c, worker->parameters[a], formal)) ||
                (xir_task_local_key_type(c->source->types,worker->parameters[a]) && xr_lir_task_key_argument(c->module,formal)) ||
                (xir_context_type(c->source->types,worker->parameters[a]) && xr_lir_context_class(c->module,formal))) &&
                xr_xir_operand_type(f, value) == worker->parameters[a]) continue;
            const XrXirInstruction *argument = lower_place_definition(f, value);
            if (worker->parameter_count != 1 || c->worker_modes[target] != 1 + XR_LIR_GO_SYNC || !argument || argument->op != XR_XIR_COPY ||
                lower_array_element(c, worker->parameters[a]) != XR_LIR_I64 ||
                argument->type != worker->parameters[a])
                return lower_unsupported(c, "go worker argument type");
        }
        if (has_boolean && !has_managed) return lower_unsupported(c, "go worker argument type");
        return lower_direct_call_valid(c, target, typed) && lower_mark(c, target);
    }
    if (op->op == XR_XIR_TASK_AWAIT || op->op == XR_XIR_TASK_AWAIT_RESULT) {
        XrLirType task = lower_type(c,xr_xir_operand_type(f,op->args[0]));
        return xr_lir_task_handle(task) ||
            lower_unsupported(c, "await Task result or error type");
    }
    if (op->op == XR_XIR_THREAD_JOIN || op->op == XR_XIR_THREAD_DONE)
        return (xr_lir_task_handle(lower_type(c, xr_xir_operand_type(f, op->args[0]))) &&
            (op->op == XR_XIR_THREAD_DONE || lower_receive_type(c, op->type))) ||
            lower_unsupported(c, "Thread result type");
    if (op->op == XR_XIR_TASK_TIMEOUT)
        return (lower_timeout_task(c, f, op) && lower_receive_type(c, op->type)) ||
            lower_unsupported(c, "Task.timeout suspension");
    if (op->op == XR_XIR_INVOKE_INDIRECT) {
        if (lower_invoke_method(c, f, op)) {
            if (!lower_receive_type(c, op->type)) return false;
            for (uint32_t a = 0; a < op->args[1]; ++a)
                if (!lower_receive_type(c, xr_xir_operand_type(f, f->operands[op->args[0] + a]))) return false;
            return lower_invoke_contract(c, f, op) || lower_unsupported(c, "checked class Invoke contract");
        }
        const XrXirTypeNode *signature = lower_invoke_callable(c, f, op);
        return (signature && lower_receive_type(c, xr_xir_operand_type(f, (uint32_t)op->immediate)) &&
            lower_invoke_contract(c, f, op)) || lower_unsupported(c, "indirect Invoke contract");
    }
    if (!lower_known(op))
        return lower_unsupported(c, xr_xir_op_name(op->op));
    if (op->op==XR_XIR_PHI && op->type==XR_XIR_ERROR) {
        if (lower_optional_error_join(c,c->block)) return true;
        XrXirType exact = lower_catch_type(c,f,f->parameter_count + c->instruction);
        if (exact && exact != XR_XIR_NEVER) return lower_receive_type(c,exact);
    }
    if (op->op == XR_XIR_INVOKE_RESULT || op->op == XR_XIR_INVOKE_DISCARD || op->op == XR_XIR_INVOKE_ERROR) {
        const XrXirInstruction *origin = lower_invoke_origin(c, f, c->block, op, op->op == XR_XIR_INVOKE_ERROR);
        if (!origin) return lower_unsupported(c, xr_xir_op_name(op->op));
        /* The owner inventory needs the concrete observation before following its match edges. */
        return origin->op != XR_XIR_TASK_AWAIT_RESULT || lower_receive_type(c, op->type);
    }
    if (op->op == XR_XIR_TASK_POLL) return lower_receive_type(c, op->type);
    if (op->op==XR_XIR_THROW && lower_function_error(c,c->function)) {
        XrXirType remainder=lower_catch_remainder(c,f,c->block,op->args[0]);
        XrXirType error=remainder ? remainder : lower_error_operand(c,f,op->args[0]);
        if (lower_error_reaches(c,error,c->function)) return true;
    }
    /* A narrower exit needs a proved member on the rejection edge. */
    if (op->op==XR_XIR_THROW && lower_is_error_union(c,lower_error_operand(c,f,op->args[0])))
        return lower_unsupported(c,"rethrow of a partly caught error union");
    if (op->op==XR_XIR_PANIC_ERROR || op->op==XR_XIR_THROW) {
        const XrXirInstruction *marker=&f->instructions[f->blocks[c->block].first];
        return (marker->op==XR_XIR_INVOKE_ERROR && lower_invoke_origin(c,f,c->block,marker,true)) ||
            lower_unsupported(c,xr_xir_op_name(op->op));
    }
    const XrXirTypeNode *view = xr_xir_type_node(c->source->types, op->type);
    if (view && (view->kind == XR_XIR_TYPE_SLICE || view->kind == XR_XIR_TYPE_MUT_SLICE))
        c->views = c->arrays = true;
    if (op->op == XR_XIR_VIEW_CLEANUP)
        for (uint32_t p = 0; p < op->args[1]; ++p)
            if (!lower_byte_length_elided_view(byte_lengths, f, f->operands[op->args[0] + p]))
                c->views = c->arrays = true;
    if (op->op == XR_XIR_SLOT_LOAD || op->op == XR_XIR_SLOT_INIT ||
        op->op == XR_XIR_SLOT_PLACE) {
        const XrXirDeclarations *d = c->source->declarations;
        if (op->immediate < 0 || (uint64_t)op->immediate >= d->slot_count ||
            !c->state_slots || (c->state_slots[op->immediate] == UINT32_MAX &&
                !(c->script_locals && c->script_locals[op->immediate])))
            return lower_unsupported(c, "module slot ordinal");
        const XrXirSlot *slot = &d->slots[op->immediate];
        uint32_t reader = d->functions[c->function].module;
        if (op->op != XR_XIR_SLOT_INIT) {
            if (op->type != slot->type || !xr_xir_module_imports(d, reader, slot->module))
                return lower_unsupported(c, "module slot read authority");
        } else if (c->initializer_owner[c->function] != slot->module)
            return lower_unsupported(c, "module slot publication authority");
        return true;
    }
    XrXirType payload = op->op == XR_XIR_CELL_NEW ?
        xr_xir_cell_element(c->source->types, op->type) : op->type;
    if (!lower_receive_type(c, payload)) return false;
    if (op->op == XR_XIR_CELL_NEW && lower_local_map_type(c, payload) &&
        !lower_receive_type(c, op->type)) return false;
    if (lower_array_element(c, op->type) || lower_type(c, op->type) == XR_LIR_ARRAY_CELL)
        c->arrays = true;
    if (op->op == XR_XIR_ARRAY_CAPACITY) {
        XrLirType element = lower_array_element(c, xr_xir_operand_type(f, op->args[0]));
        if (xr_lir_inline_array_ordinal(c->module, element))
            c->module->types[element - XR_LIR_TYPE_COUNT].needs_inline_capacity = true;
    }
    c->maps |= lower_map_type(c, payload) || lower_string_map_type(c, payload) ||
        lower_bool_map_type(c, payload) || lower_f64_map_type(c, payload);
    if (op->op == XR_XIR_OBJECT_PLACE)
        return xr_xir_type_is_class(c->source->types,op->type) || lower_unsupported(c,"OBJECT_PLACE");
    if (op->op == XR_XIR_CELL_PROJECT)
        return lower_class_i64_projection(c, f, op, NULL) || lower_unsupported(c, "unsupported field reference projection");
    if (op->op == XR_XIR_FIELD_PLACE || op->op == XR_XIR_CLASS_SET) {
        if (op->op == XR_XIR_FIELD_PLACE && lower_record_field_place(c, f, op)) return true;
        const XrXirInstruction *intermediate = NULL;
        const XrXirInstruction *root = op->op == XR_XIR_FIELD_PLACE ?
            lower_class_place_root(f, f->parameter_count + (uint32_t)(op - f->instructions), &intermediate) : NULL;
        XrXirType type = root ? root->type : op->op == XR_XIR_CLASS_SET ?
            xr_xir_operand_type(f, op->args[0]) : XR_XIR_UNIT;
        if (intermediate) {
            if (!lower_class_reference_place(c, type, intermediate))
                return lower_unsupported(c, "class place without a writable identity field");
            type = intermediate->type;
            if (!lower_array_element(c, op->type))
                return lower_unsupported(c, "nested class place without an Array field");
        } else if (root && lower_class_reference_place(c, type, op)) {
            return true;
        } else if (root && op->type == XR_XIR_I64 && lower_writable_class_field(c, type, (uint64_t)op->immediate, true)) {
            return true;
        }
        return lower_class_reference_clear(c, f, op) ||
            lower_writable_class_field(c,type,(uint64_t)op->immediate,op->op == XR_XIR_CLASS_SET) ||
            lower_unsupported(c,xr_xir_op_name(op->op));
    }
    if (op->op == XR_XIR_CELL_PLACE || op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE) {
        if (op->op == XR_XIR_CELL_PLACE ? lower_record_place(c, f, op) :
            lower_record_field_place(c, f, lower_place_definition(f, op->args[0])) != NULL) return true;
        XrXirType type = op->op == XR_XIR_PLACE_WRITE ? xr_xir_operand_type(f, op->args[0]) : op->type;
        if (!lower_array_element(c, type) && !xr_lir_map_value_type(c->module, lower_type(c, type)) && !lower_set_type(c,type)) return lower_unsupported(c, "non-container place");
        return true;
    }
    if (op->op == XR_XIR_CELL_STRING_APPEND) {
        c->string_appends = true;
        if (op->immediate && !lower_widen_for_text(xr_xir_operand_type(f, op->args[1]))) {
            XrLirType type = lower_type(c, xr_xir_operand_type(f, op->args[1]));
            if (type != XR_LIR_I64 && type != XR_LIR_F64 && !xr_lir_display_type(c->module, type))
                return lower_unsupported(c, "String append scalar payload");
            c->displays |= type != XR_LIR_I64 && type != XR_LIR_F64;
        }
        return true;
    }
    if (op->op == XR_XIR_CONCAT_STRING) c->string_appends = true;
    if (op->op == XR_XIR_CONST_STRING)
        return lower_literal_valid(c, f, (uint32_t)(op - f->instructions));
    if (op->op == XR_XIR_RANGE_CHECK) {
        c->ranges = true;
        return true;
    }
    if (op->op == XR_XIR_TO_STRING &&
        lower_map_type(c, xr_xir_operand_type(f, op->args[0]))) {
        c->maps = true;
        return true;
    }
    if (op->op == XR_XIR_TO_STRING && lower_set_type(c, xr_xir_operand_type(f, op->args[0])))
        return true;
    if (op->op == XR_XIR_TO_STRING &&
        xr_lir_display_type(c->module, lower_type(c, xr_xir_operand_type(f, op->args[0]))))
        c->displays = true;
    if (op->op == XR_XIR_TO_STRING &&
        !xr_lir_display_type(c->module, lower_type(c, xr_xir_operand_type(f, op->args[0]))) && xr_xir_operand_type(f, op->args[0]) != XR_XIR_I64 &&
        !lower_widen_for_text(xr_xir_operand_type(f, op->args[0])) &&
        xr_xir_operand_type(f, op->args[0]) != XR_XIR_F64 &&
        xr_xir_operand_type(f, op->args[0]) != XR_XIR_RUNE &&
        xr_xir_operand_type(f, op->args[0]) != XR_XIR_STRING &&
        !lower_array_element(c, xr_xir_operand_type(f, op->args[0])))
        return lower_unsupported(c, "String conversion for this operand type");
    if (op->op == XR_XIR_CONVERT_NUMBER) {
        XrXirType source = xr_xir_operand_type(f, op->args[0]);
        XrLirType from = lower_type(c, source);
        XrLirType to = lower_type(c, op->type);
        bool from_integer = from >= XR_LIR_I8 && from <= XR_LIR_U64;
        bool to_integer = to >= XR_LIR_I8 && to <= XR_LIR_U64;
        if (!(from_integer && (to_integer || to == XR_LIR_F32 || to == XR_LIR_F64)) &&
            !(from == XR_LIR_F32 && (to == XR_LIR_I64 || to == XR_LIR_F64)) &&
            !(from == XR_LIR_F64 && (to == XR_LIR_I64 || to == XR_LIR_F32 || to == XR_LIR_F64))) {
            if ((source != XR_XIR_U32 && lower_narrow_scalar(source)) ||
                (op->type != XR_XIR_U32 && lower_narrow_scalar(op->type)))
                return lower_unsupported(c, "numeric conversion involving a narrow scalar");
            return lower_unsupported(c, "numeric conversion between these exact types");
        }
    }
    if (op->op == XR_XIR_CLOCK_NANOS) {
        if (op->immediate < 1 || op->immediate > 3)
            return lower_unsupported(c, "clock kind");
        c->clock_kinds |= (uint8_t)(1u << (op->immediate - 1));
        return true;
    }
    if (op->op == XR_XIR_UTC_OFFSET_AT) {
        c->clock_kinds |= 8u;
        return true;
    }
    if (op->op == XR_XIR_ENUM_GET && op->type == XR_XIR_ERROR) {
        XrXirType error = lower_task_result_error(c, f, op);
        return (error && lower_receive_type(c, xr_xir_operand_type(f, op->args[0])) && lower_receive_type(c, error)) ||
            lower_unsupported(c, "TaskResult error read other than a fieldless error enum");
    }
    if (op->op == XR_XIR_CELL_NEW) {
        if (!xr_xir_type_is_cell(c->source->types, op->type))
            return lower_unsupported(c, "non-scalar Cell");
        if (lower_type(c, payload) <= XR_LIR_UNIT && lower_module_cell(c, c->function,
            f->parameter_count + (uint32_t)(op - f->instructions)) == UINT32_MAX) {
            if (payload != XR_XIR_UNIT) return lower_unsupported(c, "non-scalar Cell");
            if (!*unit_cells_checked && !lower_unit_cell_uses(c, f)) return false;
            *unit_cells_checked = true;
        }
    } else if (!lower_type(c, op->type))
        return lower_unsupported(c, xr_xir_op_name(op->op));
    if (op->op == XR_XIR_FUNCTION_REF) {
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count)
            return lower_unsupported(c, "unresolved function reference");
        XirClosureStorage placement = XIR_CLOSURE_UNRESOLVED;
        if (xr_xir_compile_closure_placement(c->request->closed, c->function,
            f->parameter_count + (uint32_t)(op - f->instructions), &placement) != XR_XIR_OK ||
            placement == XIR_CLOSURE_UNRESOLVED)
            return lower_unsupported(c, "unresolved function environment placement");
        uint32_t callee = (uint32_t)op->immediate;
        if (op->args[1] && placement != XIR_CLOSURE_FRAME && placement != XIR_CLOSURE_OWNED)
            return lower_unsupported(c, "function environment storage is not executable");
        if (op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
            return lower_unsupported(c, "function capture operand range");
        const XrXirFunction *target = &c->source->functions[callee];
        bool owned = placement == XIR_CLOSURE_OWNED || lower_capture_owns_atomic(c, op) ||
            lower_resumable_sendable_environment(c, op);
        /* Borrow State only for the ordinary activation. Checked suspension
         * facts include the actual callbacks at calls in the creator. */
        if (lower_hidden_state(c, callee) && !lower_empty_error(target->error_type)) {
            XrXirEffect owner_suspend, target_suspend;
            if (owned || placement != XIR_CLOSURE_FRAME ||
                xr_xir_compile_specialization_suspend(c->request->closed, c->function, &owner_suspend) != XR_XIR_OK ||
                xr_xir_compile_specialization_suspend(c->request->closed, callee, &target_suspend) != XR_XIR_OK ||
                owner_suspend != XR_XIR_EFFECT_NONE || target_suspend != XR_XIR_EFFECT_NONE)
                return lower_unsupported(c, "throwing State callback needs a verified synchronous frame");
        }
        for (uint32_t p = 0; p < op->args[1]; ++p) {
            XrLirType type = lower_type(c, target->parameters[p]);
            XrLirCallableType captured;
            if (owned &&
                (xr_lir_callable_type_view(c->module, type, &captured) == XR_LIR_OK ||
                    (target->parameters[p] == XR_XIR_JSON_VALUE && xr_lir_json_scalar_type(c->module, type))))
                continue;
            if (type == XR_LIR_I64_CELL || type == XR_LIR_MAP_STRING_I64_CELL) c->scalar_bindings = true;
            if (type != XR_LIR_I1 && type != XR_LIR_I64 && type != XR_LIR_U8 &&
                type != XR_LIR_U64 && type != XR_LIR_F64 && type != XR_LIR_I64_CELL &&
                type != XR_LIR_MAP_STRING_I64_CELL &&
                !(owned && (type == XR_LIR_MAP_STRING_I64 || type == XR_LIR_ATOMIC_I64 || type == XR_LIR_STRING)))
                return lower_unsupported(c, "FUNCTION_REF captured physical binding transport");
        }
        XrLirType type = lower_type(c, op->type);
        if (!c->closure_types) {
            c->closure_types = lower_alloc(c, c->source->function_count, sizeof(*c->closure_types));
            if (!c->closure_types) return false;
        }
        if (c->closure_types[callee] && c->closure_types[callee] != type) {
            if (xr_lir_callable_accepts(c->module, c->closure_types[callee], type))
                c->closure_types[callee] = type;
            else if (!xr_lir_callable_accepts(c->module, type, c->closure_types[callee]))
                return lower_unsupported(c, "function reference signature conversion");
        } else c->closure_types[callee] = type;
        return lower_mark(c, callee);
    }
    if (op->op == XR_XIR_FUNCTION_WEAKEN) {
        if (!lower_receive_type(c, xr_xir_operand_type(f, op->args[0]))) return false;
        if (!xr_lir_callable_accepts(c->module, lower_type(c, op->type), lower_type(c, xr_xir_operand_type(f, op->args[0]))))
            return lower_unsupported(c, "function reference signature conversion");
    }
    if ((op->op == XR_XIR_DIV_INT || op->op == XR_XIR_REM_INT) && op->type != XR_XIR_I64) {
        uint32_t width = xr_xir_integer_bits(op->type);
        if (!width || width >= 64)
            return lower_unsupported(c, xr_xir_op_name(op->op));
        /* The guarded cleanup edge still requires an original i64 divisor. */
        if (f->blocks[c->block].frontier || c->source->declarations->functions[c->function].cleanup_owner)
            return lower_unsupported(c, "operation needs a panic landing with active cleanup");
    }
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) {
        if (op->op == XR_XIR_INVOKE && !lower_invoke_contract(c,f,op))
            return lower_unsupported(c,xr_xir_op_name(op->op));
        if (op->immediate < 0 || (uint64_t) op->immediate >= c->source->function_count)
            return lower_unsupported(c, "unresolved direct call");
        uint32_t callee = (uint32_t)op->immediate;
        if (lower_task_aggregate(c,op))
            return op->args[1] == 1 && lower_receive_type(c,c->source->functions[callee].parameters[0]);
        if (!lower_direct_call_valid(c,callee,op->op == XR_XIR_INVOKE)) return false;
        uint32_t once = lower_once_call(c, op);
        if (once) {
            const bool acquire = once == XR_NATIVE_CALLABLE_SYS_ONCE_ACQUIRE;
            if (op->args[1] != (acquire ? 1u : 0u) ||
                (acquire && op->args[0] >= f->operand_count))
                return lower_unsupported(c, "Sys Once call argument shape");
            return lower_receive_type(c, acquire ? c->source->functions[callee].parameters[0] : op->type);
        }
        uint32_t net_wait = lower_net_wait_call(c, op);
        if (net_wait) {
            const bool server = net_wait == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT;
            const bool handshake = server || net_wait == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE;
            const bool into = xir_net_read_into(net_wait);
            const bool read = xir_net_owned_read(net_wait);
            const bool datagram = xir_net_udp_send(net_wait);
            const bool write = xir_net_write(net_wait) || datagram;
#if !defined(XR_PRODUCT_NET_TLS)
            if (handshake || net_wait == XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED)
                return lower_unsupported(c, handshake ? "TLS handshake provider linkage" : "TLS read provider linkage");
#endif
            const XrXirTypeNode *wrapper = xr_xir_type_node(c->source->types,
                c->source->functions[callee].parameters[server ? 1 : 0]);
            const uint32_t count = datagram ? 5u : server ? 3u : handshake ? 4u : read || into ? 3u : write ? 2u : 1u;
            if (op->args[1] != count || op->args[0] > f->operand_count ||
                count > f->operand_count - op->args[0] || !wrapper)
                return lower_unsupported(c, "Net wait call argument shape");
            if (into) {
                const uint32_t buffer = f->operands[op->args[0] + 1];
                if (buffer < f->parameter_count || f->instructions[buffer - f->parameter_count].op != XR_XIR_CELL_NEW)
                    return lower_unsupported(c, "Net readInto requires a caller-owned local Array<u8> binding");
            }
            LowerUdpWrapper forwarding;
            if (net_wait == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE && lower_udp_receive_wrapper(c, callee, &forwarding) &&
                (!lower_mark(c, forwarding.deadline) || !lower_mark(c, forwarding.result))) return false;
            if (handshake || read || write || into) c->arrays = true;
            if (write && !lower_receive_type(c, c->source->functions[callee].parameters[1])) return false;
            return lower_receive_type(c, wrapper->nominal.fields[0]) && lower_receive_type(c, op->type);
        }
        if (op->op == XR_XIR_CALL && xir_lossy_utf8_callable(c->source, callee)) {
            if (op->args[1] != 1 || op->args[0] >= f->operand_count)
                return lower_unsupported(c, "lossy UTF-8 call argument shape");
            c->views = c->lossy_utf8 = true;
            return lower_receive_type(c, c->source->functions[callee].parameters[0]);
        }
        return lower_mark(c,callee);
    }
    if (op->op == XR_XIR_PRINT) {
        if (!op->args[1]) return lower_unsupported(c, "print without an argument");
        if (op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
            return lower_unsupported(c, "print argument range");
        for (uint32_t a = 0; a < op->args[1]; ++a) {
            XrXirType type = xr_xir_operand_type(f, f->operands[op->args[0] + a]);
            if (!lower_receive_type(c, type)) return false;
            if (lower_print_direct(type) || lower_widen_for_text(type)) continue;
            if (!xr_lir_display_type(c->module, lower_type(c, type)))
                return lower_unsupported(c, "print of a value without display text");
            c->displays = true;
        }
    }
    return true;
}

static uint32_t lower_host_path_count(uint32_t callable, XrNativeHostShape shape) {
    switch (shape) {
    case XR_NATIVE_HOST_PATH_BOOL: case XR_NATIVE_HOST_FILE_OPEN_WRITE:
    case XR_NATIVE_HOST_FILE_OPEN_READ: case XR_NATIVE_HOST_FILE_STAT:
    case XR_NATIVE_HOST_CWD_CHANGE: case XR_NATIVE_HOST_FILE_MODE_CHANGE: return 1;
    case XR_NATIVE_HOST_PATH_PAIR_BOOL: return 2;
    case XR_NATIVE_HOST_DIRECTORY: return callable == XR_NATIVE_CALLABLE_IO_DIR_OPEN ? 1u : 0u;
    /* Only the two path queries consume a Path argument; the exclusive
     * creations take the caller's plain text root. */
    case XR_NATIVE_HOST_TEXT_RESULT:
        return callable == XR_NATIVE_CALLABLE_IO_READLINK ||
            callable == XR_NATIVE_CALLABLE_IO_REALPATH ? 1u : 0u;
    default: return 0;
    }
}

static uint32_t lower_os_query(const Lower *c, uint32_t function) {
    const XrXirModule *source = c->source;
    const XrXirFunction *body = &source->functions[function];
    uint32_t id = source->declarations->functions[function].native_callable;
    if (body->block_count || (id != XR_NATIVE_CALLABLE_OS_PLATFORM &&
        id != XR_NATIVE_CALLABLE_OS_ARCH && id != XR_NATIVE_CALLABLE_OS_CPU_COUNT)) return 0;
    return xir_os_native_signature(id, source->types, body->parameters, body->parameter_count,
               body->result, body->error_type) &&
        xir_os_native_scope(source->declarations, function, source->function_count) ? id : 0;
}

static XrLirExternKind lower_host_external(const Lower *c, uint32_t function) {
    uint32_t id = c->source->declarations->functions[function].native_callable;
    if (!(id == XR_NATIVE_CALLABLE_SYS_THREAD_YIELD || id == XR_NATIVE_CALLABLE_OS_TOTAL_MEMORY ||
        id == XR_NATIVE_CALLABLE_OS_FREE_MEMORY || id == XR_NATIVE_CALLABLE_OS_UPTIME ||
        id == XR_NATIVE_CALLABLE_OS_GETPID || id == XR_NATIVE_CALLABLE_OS_PPID || xir_runtime_native_id(id)) ||
        xir_native_callable_verify(c->source, function) != XR_XIR_OK) return XR_LIR_EXTERN_NONE;
    switch (id) {
    case XR_NATIVE_CALLABLE_OS_TOTAL_MEMORY: return XR_LIR_EXTERN_OS_TOTAL_MEMORY;
    case XR_NATIVE_CALLABLE_OS_FREE_MEMORY: return XR_LIR_EXTERN_OS_FREE_MEMORY;
    case XR_NATIVE_CALLABLE_OS_GETPID: return XR_LIR_EXTERN_OS_GETPID;
    case XR_NATIVE_CALLABLE_OS_PPID: return XR_LIR_EXTERN_OS_PPID;
    case XR_NATIVE_CALLABLE_OS_UPTIME: return XR_LIR_EXTERN_OS_UPTIME;
    case XR_NATIVE_CALLABLE_SYS_THREAD_YIELD: return XR_LIR_EXTERN_SYS_THREAD_YIELD;
    case XR_NATIVE_CALLABLE_RUNTIME_FINALIZER_COUNT: return XR_LIR_EXTERN_RUNTIME_FINALIZER_COUNT;
    case XR_NATIVE_CALLABLE_RUNTIME_LIVE_BYTES: return XR_LIR_EXTERN_RUNTIME_LIVE_BYTES;
    case XR_NATIVE_CALLABLE_RUNTIME_LIVE_OBJECTS: return XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS;
    case XR_NATIVE_CALLABLE_RUNTIME_SHARED_LIVE_BYTES: return XR_LIR_EXTERN_RUNTIME_SHARED_BYTES;
    default: return XR_LIR_EXTERN_NONE;
    }
}

static XrNativeHostShape lower_host_abi(const Lower *c, uint32_t function, uint32_t fields[2]) {
    const XrXirModule *source = c->source;
    const XrXirFunction *body = &source->functions[function];
    uint32_t id = source->declarations->functions[function].native_callable;
    XrNativeHostShape shape = xr_native_host_shape(id);
    if (body->block_count || shape == XR_NATIVE_HOST_NONE) return XR_NATIVE_HOST_NONE;
    if (shape == XR_NATIVE_HOST_PROCESS_EXIT || shape == XR_NATIVE_HOST_IDENTITY_QUERY ||
        shape == XR_NATIVE_HOST_LOAD_AVERAGE || shape == XR_NATIVE_HOST_PROCESS_SIGNAL ||
        shape == XR_NATIVE_HOST_EXEC_SHELL_SPAWN || shape == XR_NATIVE_HOST_PROCESS_TRY_WAIT ||
        shape == XR_NATIVE_HOST_PROCESS_SPAWN ||
        shape == XR_NATIVE_HOST_ENVIRONMENT_EDIT || shape == XR_NATIVE_HOST_ENVIRONMENT_SNAPSHOT ||
        shape == XR_NATIVE_HOST_PIPE_OPEN || shape == XR_NATIVE_HOST_PIPE_CLOSE ||
        shape == XR_NATIVE_HOST_PIPE_READ || shape == XR_NATIVE_HOST_PIPE_WRITE)
        return xir_native_callable_verify(source, function) == XR_XIR_OK ? shape : XR_NATIVE_HOST_NONE;
    if (shape == XR_NATIVE_HOST_OPTIONAL_STRING_QUERY || shape == XR_NATIVE_HOST_OWNED_STRING_QUERY) {
        bool qualified = xir_os_native_signature(id, source->types, body->parameters, body->parameter_count,
            body->result, body->error_type) && xir_os_native_scope(source->declarations, function, source->function_count);
        return qualified ? shape : XR_NATIVE_HOST_NONE;
    }
    if (!xir_io_native_signature(id, source->types, body->parameters, body->parameter_count,
            body->result, body->error_type)) return XR_NATIVE_HOST_NONE;
    uint32_t paths = lower_host_path_count(id, shape);
    if (!paths)
        return xir_io_native_module_scope(source->declarations, function, source->function_count) ?
            shape : XR_NATIVE_HOST_NONE;
    if (paths > body->parameter_count) return XR_NATIVE_HOST_NONE;
    for (uint32_t p = 0; p < paths; ++p)
        if (!xir_io_native_scope(source->declarations, source->types, function, source->function_count,
            body->parameters[p], &fields[p])) return XR_NATIVE_HOST_NONE;
    return shape;
}

static XrLirOp lower_inline_host_operation(uint32_t callable) {
    switch (xr_native_host_shape(callable)) {
    case XR_NATIVE_HOST_FILE_OPEN_READ: return XR_LIR_HOST_PATH_CLASS;
    case XR_NATIVE_HOST_FILE_OPEN_WRITE: return XR_LIR_HOST_FILE_OPEN_WRITE;
    case XR_NATIVE_HOST_FILE_READ: return XR_LIR_HOST_FILE_READ;
    case XR_NATIVE_HOST_DIRECTORY:
        /* Keep the Path projection in the open body. A checked directory
         * loop admits its Path formal only before handle registration. */
        return callable == XR_NATIVE_CALLABLE_IO_DIR_OPEN ? XR_LIR_OP_COUNT : XR_LIR_HOST_DIRECTORY;
    case XR_NATIVE_HOST_IDENTITY_QUERY: return XR_LIR_HOST_IDENTITY_QUERY;
    case XR_NATIVE_HOST_LOAD_AVERAGE: return XR_LIR_HOST_LOAD_AVERAGE;
    case XR_NATIVE_HOST_PROCESS_SIGNAL: return XR_LIR_HOST_PROCESS_SIGNAL;
    case XR_NATIVE_HOST_EXEC_SHELL_SPAWN: return XR_LIR_HOST_EXEC_SHELL_SPAWN;
    case XR_NATIVE_HOST_PROCESS_TRY_WAIT: return XR_LIR_HOST_PROCESS_TRY_WAIT;
    case XR_NATIVE_HOST_PROCESS_SPAWN: return XR_LIR_HOST_PROCESS_SPAWN;
    case XR_NATIVE_HOST_ENVIRONMENT_EDIT: return XR_LIR_HOST_ENVIRONMENT_EDIT;
    case XR_NATIVE_HOST_ENVIRONMENT_SNAPSHOT: return XR_LIR_HOST_ENVIRONMENT_SNAPSHOT;
    case XR_NATIVE_HOST_CWD_CHANGE: return XR_LIR_HOST_CHDIR;
    case XR_NATIVE_HOST_FILE_MODE_CHANGE: return XR_LIR_HOST_CHMOD;
    case XR_NATIVE_HOST_PIPE_OPEN: return XR_LIR_HOST_PIPE_OPEN;
    case XR_NATIVE_HOST_PIPE_CLOSE:
        return callable == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE || callable == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_CLOSE_WRITE ?
            XR_LIR_HOST_PIPE_CLOSE : XR_LIR_OP_COUNT;
    case XR_NATIVE_HOST_FILE_WRITE_BYTES: case XR_NATIVE_HOST_FILE_WRITE_STRING:
        return XR_LIR_HOST_FILE_WRITE;
    default: return XR_LIR_OP_COUNT;
    }
}

static bool lower_host_call(Lower *c, XrLirBlock block, const XrLirInstruction *call,
    XrLirValue *arguments, const uint32_t fields[2], uint32_t *paths, XrLirValue *result) {
    if (call->op == XR_LIR_HOST_CHDIR || call->op == XR_LIR_HOST_CHMOD) {
        /* Keep the admitted Path receiver through the shared host boundary. */
        if (*paths != 1 || fields[0] != 0)
            return lower_error(c, XR_LIR_VERIFY_ERROR, "host mutation requires the verified Path field"), false;
        *paths = 0;
        return lower_build(c, xr_lir_emit_value(c->module, block, call, result));
    }
    for (uint32_t p = 0; p < *paths; ++p) {
        XrLirValue path = arguments[p];
        XrLirInstruction read = {.op=XR_LIR_CLASS_FIELD, .type=XR_LIR_STRING,
            .operands=&path, .operand_count=1, .bits=fields[p]};
        if (!lower_build(c, xr_lir_emit_value(c->module, block, &read, &arguments[p]))) return false;
    }
    return lower_build(c, xr_lir_emit_value(c->module, block, call, result));
}

/* Path projections own their Strings. The status edge must immediately
 * follow the call, so retire the forwarded owners in its normal block. */
static bool lower_host_release_paths(Lower *c, XrLirBlock block, XrLirValue *arguments, uint32_t paths) {
    for (uint32_t p = paths; p-- > 0;) {
        XrLirInstruction drop = {.op=XR_LIR_STRING_DROP, .type=XR_LIR_UNIT,
            .operands=&arguments[p], .operand_count=1};
        if (!lower_build(c, xr_lir_emit_effect(c->module, block, &drop))) return false;
    }
    return true;
}

#include "xlir_math_lower.inc.c"

static bool lower_crypto_random_bytes(const Lower *c, uint32_t function) {
    const XrXirModule *source = c->source;
    return !source->functions[function].block_count &&
        source->declarations->functions[function].native_callable == XR_NATIVE_CALLABLE_CRYPTO_FILL_RANDOM &&
        xir_native_callable_verify(source, function) == XR_XIR_OK;
}

static bool lower_crypto_timing_equal(const Lower *c, uint32_t function) {
    const XrXirModule *source = c->source;
    return !source->functions[function].block_count &&
        source->declarations->functions[function].native_callable == XR_NATIVE_CALLABLE_CRYPTO_TIMING_EQUAL &&
        xir_native_callable_verify(source, function) == XR_XIR_OK;
}

static XrLirOp lower_unicode_operation(const Lower *c, uint32_t function) {
    const XrXirModule *source = c->source;
    uint32_t id = source->declarations->functions[function].native_callable;
    if (!xir_unicode_native_id(id) || xir_native_callable_verify(source, function) != XR_XIR_OK)
        return XR_LIR_OP_INVALID;
    return id == XR_NATIVE_CALLABLE_UNICODE_PROPERTY_ID ? XR_LIR_UNICODE_PROPERTY_ID : XR_LIR_UNICODE_HAS_PROPERTY;
}

static uint32_t lower_net_native(const Lower *c, uint32_t function) {
    const XrXirModule *source = c->source;
    uint32_t id = source->declarations->functions[function].native_callable;
    return xir_net_native_id(id) && xir_native_callable_verify(source, function) == XR_XIR_OK ? id : 0;
}

static uint32_t lower_mem_native(const Lower *c, uint32_t function) {
    const XrXirModule *source = c->source;
    uint32_t id = source->declarations->functions[function].native_callable;
    return ((id >= XR_NATIVE_CALLABLE_BUFFER_ALLOCATE && id <= XR_NATIVE_CALLABLE_BUFFER_LENGTH) ||
        id == XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR || id == XR_NATIVE_CALLABLE_BUFFER_RESIZE ||
        id == XR_NATIVE_CALLABLE_MEM_MOVE || id == XR_NATIVE_CALLABLE_MEM_FENCE) &&
        xir_native_callable_verify(source, function) == XR_XIR_OK ? id : 0;
}

static bool lower_buffer_scoped_call(const Lower *c, const XrXirInstruction *op) {
    return op->op == XR_XIR_CALL && op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count &&
        c->source->declarations->functions[op->immediate].native_callable == XR_NATIVE_CALLABLE_BUFFER_SLICE_MUT_BEGIN;
}

static bool lower_buffer_scoped_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    bool accepted = false;
    const XrXirArtifact *artifact = c->request->closed;
    XrXirStatus status = xir_compile_buffer_scoped_site(xr_xir_compile_artifact_context(artifact),
        (XirEffectInput){c->source, xr_xir_compile_artifact_construction(artifact), NULL},
        c->function, c->instruction, &accepted);
    if (status != XR_XIR_OK || !accepted || op->args[1] != 3)
        return lower_unsupported(c, "Buffer window requires a verified callback site");
    const uint32_t *arguments = f->operands + op->args[0];
    const XrXirInstruction *binding = lower_place_definition(f, arguments[2]);
    if (!binding || binding->op != XR_XIR_CELL_NEW || !xir_mem_buffer_ref(c->source->types, binding->type))
        return lower_unsupported(c, "Buffer window requires an actual local mutable Buffer binding");
    c->views = c->arrays = true;
    return lower_receive_type(c, op->type) &&
        lower_receive_type(c, xr_xir_operand_type(f, arguments[0])) &&
        lower_receive_type(c, xr_xir_cell_element(c->source->types, binding->type));
}

static bool lower_timeout_error_types(Lower *, const XrXirFunction *);
static XrLirOp lower_plan_batch(const Lower *c, uint32_t function) {
    static const struct {
        const char *name;
        size_t length;
        XrLirOp operation;
    } declarations[] = {
        {"_runPlanForEach", sizeof("_runPlanForEach") - 1, XR_LIR_PARALLEL_PLAN_RANGE},
        {"_runPlanReduce", sizeof("_runPlanReduce") - 1, XR_LIR_PARALLEL_PLAN_REDUCE},
        {"_runPlanMap", sizeof("_runPlanMap") - 1, XR_LIR_PARALLEL_PLAN_MAP},
        {"_runPlanMapInto", sizeof("_runPlanMapInto") - 1, XR_LIR_PARALLEL_PLAN_MAP_INTO}
    };
    for (size_t i = 0; i < sizeof(declarations) / sizeof(declarations[0]); ++i)
        if (xir_parallel_declaration(c->source, function, declarations[i].name, declarations[i].length, false))
            return declarations[i].operation;
    return XR_LIR_OP_INVALID;
}

static bool lower_admit_function(Lower *c, uint32_t function) {
    c->function = function;
    c->block = 0;
    c->instruction = UINT32_MAX;
    const XrXirFunction *f = &c->source->functions[function];
    XR_DCHECK(c->active[function], "only executable functions enter admission");
    XrLirOp plan_batch = lower_plan_batch(c, function);
    if (plan_batch != XR_LIR_OP_INVALID) {
        const XrXirTypeNode *plan = f->parameter_count ?
            xr_xir_type_node(c->source->types, f->parameters[0]) : NULL;
        if (!plan || plan->kind != XR_XIR_TYPE_NOMINAL || plan->nominal.argument_count != 1 ||
            plan->nominal.arguments[0] != XR_XIR_I64)
            return lower_unsupported(c, "parallel.Plan state type");
        if (plan_batch == XR_LIR_PARALLEL_PLAN_REDUCE && !xr_lir_parallel_reduce_type(lower_type(c, f->result)))
            return lower_unsupported(c, "parallel.Plan.reduce accumulator type");
        if (plan_batch == XR_LIR_PARALLEL_PLAN_MAP && !xr_lir_array_holdable(lower_array_element(c, f->result)))
            return lower_unsupported(c, "parallel.Plan.map result element type");
        if (plan_batch == XR_LIR_PARALLEL_PLAN_MAP_INTO && (f->parameter_count != 6 ||
            !xr_lir_array_holdable(lower_array_element(c, xr_xir_cell_element(c->source->types, f->parameters[5])))))
            return lower_unsupported(c, "parallel.Plan.mapInto result element type");
    }
    if (xr_lir_task_handle(lower_type(c, f->result)))
        return lower_unsupported(c, "task owner returned from a function");
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        XrXirType error = lower_task_error(c, f->parameters[p]);
        if (error == XR_XIR_NEVER) continue;
        if (lower_type(c, f->parameters[p]) != XR_LIR_TASK_I64 || lower_function_error(c, function) ||
            c->source->declarations->functions[function].cleanup_owner || lower_generator_body(c, function))
            return lower_unsupported(c, "task handle whose worker may throw passed across a function boundary");
        if (!lower_receive_type(c, error)) return false;
    }
    if (!lower_timeout_error_types(c,f) || !lower_class_calls_plan(c,function) ||
        !lower_receive_type(c, f->result)) return false;
    if (lower_function_error(c,function)) {
        XrLirRecordIdentity identity = {0};
        if (!xr_lir_internal_invoke_result_type(c->module,lower_type(c,f->result)))
            return lower_unsupported(c,"typed function success result");
        if (c->initializer_owner[function] == UINT32_MAX) {
            XrXirType error = f->error_type;
            uint32_t type_id = (uint32_t)error;
            uint32_t ordinal = type_id - XR_XIR_CONSTRUCTED_TYPE_BASE;
            if (type_id >= XR_XIR_CONSTRUCTED_TYPE_BASE && c->error_types &&
                ordinal < c->source->types->count && c->error_types[ordinal] == LOWER_ERROR_FIELD)
                return lower_unsupported(c, "error enum field other than a scalar or String");
            if (type_id < XR_XIR_CONSTRUCTED_TYPE_BASE || !c->error_types || ordinal >= c->source->types->count ||
                (c->error_types[ordinal] != LOWER_ERROR_PLAIN && c->error_types[ordinal] != LOWER_ERROR_UNION &&
                    c->error_types[ordinal] != LOWER_ERROR_STRUCTURED))
                return lower_unsupported(c, "typed function error boundary");
            if (!lower_receive_type(c, error)) return false;
        }
        if (!xr_lir_error_sum_identity(c->module, lower_function_error_type(c, function), &identity))
            return lower_unsupported(c,"typed function error boundary");
    }
    if (lower_record_map_row(c, xr_xir_cell_element(c->source->types, f->result)) != XR_XIR_UNIT)
        return lower_unsupported(c, "ordered record Map function result");
    if (!lower_type(c, f->result) || lower_type(c, f->result) == XR_LIR_I64_CELL ||
        lower_type(c, f->result) == XR_LIR_ARRAY_CELL ||
        lower_type(c, f->result) == XR_LIR_MAP_STRING_I64_CELL)
        return lower_unsupported(c, "function result type");
    bool slice_result = xr_lir_internal_slice_type(c->module, lower_type(c, f->result));
    c->views |= slice_result;
    c->arrays |= lower_array_element(c, f->result) != XR_LIR_TYPE_INVALID;
    c->maps |= xr_lir_map_value_type(c->module, lower_type(c, f->result)) != XR_LIR_TYPE_INVALID;
    bool class_ref = false;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        if (lower_record_map_row(c, xr_xir_cell_element(c->source->types, f->parameters[p])) != XR_XIR_UNIT ||
            (lower_record_map_row(c, f->parameters[p]) != XR_XIR_UNIT &&
                xr_xir_declared_parameter_mode(c->source->types, f->parameters[p], f->consume_parameters,
                    f->consume_parameter_count, p) != XR_PARAM_READ))
            return lower_unsupported(c, "ordered record Map function parameter");
        if (!lower_receive_type(c, f->parameters[p])) return false;
        if (xr_lir_class_ref_payload(c->module, lower_type(c, f->parameters[p]))) {
            XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
            const XrXirFunctionIdentity *identity = &c->source->declarations->functions[function];
            if (p < identity->capture_count || identity->cleanup_owner || lower_function_error(c, function) ||
                xr_xir_compile_specialization_suspend(c->request->closed, function, &suspend) != XR_XIR_OK ||
                (suspend != XR_XIR_EFFECT_NONE && (!c->closure_types || !c->closure_types[function] ||
                    lower_type(c, f->result) != XR_LIR_UNIT ||
                    p != identity->capture_count || p + 1 != f->parameter_count)))
                return lower_unsupported(c, "Class ref requires an ordinary synchronous direct entry");
            if (class_ref) return lower_unsupported(c, "multiple Class refs in one call");
            class_ref = true;
        }
        bool slice_parameter = xr_lir_internal_slice_type(c->module, lower_type(c, f->parameters[p]));
        c->views |= slice_parameter;
        c->string_appends |= lower_type(c, f->parameters[p]) == XR_LIR_STRING_CELL;
        c->arrays |= lower_type(c, f->parameters[p]) == XR_LIR_ARRAY ||
            lower_type(c, f->parameters[p]) == XR_LIR_ARRAY_CELL;
        c->maps |= xr_lir_map_value_type(c->module, lower_type(c, f->parameters[p])) ||
            lower_type(c, f->parameters[p]) == XR_LIR_MAP_STRING_I64_CELL;
        c->scalar_bindings |= lower_type(c, f->parameters[p]) == XR_LIR_I64_CELL ||
            xr_lir_class_ref_payload(c->module, lower_type(c, f->parameters[p]));
        if (lower_type(c, f->parameters[p]) <= XR_LIR_UNIT)
            return lower_unsupported(c, "function parameter type");
    }
    uint64_t cleanup_path;
    bool counted;
    if (lower_class_guard_cleanup(c, f, &cleanup_path, &counted)) return true;
    const XrXirSourceDebugView *debug = xr_xir_compile_source_snapshot_debug(c->request->snapshot);
    uint32_t origin = UINT32_MAX;
    if (xr_xir_compile_specialization_origin(c->request->closed, function, &origin) != XR_XIR_OK ||
        !debug || origin >= debug->function_count ||
        debug->functions[origin].parameter_count != f->parameter_count ||
        debug->functions[origin].instruction_count != f->instruction_count) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "Checked specialization source mapping differs");
        return false;
    }
    if (!f->block_count || !f->blocks || !f->instructions) {
        uint32_t net = lower_net_native(c, function);
        if (xir_strict_utf8_callable(c->source, function)) {
            c->strict_utf8 = true;
            return true;
        }
        if (lower_crypto_timing_equal(c, function)) {
            c->module->needs_array_timing_equal = true;
            c->arrays = true;
            return true;
        }
        uint32_t fields[2];
        return lower_package_c_i64(c, function) || lower_crypto_random_bytes(c, function) ||
            net || lower_mem_native(c, function) || lower_unicode_operation(c, function) != XR_LIR_OP_INVALID ||
            lower_math_native_id(c, function) ||
            lower_os_query(c, function) || lower_host_external(c, function) ||
            lower_host_abi(c, function, fields) != XR_NATIVE_HOST_NONE ||
            lower_unsupported(c, "function without a scalar body");
    }
    if (!lower_byte_lengths(c, f) || !lower_optional_errors(c,f) || !lower_catch_errors(c,f)) return false;
    uint8_t *seen = lower_alloc(c, f->block_count, 1);
    uint32_t *queue = lower_alloc(c, f->block_count, sizeof(*queue));
    if (!seen || !queue) {
        xr_free(seen);
        xr_free(queue);
        return false;
    }
    uint32_t count = 1;
    queue[0] = 0;
    seen[0] = 1;
    uint8_t *local_uses = NULL, *scope_reference_uses = NULL, *scope_owner_uses = NULL;
    bool unit_cells_checked = false;
    bool good = true;
    bool cleanup_body = c->source->declarations->functions[function].cleanup_owner != 0;
    const XrXirInstruction *directory_close = lower_directory_cleanup_call(c, function);
    if ((directory_close || lower_pipe_cleanup_call(c, function)) && c->cleanup_landed && lower_source_recovered(c, function))
        c->cleanup_landed[function] = 1;
    const XrXirInstruction *directory_frame = cleanup_body ? NULL : lower_directory_tail_frame(c, f);
    LowerDirectoryLoop directory_loop = cleanup_body ? (LowerDirectoryLoop){0} : lower_directory_loop(c, f);
    enum { ARITHMETIC_UNKNOWN, ARITHMETIC_ALLOWED, ARITHMETIC_REFUSED } arithmetic = ARITHMETIC_UNKNOWN;
    for (uint32_t at = 0; at < count && good; ++at) {
        uint32_t b = queue[at];
        c->block = b;
        const XrXirInstruction *term = lower_term(c, f, b);
        if (!term) {
            good = false;
            break;
        }
        const XrXirBlock *block = &f->blocks[b];
        const XrXirInstruction *directory_tail = directory_frame ? lower_directory_tail(c, f, b) : NULL;
        const XrXirInstruction *array_return = directory_loop.call ?
            lower_directory_array_return(c, f, block) : NULL;
        if (block->panic && !lower_unreachable_panic_handler(c, f, block) && !c->recovery) {
            good = lower_unsupported(c, "panic or cleanup frontier");
            break;
        }
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            c->instruction = i;
            const XrXirInstruction *instruction = &f->instructions[i];
            if (lower_direct_worker_reference(c, block, f, instruction)) {
                if (!lower_scope_reference_uses(c, f, &scope_reference_uses)) { good = false; break; }
                if (lower_unused_scope_reference(c, f, i, scope_reference_uses)) continue;
            }
            if (instruction->op == XR_XIR_SCOPE_BEGIN) {
                XrLirScopePlan scope;
                bool recovered = lower_source_recovered(c, (uint32_t)(f - c->source->functions));
                const char *reason = xr_lir_scope_plan(c->source, f, b, lower_cleanup_process_wait_site, c,
                    recovered, &scope);
                /* The join rebuilds a member error from its variant ordinal. */
                if (!reason && scope.error != XR_XIR_NEVER && !lower_is_fieldless_nominal_enum(c, scope.error))
                    reason = "task scope whose error carries fields";
                if (!reason && scope.observed_count) {
                    if (!scope_owner_uses) {
                        scope_owner_uses = lower_alloc(c,f->instruction_count,1);
                        if (!scope_owner_uses) { good = false; break; }
                        lower_count_operand_uses(c,f,scope_owner_uses);
                    }
                    for (uint32_t slot = 0; slot < scope.observed_count && !reason; ++slot) {
                        uint32_t spawn = scope.watched_spawn[slot];
                        XrLirType task = lower_task_type(c,f->instructions[spawn].type);
                        if (task != XR_LIR_TASK_UNIT && task != XR_LIR_TASK_CAPTURE && task != XR_LIR_TASK_I64)
                            reason = "task scope with an unsupported observed result";
                        else if (scope_owner_uses[spawn] != 1 || (scope.observer_cell[slot] &&
                            (scope_owner_uses[scope.observer_cell[slot]] != 1 || scope_owner_uses[scope.observer_read[slot]] != 1)))
                            reason = "task scope with an aliased observed child";
                    }
                }
                if (reason) { good = lower_unsupported(c, reason); break; }
                continue;
            }
            if (instruction == directory_close || instruction == directory_tail || instruction == directory_loop.call) {
                if (!lower_call_point(c).path) {
                    good = lower_unsupported(c, "directory cleanup call without an exact source");
                    break;
                }
                continue;
            }
            if (lower_directory_projected_value(directory_tail, directory_loop, instruction)) continue;
            bool guarded_arithmetic = !c->fast && !c->recovery && !cleanup_body && block->frontier &&
                lower_cleanup_arithmetic(instruction);
            bool directory_operation = instruction == directory_loop.unwrap || instruction == directory_loop.length ||
                instruction == directory_loop.push || (array_return && instruction >= array_return);
            bool discarded_receive = false;
            if (!cleanup_body && lower_cleanup_receive_candidate(c, f, block->frontier, instruction)) {
                if (!lower_scope_reference_uses(c, f, &scope_reference_uses)) { good = false; break; }
                discarded_receive = !scope_reference_uses[i];
            }
            bool string_receive = !cleanup_body && !discarded_receive &&
                lower_cleanup_string_receive(c, f, block->frontier, instruction);
            bool discarded_await = false, checked_aggregate = false;
            if (!cleanup_body && block->frontier && (instruction->op == XR_XIR_ARRAY_NEW || lower_task_aggregate(c, instruction))) {
                if (!lower_scope_reference_uses(c, f, &scope_reference_uses)) { good = false; break; }
                checked_aggregate = lower_cleanup_task_aggregate(c, f, block, i, scope_reference_uses);
            }
            if (!cleanup_body && block->frontier && instruction->op == XR_XIR_TASK_AWAIT) {
                XrLirType task = lower_type(c, xr_xir_operand_type(f, instruction->args[0]));
                if (task != XR_LIR_TASK_UNIT && !lower_scope_reference_uses(c,f,&scope_reference_uses)) {
                    good = false;
                    break;
                }
                discarded_await = lower_cleanup_discard_await(c,f,block->frontier,instruction,scope_reference_uses) ||
                    lower_cleanup_value_await(c,f,block->frontier,instruction);
            }
            if (guarded_arithmetic && arithmetic == ARITHMETIC_UNKNOWN)
                arithmetic = lower_cleanup_scalar_frame(c, f) ? ARITHMETIC_ALLOWED : ARITHMETIC_REFUSED;
            /* With a handler every failure point lands; the LIR verifier
             * rejects one that does not. */
            if ((block->frontier || cleanup_body) &&
                !(!lower_source_fast(c, (uint32_t)(f - c->source->functions)) && c->recovery && !cleanup_body) &&
                !directory_operation && !discarded_receive && !string_receive && !discarded_await && !checked_aggregate &&
                !(guarded_arithmetic && arithmetic == ARITHMETIC_ALLOWED) &&
                !lower_cleanup_instruction(c, f, b, instruction, cleanup_body, &local_uses) &&
                !lower_fast_cleanup_operation(c, instruction)) {
                /* So does a cleanup body a handler can be active in, whose
                 * owner escalates the failure through FAIL_DOUBLE; the
                 * verifier then checks every point of that body. */
                uint32_t body = (uint32_t)(f - c->source->functions);
                if (cleanup_body && c->cleanup_landed && lower_source_recovered(c, body)) {
                    c->cleanup_landed[body] = 1;
                } else {
                    good = lower_unsupported(c, "operation needs a panic landing with active cleanup");
                    break;
                }
            }
            if (!lower_admit_instruction(c, f, instruction, &unit_cells_checked)) {
                good = false;
                break;
            }
        }
        if (good && lower_checked_terminator_op(c, term->op) == XR_LIR_OP_INVALID) {
            good = false;
            break;
        }
        for (uint32_t e = 0; e < lower_edge_count(c,f,term) && good; ++e) {
            uint32_t target = term->targets[e];
            if (target >= f->block_count) {
                lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked branch");
                good = false;
                break;
            }
            if (!seen[target]) {
                seen[target] = 1;
                queue[count++] = target;
            }
        }
        uint32_t handler = good ? lower_recovery_handler(c, f, b) : 0;
        if (handler && !seen[handler]) {
            seen[handler] = 1;
            queue[count++] = handler;
        }
    }
    xr_free(seen);
    xr_free(queue);
    xr_free(local_uses);
    xr_free(scope_reference_uses);
    xr_free(scope_owner_uses);
    return good;
}

#include "xlir_lower_owned_bindings.inc.c"

/* The consuming twin shares the signature and differs only in its consumed
 * formals and its name. */
static bool lower_declare_function(Lower *c, uint32_t index, const uint32_t *consumed_formals,
    uint32_t consumed_count, XrLirFunction *output) {
    c->function = index;
    c->instruction = UINT32_MAX;
    const XrXirFunction *f = &c->source->functions[index];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[index];
    size_t name_length = f->name_length;
    if (name_length > SIZE_MAX - 32) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "function name size overflow");
        return false;
    }
    char *name = lower_alloc(c, (size_t) f->name_length + 32, 1);
    uint32_t hidden = lower_hidden_state(c, index);
    if (hidden > UINT32_MAX - f->parameter_count) {
        xr_free(name);
        return lower_unsupported(c, "module parameter count");
    }
    uint32_t count = f->parameter_count + hidden;
    XrLirType *parameters = lower_alloc(c, count, sizeof(*parameters));
    if (!name || (count && !parameters)) {
        xr_free(name);
        xr_free(parameters);
        return false;
    }
    int prefix = snprintf(name, 32, "f%u_", index);
    if (prefix < 0 || prefix >= 32) {
        lower_error(c, XR_LIR_OUTPUT_ERROR, "cannot format LIR function identity");
        xr_free(name);
        xr_free(parameters);
        return false;
    }
    memcpy(name + prefix, f->name, f->name_length);
    size_t full_length = (size_t)prefix + f->name_length;
    if (consumed_count) {
        static const char suffix[] = "$consume";
        memcpy(name + full_length, suffix, sizeof(suffix) - 1);
        full_length += sizeof(suffix) - 1;
    } else if (c->declaring_twin) {
        static const char suffix[] = "$fast";
        memcpy(name + full_length, suffix, sizeof(suffix) - 1);
        full_length += sizeof(suffix) - 1;
    }
    uint32_t contract_count = 0;
    for (uint32_t p = 0; p < f->parameter_count; ++p) {
        parameters[p] = lower_type(c, f->parameters[p]);
        if (c->owned_bindings && c->owned_bindings[index] && c->owned_bindings[index][p])
            parameters[p] = lower_owned_cell_type(c, f->parameters[p]);
        if (parameters[p] == XR_LIR_U32 && p < identity->capture_count) {
            xr_free(name);
            xr_free(parameters);
            return lower_unsupported(c, "captured u32 parameter");
        }
        if (parameters[p] == XR_LIR_I64_CELL && (identity->cleanup_owner || p >= identity->capture_count)) {
            if (c->closure_types && c->closure_types[index] && (p || count != 1 || identity->capture_count)) {
                xr_free(name);
                xr_free(parameters);
                return lower_unsupported(c, "function reference with a scalar ref parameter");
            }
            parameters[p] = XR_LIR_I64_REF;
        }
        if (parameters[p] == XR_LIR_ARRAY_CELL) {
            XrLirType element = lower_array_element(c, xr_xir_cell_element(c->source->types, f->parameters[p]));
            if (!xr_lir_internal_array_carrier(c->module, XR_LIR_ARRAY_REF, element)) {
                xr_free(name);
                xr_free(parameters);
                return lower_unsupported(c, "ref Array parameter for this element type");
            }
            parameters[p] = XR_LIR_ARRAY_REF;
        }
        if (parameters[p] == XR_LIR_SET_I64_CELL) parameters[p] = XR_LIR_SET_I64_REF;
        if (parameters[p] == XR_LIR_MAP_STRING_I64_CELL) parameters[p] = XR_LIR_MAP_STRING_I64_REF;
        if (parameters[p] == XR_LIR_STRING_CELL) { parameters[p] = XR_LIR_STRING_REF; c->string_appends = true; }
        XrLirCallableType callable;
        contract_count += parameters[p] >= XR_LIR_TYPE_COUNT &&
            xr_lir_callable_type_view(c->module, parameters[p], &callable) == XR_LIR_OK;
    }
    if (hidden) parameters[f->parameter_count] = XR_LIR_STATE;
    XrLirFunctionCallableParameter *contracts = lower_alloc(c, contract_count, sizeof(*contracts));
    if (contract_count && !contracts) { xr_free(name); xr_free(parameters); return false; }
    uint32_t contract = 0, consumed = 0;
    for (uint32_t p = 0; contract_count && p < f->parameter_count; ++p) {
        XrLirCallableType callable;
        if (parameters[p] < XR_LIR_TYPE_COUNT ||
            xr_lir_callable_type_view(c->module, parameters[p], &callable) != XR_LIR_OK) continue;
        while (consumed < f->consume_parameter_count && f->consume_parameters[consumed] < p) ++consumed;
        contracts[contract++] = (XrLirFunctionCallableParameter){.parameter=p,
            .contract={.type=parameters[p], .mode=consumed < f->consume_parameter_count &&
                f->consume_parameters[consumed] == p ? XR_PARAM_MOVE : XR_PARAM_READ,
                .escaping=xr_xir_function_parameter_escaping(f, p)}};
    }
    XrLirFunctionSpec spec = {.name = name,
                              .name_length = full_length,
                              .parameters = parameters,
                              .parameter_count = count,
                              .result = lower_generator_body(c, index) ? XR_LIR_UNIT : lower_type(c, f->result),
                              .generator = lower_generator_element(c, index),
                              .callable_parameters=contracts,
                              .callable_parameter_count=contract_count,
                              .consumed_parameters = consumed_formals, .consumed_parameter_count = consumed_count};
    if (c->worker_modes && c->worker_modes[index]) {
        spec.task_name_offset = (uint32_t)prefix;
        spec.task_name_length = f->name_length;
    }
    if (identity->cleanup_owner) spec.cleanup_owner = c->functions[identity->cleanup_owner - 1].id;
    if (lower_function_error(c,index)) {
        spec.error = lower_function_error_type(c, index);
        if (c->initializer_owner[index]!=UINT32_MAX) spec.initializer_module=c->initializer_owner[index]+1;
    }
    if (lower_core_assertion(c, index)) {
        spec.kind = XR_LIR_FUNCTION_EXTERNAL;
        spec.extern_kind = XR_LIR_EXTERN_ASSERT_CONDITION;
    }
    XrLirType *task_errors = NULL;
    bool good = true;
    for (uint32_t p = 0; p < f->parameter_count && good; ++p) {
        XrXirType error = lower_task_error(c, f->parameters[p]);
        if (error == XR_XIR_NEVER) continue;
        if (!task_errors) task_errors = lower_alloc(c, count, sizeof(*task_errors));
        good = task_errors != NULL;
        if (good) task_errors[p] = lower_type(c, error);
    }
    spec.task_parameter_errors = task_errors;
    if (good) good = lower_build(c, xr_lir_declare_function(c->module, &spec, output));
    xr_free(task_errors);
    if (good && spec.result == XR_LIR_ARRAY) {
        XrLirArrayShape shape = {lower_array_element(c, f->result)};
        good = lower_build(c, xr_lir_set_array_result(c->module, *output, &shape));
    }
    for (uint32_t p = 0; p < f->parameter_count && good; ++p) {
        XrXirType type = f->parameters[p];
        if (xr_xir_type_is_cell(c->source->types, type)) type = xr_xir_cell_element(c->source->types, type);
        if (lower_array_element(c, type)) {
            XrLirValue value = {0};
            XrLirArrayShape shape = {lower_array_element(c, type)};
            good = lower_build(c, xr_lir_function_parameter(c->module, *output, p, &value)) &&
                lower_build(c, xr_lir_set_array_shape(c->module, value, &shape));
        }
    }
    if (good && !consumed_count && !c->declaring_twin && c->closure_types && c->closure_types[index]) {
        XrLirClosureTarget closure = {.callable=c->closure_types[index],
            .capture_count=identity->capture_count, .state_capture=hidden != 0};
        /* An ordinary fn(i64) -> bool can also accept a stronger callable.
         * Prove every compatible closed target synchronous after discovery,
         * without a separate walk per call site. */
        if (c->guarded_predicate && xr_lir_callable_accepts(c->module, c->guarded_predicate, closure.callable)) {
            XrXirEffect suspend;
            if (xr_xir_compile_specialization_suspend(c->request->closed, index, &suspend) != XR_XIR_OK ||
                suspend != XR_XIR_EFFECT_NONE)
                good = lower_unsupported(c, "suspending guarded predicate");
        }
        if (f->parameter_count && xr_lir_class_ref_payload(c->module, parameters[f->parameter_count - 1])) {
            XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
            if (xr_xir_compile_specialization_suspend(c->request->closed, index, &suspend) != XR_XIR_OK)
                good = lower_unsupported(c, "unresolved class ref callback suspension effect");
            else closure.scoped_class_ref = suspend != XR_XIR_EFFECT_NONE;
        }
        if (good) good = lower_build(c, xr_lir_set_closure_target(c->module, *output, closure));
    }
    xr_free(name);
    xr_free(parameters);
    xr_free(contracts);
    return good;
}
static bool lower_declare(Lower *c, uint32_t index) {
    if (lower_package_c_i64(c, index)) {
        const XrXirFunction *function = &c->source->functions[index];
        const uint32_t promises = c->source->declarations->functions[index].promises;
        const XrLirType parameter = XR_LIR_I64;
        const XrLirFunctionSpec spec = {.name = function->name, .name_length = function->name_length,
            .parameters = &parameter, .parameter_count = 1, .result = XR_LIR_I64,
            .kind = XR_LIR_FUNCTION_EXTERNAL, .extern_kind = XR_LIR_EXTERN_PACKAGE_C_I64,
            /* Binding is checked at admission. The bridge returns only an i64. */
            .cannot_fail = true,
            .package_main_only = (promises & XR_XIR_FUNCTION_PACKAGE_C_MAIN) != 0,
            .package_pinned = (promises & XR_XIR_FUNCTION_PACKAGE_C_PINNED) != 0,
            .package_blocks = (promises & XR_XIR_FUNCTION_PACKAGE_C_BLOCKS) != 0};
        return lower_build(c, xr_lir_declare_function(c->module, &spec, &c->functions[index]));
    }
    XrLirExternKind kind = lower_host_external(c, index);
    if (lower_os_query(c, index) == XR_NATIVE_CALLABLE_OS_CPU_COUNT) kind = XR_LIR_EXTERN_OS_CPU_COUNT;
    if (kind != XR_LIR_EXTERN_NONE) {
        XrLirHostExternal host = xr_lir_host_external(kind);
        const XrLirFunctionSpec spec = {.name=host.name, .name_length=strlen(host.name), .result=host.result,
            .kind=XR_LIR_FUNCTION_EXTERNAL, .extern_kind=kind,
            .cannot_fail=kind == XR_LIR_EXTERN_SYS_THREAD_YIELD || kind == XR_LIR_EXTERN_RUNTIME_LIVE_BYTES ||
                kind == XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS || kind == XR_LIR_EXTERN_RUNTIME_FINALIZER_COUNT ||
                kind == XR_LIR_EXTERN_RUNTIME_SHARED_BYTES || kind == XR_LIR_EXTERN_OS_CPU_COUNT ||
                kind == XR_LIR_EXTERN_OS_GETPID};
        return lower_build(c, xr_lir_declare_function(c->module, &spec, &c->functions[index]));
    }
    return lower_declare_function(c, index, NULL, 0, &c->functions[index]);
}

#include "xlir_lower_slice_facts.inc.c"

static void lower_function_free(LowerFunction *f) {
    xr_free(f->views.cleanups);
    xr_free(f->views.stores);
    xr_free(f->views.heads);
    xr_free(f->lexical.caps);
    xr_free(f->lexical.temporaries);
    xr_free(f->lexical.parents);
    xr_free(f->lexical.before);
    xr_free(f->lexical.after);
    xr_free(f->lexical.entries);
    xr_free(f->lexical.next);
    xr_free(f->lexical.incoming);
    xr_free(f->lexical.outgoing);
    xr_free(f->lexical.term_scope);
    xr_free(f->lexical.term_target);
    xr_free(f->lexical.value_scopes);
    xr_free(f->frame_bindings);
    xr_free(f->array_task_resume);
    xr_free(f->array_task_release);
    xr_free(f->task_lifetimes);
    xr_free(f->task_await_ends);
    xr_free(f->task_predecessors);
    xr_free(f->task_regions);
    xr_free(f->body_blocks);
    xr_free(f->cell_pads);
    xr_free(f->array_cells.owners);
    xr_free(f->array_cells.indices);
    xr_free(f->array_cells.use);
    xr_free(f->array_cells.define);
    xr_free(f->array_cells.live);
    xr_free(f->local_uses);
    xr_free(f->scope_reference_uses);
    xr_free(f->string_updates);
    xr_free(f->frame_cells);
    if (f->cleanup_refs) {
        for (uint32_t i = 0; i < f->source->instruction_count; ++i) xr_free(f->cleanup_refs[i]);
        xr_free(f->cleanup_refs);
    }
    xr_free(f->promoted_arrays);
    xr_free(f->array_values);
    xr_free(f->array_places);
    xr_free(f->value_blocks);
    xr_free(f->cell_elements);
    xr_free(f->cell_retired);
    xr_free(f->retired_values);
    xr_free(f->exits);
    xr_free(f->blocks);
    xr_free(f->values);
    xr_free(f->states);
    xr_free(f->current);
    xr_free(f->cell_types);
    xr_free(f->cell_for);
    xr_free(f->slot_cells);
    xr_free(f->phis);
    xr_free(f->order);
    xr_free(f->stack);
    xr_free(f->next);
    xr_free(f->reachable);
    xr_free(f->deadline_checks);
    xr_free(f->use);
    xr_free(f->define);
    xr_free(f->live);
    xr_free(f->recovery_entries);
}
/* A test session may attach a deadline to an explicit cancellation
 * check after lowering. Keep its probe and the matching cleanup exit
 * together so both backends can select the deadline at that point. */
static bool lower_explicit_test_probe(const Lower *c) {
    for (uint32_t i = 0; i < c->deadline_role_count; ++i)
        if (c->deadline_roles[i].function == c->function)
            return !c->deadline_roles[i].automatic_deadline;
    return false;
}

static bool lower_automatic_test_deadline(const Lower *c, uint32_t function) {
    for (uint32_t i = 0; i < c->deadline_role_count; ++i)
        if (c->deadline_roles[i].automatic_deadline && c->deadline_roles[i].function == function)
            return true;
    return false;
}

static bool lower_order(LowerFunction *f) {
    Lower *c = f->owner;
    uint32_t count = f->source->block_count;
    f->order = lower_alloc(c, count, sizeof(*f->order));
    f->stack = lower_alloc(c, count, sizeof(*f->stack));
    f->next = lower_alloc(c, count, sizeof(*f->next));
    f->reachable = lower_alloc(c, count, 1);
    f->blocks = lower_alloc(c, count, sizeof(*f->blocks));
    f->phis = lower_alloc(c, count, sizeof(*f->phis));
    if (!f->order || !f->stack || !f->next || !f->reachable || !f->blocks || !f->phis)
        return false;
    if (lower_automatic_test_deadline(c, c->function)) {
        f->deadline_checks = lower_alloc(c, count, 1);
        if (!f->deadline_checks) return false;
    }
    bool deadline_cycle = false;
    uint32_t depth = 1;
    f->stack[0] = 0;
    f->reachable[0] = 1;
    while (depth) {
        uint32_t b = f->stack[depth - 1];
        const XrXirInstruction *term = lower_term(c, f->source, b);
        if (!term)
            return false;
        uint32_t edges = lower_edge_count(c,f->source,term);
        /* A panic enters the handler of the block from any of its points. */
        uint32_t handler = lower_recovery_handler(c, f->source, b);
        if (f->next[b] < edges + (handler != 0)) {
            uint32_t target = f->next[b] < edges ? term->targets[f->next[b]] : handler;
            ++f->next[b];
            XR_DCHECK(target < count, "admission checked every reachable successor");
            /* A DFS edge to an active ancestor closes a cycle. Only an
             * actual unconditional latch with the same cleanup can split. */
            if (f->deadline_checks && f->reachable[target] == 1) {
                if (term->op != XR_XIR_JUMP || f->source->blocks[b].frontier != f->source->blocks[target].frontier)
                    return lower_unsupported(c, "test deadline across a conditional or cleanup-changing cycle edge");
                f->deadline_checks[b] = 1;
                deadline_cycle = true;
            }
            if (!f->reachable[target]) {
                f->reachable[target] = 1;
                f->stack[depth++] = target;
            }
        } else {
            f->order[f->ordered++] = b;
            f->reachable[b] = 2;
            --depth;
        }
    }
    if (f->deadline_checks && !deadline_cycle) {
        for (uint32_t i = 0; i < f->ordered; ++i) {
            uint32_t b = f->order[i];
            f->deadline_checks[b] = lower_term(c, f->source, b)->op == XR_XIR_RETURN;
        }
    }
    for (uint32_t i = 0; i < f->ordered / 2; ++i) {
        uint32_t saved = f->order[i];
        f->order[i] = f->order[f->ordered - i - 1];
        f->order[f->ordered - i - 1] = saved;
    }
    for (uint32_t i = 0; i < f->ordered; ++i) f->next[f->order[i]] = i;
    return true;
}

#include "xlir_lower_array_flow.inc.c"
#include "xlir_lower_consumed.inc.c"

static bool lower_frame_bindings(LowerFunction *f) {
    Lower *c = f->owner;
    if (!c->scalar_bindings) return true;
    f->frame_bindings = lower_alloc(c, f->value_count, 1);
    if (f->value_count && !f->frame_bindings) return false;
    const XrXirFunction *source = f->source;
    for (uint32_t p = 0; p < source->parameter_count; ++p)
        f->frame_bindings[p] = lower_type(c, source->parameters[p]) == XR_LIR_I64_CELL ||
            (c->owned_bindings && c->owned_bindings[c->function] && c->owned_bindings[c->function][p]);
    for (uint32_t i = 0; i < source->instruction_count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        bool call = op->op == XR_XIR_CALL || op->op == XR_XIR_CLEANUP_REGISTER;
        bool indirect = op->op == XR_XIR_CALL_INDIRECT;
        if (!call && !indirect && op->op != XR_XIR_FUNCTION_REF) continue;
        uint32_t target = call ? c->functions[(uint32_t)op->immediate].id : 0;
        if (call && !target) continue;
        const XrLirFunctionData *callee = call ? &c->module->functions[target - 1] : NULL;
        for (uint32_t p = 0; p < op->args[1]; ++p) {
            uint32_t value = source->operands[op->args[0] + p];
            bool class_ref = (call && xr_lir_class_ref_payload(c->module, callee->parameter_types[p])) ||
                (indirect && xr_lir_class_ref_payload(c->module, lower_type(c, xr_xir_operand_type(source, value))));
            if (indirect && ((!class_ref && lower_type(c, xr_xir_operand_type(source, value)) != XR_LIR_I64_CELL) ||
                lower_module_cell(c, c->function, value) != UINT32_MAX)) continue;
            if (call && ((!class_ref && callee->parameter_types[p] != XR_LIR_I64_REF) ||
                lower_module_cell(c,c->function,value) != UINT32_MAX)) continue;
            if (!class_ref && lower_type(c, xr_xir_operand_type(source, value)) != XR_LIR_I64_CELL &&
                !(c->owned_bindings && c->owned_bindings[c->function] &&
                    value < f->value_count && c->owned_bindings[c->function][value])) continue;
            if (indirect && i && value == source->parameter_count + i - 1 &&
                source->instructions[i - 1].op == XR_XIR_PROTECTED_SLOT_REF) continue;
            if (call && lower_class_i64_projection(c, source, lower_place_definition(source, value), NULL))
                continue;
            bool found = false;
            for (uint32_t depth = 0; depth < f->value_count; ++depth) {
                if (value >= f->value_count) break;
                if (f->frame_bindings[value]) { found = true; break; }
                f->frame_bindings[value] = 1;
                if (value < source->parameter_count) { found = true; break; }
                const XrXirInstruction *producer = &source->instructions[value - source->parameter_count];
                if (producer->op == XR_XIR_CELL_NEW &&
                    lower_module_cell(c, c->function, value) == UINT32_MAX) { found = true; break; }
                if (producer->op != XR_XIR_COPY) break;
                value = producer->args[0];
            }
            if (!found) return lower_unsupported(c, call ? "scalar ref argument binding producer" : "captured scalar binding producer");
        }
    }
    return true;
}

/* A script-local Iterator is an owner, so the entry carries it from block
 * to block in a local cell of its own: the publication defines that cell and
 * every read in the entry copies its current owner. */
static bool lower_script_local_cells(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirDeclarations *d = c->source->declarations;
    if (!c->script_locals || d->modules[d->root_module].initializer != c->function) return true;
    for (uint32_t s = 0; s < d->slot_count; ++s) {
        if (!c->script_locals[s]) continue;
        XrLirType iterator = lower_script_local_iterator(c, s);
        if (!iterator) continue;
        if (!f->slot_cells) {
            f->slot_cells = lower_alloc(c, d->slot_count, sizeof(*f->slot_cells));
            if (!f->slot_cells) return false;
            for (uint32_t n = 0; n < d->slot_count; ++n) f->slot_cells[n] = UINT32_MAX;
        }
        if (f->cell_count >= f->value_count) return lower_unsupported(c, "script-local Iterator cell inventory");
        f->slot_cells[s] = f->cell_count;
        f->cell_elements[f->cell_count] = XR_LIR_TYPE_INVALID;
        f->cell_types[f->cell_count++] = iterator;
    }
    return true;
}
/* The script-local cell an entry instruction defines or reads, if any. */
static uint32_t lower_script_local_cell(const LowerFunction *f, const XrXirInstruction *op, bool *define) {
    if (!f->slot_cells) return UINT32_MAX;
    const Lower *c = f->owner;
    uint32_t slot = UINT32_MAX;
    if (op->op == XR_XIR_SLOT_INIT || op->op == XR_XIR_SLOT_LOAD) {
        if (op->immediate >= 0 && (uint64_t)op->immediate < c->source->declarations->slot_count)
            slot = (uint32_t)op->immediate;
        /* A mutable slot's load names its Cell; the Cell read is the use. */
        if (slot != UINT32_MAX && op->op == XR_XIR_SLOT_LOAD && c->source->declarations->slots[slot].mutable)
            return UINT32_MAX;
    } else if (op->op == XR_XIR_CELL_READ) {
        slot = lower_module_cell(c, c->function, op->args[0]);
    }
    if (slot == UINT32_MAX) return UINT32_MAX;
    *define = op->op == XR_XIR_SLOT_INIT;
    return f->slot_cells[slot];
}
static bool lower_cell_inventory(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint64_t values = (uint64_t) source->parameter_count + source->instruction_count;
    if (values > UINT32_MAX) {
        lower_error(c, XR_LIR_UNSUPPORTED, "Checked value index exceeds LIR capacity");
        return false;
    }
    f->value_count = (uint32_t) values;
    f->values = lower_alloc(c, f->value_count, sizeof(*f->values));
    f->cell_for = lower_alloc(c, f->value_count, sizeof(*f->cell_for));
    f->cell_types = lower_alloc(c, f->value_count, sizeof(*f->cell_types));
    f->cell_elements = lower_alloc(c, f->value_count, sizeof(*f->cell_elements));
    if ((f->value_count && (!f->values || !f->cell_for)) || !f->cell_types || !f->cell_elements)
        return false;
    for (uint32_t v = 0; v < f->value_count; ++v)
        f->cell_for[v] = UINT32_MAX;
    if (!lower_frame_bindings(f) || !lower_array_flow_inventory(f)) return false;
    for (uint32_t b = 0; b < source->block_count; ++b)
        if (f->reachable[b]) {
            const XrXirBlock *block = &source->blocks[b];
            const XrXirInstruction *tail = f->directory_first_tail ? lower_directory_tail(c, source, b) : NULL;
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                const XrXirInstruction *op = &source->instructions[i];
                uint32_t id = source->parameter_count + i;
                if (op->op == XR_XIR_CELL_TAKE || op->op == XR_XIR_CELL_NEW_TAKE) {
                    uint32_t binding = op->op == XR_XIR_CELL_TAKE ? op->args[0] : id;
                    if (!f->promoted_arrays || !f->promoted_arrays[binding] ||
                        (f->frame_bindings && f->frame_bindings[binding])) {
                        c->block = b;
                        c->instruction = i;
                        XrXirType type = op->op == XR_XIR_CELL_TAKE ? op->type :
                            xr_xir_cell_element(c->source->types, op->type);
                        return lower_unsupported(c, xr_xir_type_is_class(c->source->types, type) ?
                            "Class move requires a local Cell without observed identity" :
                            "Array move requires a local Cell without observed identity");
                    }
                }
                if (lower_state_new(op->op) && (lower_binding_storage(f, op) || lower_managed_storage(f, op)) &&
                    lower_module_cell(c, c->function, source->parameter_count + i) == UINT32_MAX)
                    f->managed_cells = true;
                if (lower_state_new(op->op) && !lower_directory_projected_value(tail, f->directory_loop, op) &&
                    !lower_binding_storage(f, op) && !lower_scope_observer_binding(f,source->blocks[b].frontier,i) &&
                    !lower_managed_storage(f, op) &&
                    lower_module_cell(c, c->function, source->parameter_count + i) == UINT32_MAX &&
                    !lower_unit_cell_access(c, source, op)) {
                    XR_DCHECK(f->cell_count < f->value_count,
                              "each state has one defining value");
                    f->cell_for[id] = f->cell_count;
                    XrXirType element = (op->op == XR_XIR_CELL_NEW || op->op == XR_XIR_CELL_NEW_TAKE)
                                            ? xr_xir_cell_element(c->source->types, op->type)
                                            : op->type;
                    f->cell_elements[f->cell_count] = lower_array_element(c, element);
                    f->cell_types[f->cell_count++] = lower_type(c, element);
                }
            }
        }
    return lower_script_local_cells(f) && lower_array_flow_values(f);
}
static bool lower_cell_index(LowerFunction *f, uint32_t value, uint32_t *index) {
    if (value >= f->value_count || f->cell_for[value] == UINT32_MAX) {
        lower_unsupported(f->owner, "Cell escape, alias or nonlocal owner");
        return false;
    }
    *index = f->cell_for[value];
    XR_DCHECK(*index < f->cell_count, "state identifiers come from the local inventory");
    return true;
}

static bool lower_liveness(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    if (!f->cell_count)
        return true;
    if (source->block_count > SIZE_MAX / f->cell_count) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "Cell state size overflow");
        return false;
    }
    size_t pairs = (size_t) source->block_count * f->cell_count;
    f->use = lower_alloc(c, pairs, 1);
    f->define = lower_alloc(c, pairs, 1);
    f->live = lower_alloc(c, pairs, 1);
    f->states = lower_alloc(c, pairs, sizeof(*f->states));
    f->current = lower_alloc(c, f->cell_count, sizeof(*f->current));
    if (!f->use || !f->define || !f->live || !f->states || !f->current)
        return false;
    for (uint32_t p = 0; f->array_values && p < source->parameter_count; ++p)
        if (f->array_values[p] != UINT32_MAX) f->define[f->array_values[p]] = 1;
    for (uint32_t b = 0; b < source->block_count; ++b)
        if (f->reachable[b]) {
            const XrXirBlock *block = &source->blocks[b];
            const XrXirInstruction *tail = f->directory_first_tail ? lower_directory_tail(c, source, b) : NULL;
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                const XrXirInstruction *op = &source->instructions[i];
                if (lower_scope_observer_binding(f,block->frontier,i)) continue;
                lower_array_flow_liveness(f, b, i);
                if (!lower_buffer_pointer_liveness(f, b, i)) return false;
                if (lower_buffer_scoped_call(c, op)) {
                    uint32_t cell;
                    if (!lower_cell_index(f, source->operands[op->args[0] + 2], &cell)) return false;
                    size_t at = (size_t)b * f->cell_count + cell;
                    if (!f->define[at]) f->use[at] = 1;
                }
                /* A field update reads the current record to preserve its siblings,
                 * even if the updated binding dies immediately after the edit. */
                if (op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE || op->op == XR_XIR_ARRAY_PUSH) {
                    const XrXirInstruction *place = lower_place_definition(source, op->args[0]);
                    const XrXirInstruction *root = lower_record_field_place(c, source, place);
                    if (root && f->cell_for[root->args[0]] != UINT32_MAX) {
                        size_t at = (size_t)b * f->cell_count + f->cell_for[root->args[0]];
                        if (!f->define[at]) f->use[at] = 1;
                        if (op->op != XR_XIR_PLACE_READ) f->define[at] = 1;
                    }
                }
                bool script_define = false;
                uint32_t script_cell = lower_script_local_cell(f, op, &script_define);
                if (script_cell != UINT32_MAX) {
                    size_t at = (size_t) b * f->cell_count + script_cell;
                    if (script_define) f->define[at] = 1;
                    else if (!f->define[at]) f->use[at] = 1;
                    continue;
                }
                if (lower_directory_projected_value(tail, f->directory_loop, op) ||
                    lower_managed_storage(f, op) || lower_binding_storage(f, op)) continue;
                if (lower_module_cell(c, c->function, lower_state_new(op->op)
                        ? source->parameter_count + i : op->args[0]) != UINT32_MAX) continue;
                if (!lower_state_new(op->op) && !lower_state_read(op->op) &&
                    !lower_state_write(op->op) && op->op != XR_XIR_CELL_STRING_APPEND)
                    continue;
                if (lower_unit_cell_access(c, source, op)) continue;
                c->block = b;
                c->instruction = i;
                uint32_t cell = 0;
                if (!lower_cell_index(
                        f, lower_state_new(op->op) ? source->parameter_count + i : op->args[0],
                        &cell))
                    return false;
                size_t at = (size_t) b * f->cell_count + cell;
                if (lower_state_read(op->op) || op->op == XR_XIR_CELL_STRING_APPEND) {
                    if (!f->define[at])
                        f->use[at] = 1;
                    /* A take reads the incoming owner and kills the binding on this path. */
                    if (op->op == XR_XIR_CELL_STRING_APPEND || op->op == XR_XIR_CELL_TAKE)
                        f->define[at] = 1;
                } else
                    f->define[at] = 1;
            }
        }
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t n = f->ordered; n; --n) {
            uint32_t b = f->order[n - 1];
            const XrXirInstruction *term = lower_term(c, source, b);
            if (!term)
                return false;
            for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
                size_t at = (size_t) b * f->cell_count + cell;
                bool needed = f->use[at] != 0;
                if (!f->define[at])
                    for (uint32_t e = 0; e < lower_edge_count(f->owner,f->source,term); ++e)
                        needed =
                            needed || f->live[(size_t) term->targets[e] * f->cell_count + cell];
                /* The handler receives the state at whichever point failed. */
                uint32_t handler = lower_recovery_handler(c, source, b);
                if (handler) needed = needed || f->live[(size_t)handler * f->cell_count + cell];
                if (needed && !f->live[at]) {
                    f->live[at] = 1;
                    changed = true;
                }
            }
        }
    }
    return true;
}

/* A discarded result that still arrives on the normal edge must be
 * retired on entry, before another guard inventories the live owners. */
static bool lower_discard_received(const LowerFunction *f, uint32_t block) {
    const XrXirBlock *source = &f->source->blocks[block];
    const XrXirInstruction *start = &f->source->instructions[source->first];
    return start->op == XR_XIR_INVOKE_DISCARD ||
        (start->op == XR_XIR_INVOKE_RESULT && lower_task_recovered(f) &&
            lower_cleanup_discard_await(f->owner, f->source, source->frontier,
                &f->source->instructions[start->immediate], f->scope_reference_uses));
}
static XrLirType lower_invoke_parameter(const LowerFunction *f, uint32_t block) {
    const XrXirBlock *source = &f->source->blocks[block];
    const XrXirInstruction *start = &f->source->instructions[source->first];
    if (start->op == XR_XIR_INVOKE_RESULT) {
        const XrXirInstruction *origin = &f->source->instructions[start->immediate];
        /* Only the discard guard omits a receiver. A landed await still
         * delivers its result before the owners forwarded on success. */
        if (origin->op == XR_XIR_TASK_AWAIT_RESULT ||
            (!lower_task_recovered(f) && lower_cleanup_discard_await(f->owner, f->source,
                source->frontier, origin, f->scope_reference_uses)))
            return XR_LIR_TYPE_INVALID;
        return lower_type(f->owner,start->type);
    }
    if (start->op == XR_XIR_INVOKE_DISCARD) {
        const XrXirInstruction *call = &f->source->instructions[start->immediate];
        if (call->op == XR_XIR_INVOKE_INDIRECT && call->type != XR_XIR_UNIT &&
            !lower_core_empty_invoke(f->owner, f->source, call)) {
            const XrXirBlock *failure = &f->source->blocks[call->targets[1]];
            const XrXirInstruction *exit = lower_invoke_landing_exit(f->source, failure);
            if (exit && lower_invoke_consumes_error(f->owner, f->source, call, failure, exit))
                return lower_type(f->owner, call->type);
        }
    }
    if (start->op != XR_XIR_INVOKE_ERROR) return XR_LIR_TYPE_INVALID;
    XrXirType error = lower_origin_error(f->owner,f->source,&f->source->instructions[start->immediate]);
    return error == XR_XIR_UNIT ? XR_LIR_TYPE_INVALID : lower_type(f->owner,error);
}

/* A checked call moves owners through the protocol of its selected edges
 * when it borrows an admitted caller-local managed operand, or when such an
 * owner is live into either successor. The decision reads only liveness, so
 * block parameters and the call terminator agree on it. A recovered
 * assertion or catch receives the same binding as its error dispatch. */
static bool lower_invoke_owner_edges(const LowerFunction *f, const XrXirInstruction *call) {
    if (lower_invoke_local_owner(f->owner, f->source, call)) return true;
    const XrXirBlock *normal = &f->source->blocks[call->targets[0]];
    const XrXirBlock *failure = &f->source->blocks[call->targets[1]];
    const XrXirInstruction *exit = lower_invoke_landing_exit(f->source, failure);
    if (!exit || (exit->op != XR_XIR_PANIC_ERROR && exit->op != XR_XIR_THROW && exit->op != XR_XIR_JUMP &&
        !lower_invoke_consumes_error(f->owner, f->source, call, failure, exit))) return false;
    bool recovered = call->op == XR_XIR_INVOKE && lower_task_recovered(f);
    bool asserted = recovered && exit->op == XR_XIR_PANIC_ERROR;
    if ((normal->panic || failure->panic) && !asserted && !(recovered && exit->op == XR_XIR_JUMP)) return false;
    /* Inside a cleanup scope the bridge does not unwind: owners reach an
     * in-scope handler or an assertion that records its panic first. */
    bool scoped = normal->frontier || failure->frontier;
    if (scoped && (normal->frontier != failure->frontier || (exit->op != XR_XIR_JUMP && !asserted))) return false;
    bool crossing = false;
    XrLirOp invoke = call->op == XR_XIR_INVOKE_INDIRECT ? XR_LIR_INVOKE_INDIRECT : XR_LIR_INVOKE;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        XrLirType type = f->cell_types[cell];
        if (!xr_lir_invoke_forward_owner_type(f->owner->module, invoke, type) ||
            !(f->live[(size_t)call->targets[0] * f->cell_count + cell] ||
              f->live[(size_t)call->targets[1] * f->cell_count + cell])) continue;
        /* These owners can retire before a handler without running guest code. */
        if (scoped && type != XR_LIR_STRING && type != XR_LIR_ARRAY && type != XR_LIR_ITERATOR_RUNE &&
            !(asserted && (xr_lir_channel_endpoint(type) || xr_lir_class_payload(f->owner->module, type, NULL) ||
                xr_lir_map_value_type(f->owner->module, type) ||
                xr_lir_invoke_text_enum(f->owner->module, type, false)))) return false;
        crossing = true;
    }
    return crossing;
}

/* A task binding reuses its incoming SSA owner. At a join every edge must
 * name the same owner. Scalars can reuse a predecessor only when it is unique. */
static bool lower_task_local(const LowerFunction *f, uint32_t block, uint32_t cell) {
    if (!f->task_predecessors) return false;
    const LowerTaskPredecessor *prior = &f->task_predecessors[block];
    return prior->first_forward && (xr_lir_task_handle(f->cell_types[cell]) ||
        (!prior->multiple && lir_pod_scalar(f->cell_types[cell]) < XR_POD_SCALAR_COUNT));
}

static bool lower_block_state_parameter(const LowerFunction *f, uint32_t block, uint32_t cell) {
    if (!f->live[(size_t)block * f->cell_count + cell] || lower_task_local(f, block, cell)) return false;
    const Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint32_t predecessor = lower_invoke_failure_predecessor(c, source, block);
    if (!predecessor) return true;
    const XrXirInstruction *call = lower_term(f->owner, source, predecessor - 1);
    if (!call) return false;
    XrLirOp invoke = call->op == XR_XIR_INVOKE_INDIRECT ? XR_LIR_INVOKE_INDIRECT : XR_LIR_INVOKE;
    return xr_lir_invoke_forward_owner_type(c->module, invoke, f->cell_types[cell]) && lower_invoke_owner_edges(f, call);
}

static bool lower_blocks(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    for (uint32_t b = 0; b < source->block_count; ++b)
        if (f->reachable[b]) {
            const XrXirBlock *block = &source->blocks[b];
            f->has_frontier |= block->frontier != 0;
            uint32_t phis = 0, count = 0;
            while (!lower_optional_error_join(c,b) && phis < block->count &&
                   source->instructions[block->first + phis].op == XR_XIR_PHI)
                ++phis;
            f->phis[b] = phis;
            const XrXirInstruction *first = &source->instructions[block->first];
            if (block->frontier && first->op == XR_XIR_INVOKE_RESULT &&
                source->instructions[first->immediate].op == XR_XIR_TASK_AWAIT &&
                !lower_scope_reference_uses(c, source, &f->scope_reference_uses)) return false;
            XrLirType produced = lower_invoke_parameter(f,b);
            uint32_t offset = produced != XR_LIR_TYPE_INVALID;
            count = phis + offset;
            for (uint32_t cell = 0; cell < f->cell_count; ++cell)
                if (lower_block_state_parameter(f,b,cell)) {
                    if (count == UINT32_MAX) {
                        lower_error(c, XR_LIR_UNSUPPORTED, "block parameter capacity exceeded");
                        return false;
                    }
                    ++count;
                }
            XrLirType *types = lower_alloc(c, count, sizeof(*types));
            if (count && !types)
                return false;
            if (produced) types[0] = produced;
            for (uint32_t p = 0; p < phis; ++p)
                types[offset+p] = lower_type(c,lower_error_operand(c,source,
                    source->parameter_count + block->first + p));
            uint32_t position = phis + offset;
            for (uint32_t cell = 0; cell < f->cell_count; ++cell)
                if (lower_block_state_parameter(f,b,cell))
                    types[position++] = f->cell_types[cell];
            XR_DCHECK(position == count, "block parameter order matches the live-in inventory");
            bool good = lower_build(
                c, xr_lir_add_block(c->module, f->function, types, count, &f->blocks[b]));
            xr_free(types);
            if (!good)
                return false;
            if (produced) {
                XrLirValue *value = &f->values[source->parameter_count + block->first];
                if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], 0, value))) return false;
                if (produced == XR_LIR_ARRAY) {
                    XrLirArrayShape shape = {lower_array_element(c, source->instructions[block->first].type)};
                    if (!lower_build(c, xr_lir_set_array_shape(c->module, *value, &shape))) return false;
                }
            }
            for (uint32_t p = 0; p < phis; ++p) {
                XrLirValue *value = &f->values[source->parameter_count + block->first + p];
                if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], offset+p, value)))
                    return false;
                XrXirType type = source->instructions[block->first + p].type;
                if (lower_array_element(c, type)) {
                    XrLirArrayShape shape = {lower_array_element(c, type)};
                    if (!lower_build(c, xr_lir_set_array_shape(c->module, *value, &shape))) return false;
                }
            }
            position = phis + offset;
            for (uint32_t cell = 0; cell < f->cell_count; ++cell)
                if (lower_block_state_parameter(f,b,cell)) {
                    if (f->cell_types[cell] == XR_LIR_ARRAY) {
                        XrLirValue parameter = {0};
                        XrLirArrayShape shape = {f->cell_elements[cell]};
                        if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], position, &parameter)) ||
                            !lower_build(c, xr_lir_set_array_shape(c->module, parameter, &shape))) return false;
                    }
                    if (xr_lir_internal_slice_type(c->module, f->cell_types[cell])) {
                        XrLirValue parameter = {0};
                        if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], position, &parameter)) ||
                            !lower_view_store(f, cell, parameter)) return false;
                    }
                    ++position;
                }
        }
    return lower_build(c, xr_lir_set_entry(c->module, f->function, f->blocks[0]));
}

static XrLirPredicate lower_predicate(const XrXirInstruction *op) {
    switch (op->op) {
        case XR_XIR_EQ_INT:
        case XR_XIR_EQ_FLOAT:
            return XR_LIR_EQ;
        case XR_XIR_EQUAL:
            return op->immediate ? XR_LIR_NE : XR_LIR_EQ;
        case XR_XIR_NE_INT:
        case XR_XIR_NE_FLOAT:
            return XR_LIR_NE;
        case XR_XIR_LT_INT:
        case XR_XIR_LT_FLOAT:
            return XR_LIR_LT;
        case XR_XIR_LE_INT:
        case XR_XIR_LE_FLOAT:
            return XR_LIR_LE;
        case XR_XIR_GT_INT:
        case XR_XIR_GT_FLOAT:
            return XR_LIR_GT;
        case XR_XIR_GE_INT:
        case XR_XIR_GE_FLOAT:
            return XR_LIR_GE;
        case XR_XIR_LT_STRING:
            return XR_LIR_LT;
        case XR_XIR_LE_STRING:
            return XR_LIR_LE;
        case XR_XIR_GT_STRING:
            return XR_LIR_GT;
        case XR_XIR_GE_STRING:
            return XR_LIR_GE;
        default:
            return XR_LIR_PREDICATE_NONE;
    }
}
static XrLirOp lower_comparison_operation(XrXirType operand) {
    if (operand == XR_XIR_F32 || operand == XR_XIR_F64) return XR_LIR_FCMP;
    if (operand == XR_XIR_STRING) return XR_LIR_STRING_EQUAL;
    return XR_LIR_ICMP;
}
static XrLirOp lower_operation(const LowerFunction *f, const XrXirInstruction *op) {
    switch (op->op) {
        case XR_XIR_CONST_BOOL:
        case XR_XIR_CONST_INT:
        case XR_XIR_CONST_FLOAT:
        case XR_XIR_CONST_RUNE:
            return XR_LIR_CONST;
        case XR_XIR_INTEGER_TO_RUNE:
            return XR_LIR_RUNE_FROM_I64;
        case XR_XIR_RUNE_IS_LETTER:
            return XR_LIR_RUNE_IS_LETTER;
        case XR_XIR_RUNE_IS_NUMBER:
            return XR_LIR_RUNE_IS_NUMBER;
        case XR_XIR_RUNE_IS_ALPHANUMERIC:
            return XR_LIR_RUNE_IS_ALPHANUMERIC;
        case XR_XIR_RUNE_IS_WHITESPACE:
            return XR_LIR_RUNE_IS_WHITESPACE;
        case XR_XIR_RUNE_TO_INTEGER:
            return XR_LIR_RUNE_ORDINAL;
        case XR_XIR_ADD_INT:
            return XR_LIR_ADD;
        case XR_XIR_SUB_INT:
            return XR_LIR_SUB;
        case XR_XIR_MUL_INT:
            return XR_LIR_MUL;
        case XR_XIR_DIV_INT:
            return XR_LIR_DIV;
        case XR_XIR_REM_INT:
            return XR_LIR_REM;
        case XR_XIR_AND_INT:
            return XR_LIR_BIT_AND;
        case XR_XIR_OR_INT:
            return XR_LIR_BIT_OR;
        case XR_XIR_XOR_INT:
            return XR_LIR_BIT_XOR;
        case XR_XIR_SHL_INT:
            return XR_LIR_SHL;
        case XR_XIR_SHR_INT:
            return XR_LIR_SHR;
        case XR_XIR_ADD_FLOAT:
            return XR_LIR_FADD;
        case XR_XIR_SUB_FLOAT:
            return XR_LIR_FSUB;
        case XR_XIR_MUL_FLOAT:
            return XR_LIR_FMUL;
        case XR_XIR_DIV_FLOAT:
            return XR_LIR_FDIV;
        case XR_XIR_NEG_FLOAT:
            return XR_LIR_FNEG;
        case XR_XIR_CONVERT_NUMBER: {
            XrLirType from = lower_type(f->owner, xr_xir_operand_type(f->source, op->args[0]));
            XrLirType to = lower_type(f->owner, op->type);
            if (from >= XR_LIR_I8 && from <= XR_LIR_U64 && to >= XR_LIR_I8 && to <= XR_LIR_U64)
                return XR_LIR_INTCAST;
            if ((from == XR_LIR_F32 || from == XR_LIR_F64) && to == XR_LIR_I64)
                return XR_LIR_FTOI;
            if (from >= XR_LIR_I8 && from <= XR_LIR_U64 && (to == XR_LIR_F32 || to == XR_LIR_F64))
                return XR_LIR_ITOF;
            return XR_LIR_FCAST;
        }
        default:
            if (lower_predicate(op))
                return lower_comparison_operation(xr_xir_operand_type(f->source, op->args[0]));
            return XR_LIR_OP_INVALID;
    }
}
static bool lower_value(LowerFunction *f, uint32_t id, XrLirValue *out) {
    if (f->directory_loop.unwrap && id == f->source->parameter_count +
        (uint32_t)(f->directory_loop.call - f->source->instructions)) {
        uint32_t cell = f->array_values ? f->array_values[id] : UINT32_MAX;
        if (cell != UINT32_MAX && f->current[cell].id) {
            *out = f->current[cell];
            return true;
        }
    }
    if (id >= f->value_count || !f->values[id].id) {
        lower_error(f->owner, XR_LIR_VERIFY_ERROR,
                    "Checked value is unavailable during SSA construction");
        return false;
    }
    *out = f->values[id];
    const XrLirValueData *value = &f->owner->module->functions[f->function.id - 1].values[out->id - 1];
    if (lower_managed_type(f->owner, value->type) && value->block &&
        value->block != f->blocks[f->owner->block].id && !lower_region_capture(f, f->owner->block, id)) {
        uint32_t cell = f->array_values ? f->array_values[id] : UINT32_MAX;
        if (cell == UINT32_MAX || !f->current[cell].id)
            return lower_unsupported(f->owner, value->type == XR_LIR_STRING ?
                "String alias across blocks without owned parameters" :
                "managed alias across blocks without owned parameters");
        *out = f->current[cell];
    }
    XR_DCHECK(out->module == f->owner->module && out->function == f->function.id,
              "SSA values remain in their defining output function");
    return true;
}
#include "xlir_lower_callable_scope.inc.c"
static bool lower_fixed_instruction(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue *result = &f->values[f->source->parameter_count + i];
    XrLirValue operands[2] = {{0}};
    if (op->op == XR_XIR_FIXED_ARRAY_LEN) {
        if (!lower_value(f, op->args[0], &operands[0])) return false;
        XrXirType type = xr_xir_operand_type(f->source, op->args[0]);
        XrLirInstruction length = {.op=XR_LIR_CONST, .type=XR_LIR_I64,
            .bits=xr_xir_fixed_array_length(c->source->types, type), .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &length, result));
    }
    if (op->op == XR_XIR_FIXED_ARRAY_GET) {
        if (!lower_value(f, op->args[0], &operands[0]) ||
            !lower_value(f, op->args[1], &operands[1])) return false;
        XrXirType element = xr_xir_fixed_array_element(c->source->types,
            xr_xir_operand_type(f->source, op->args[0]));
        if (!xr_xir_fixed_array_element_admitted(element)) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "fixed array read lost its admitted element");
            return false;
        }
        XrLirInstruction get = {.op=XR_LIR_FIXED_ARRAY_GET, .type=lower_type(c, element),
            .operands=operands, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, result));
    }
    if (op->args[0] > f->source->operand_count ||
        op->args[1] > f->source->operand_count - op->args[0]) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked fixed array operand range");
        return false;
    }
    if (op->op == XR_XIR_FIXED_ARRAY_UPDATE) {
        XrLirValue args[3] = {{0}};
        for (uint32_t a = 0; a < 3; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        XrLirInstruction update = {.op=XR_LIR_FIXED_ARRAY_UPDATE, .type=lower_type(c, op->type),
            .operands=args, .operand_count=3, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &update, result));
    }
    XrLirValue *elements = lower_alloc(c, op->args[1], sizeof(*elements));
    if (!elements) return false;
    bool good = true;
    for (uint32_t a = 0; a < op->args[1] && good; ++a)
        good = lower_value(f, f->source->operands[op->args[0] + a], &elements[a]);
    XrLirInstruction construct = {.op=XR_LIR_FIXED_ARRAY_NEW,
        .type=lower_type(c, op->type),
        .operands=elements, .operand_count=op->args[1], .source=lower_source(c)};
    if (good) good = lower_build(c,
        xr_lir_emit_value(c->module, f->blocks[b], &construct, result));
    xr_free(elements);
    return good;
}

static bool lower_nullable_instruction(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    XrLirValue *result = &f->values[f->source->parameter_count + i];
    XrLirValue input = {0};
    XrLirOp code = op->op == XR_XIR_NULLABLE_NONE ? XR_LIR_NULLABLE_NONE :
        op->op == XR_XIR_NULLABLE_SOME ? XR_LIR_NULLABLE_SOME :
        op->op == XR_XIR_NULLABLE_IS_SOME ? XR_LIR_NULLABLE_IS_SOME : XR_LIR_NULLABLE_UNWRAP;
    bool operand = op->op != XR_XIR_NULLABLE_NONE && !(op->op == XR_XIR_NULLABLE_SOME &&
        xr_xir_nullable_element(c->source->types, op->type) == XR_XIR_UNIT);
    if (operand && !lower_value(f, op->args[0], &input)) return false;
    uint32_t frontier = f->source->blocks[b].frontier;
    if (!lower_task_recovered(f) && code == XR_LIR_NULLABLE_UNWRAP && lower_lexical_defer_frontier(f->source, frontier) &&
        lower_cleanup_class_shift_result(c, f->source, frontier, op)) {
        if (f->local_tasks) return lower_unsupported(c, "guarded Nullable unwrap with Task owners");
        LowerGuardOwners owners = {.class_receiver=f->values[0].id,
            .class_parameter_type=lower_type(c, f->source->parameters[0])};
        XrLirInstruction check = {.op=XR_LIR_CHECKED_NULLABLE_I64_UNWRAP,.type=XR_LIR_I64,
            .operands=&input,.operand_count=1,.source=lower_source(c)};
        bool checked = lower_guard_owners(f, f->blocks[b], &owners) &&
            lower_checked_managed(f, b, f->source->parameter_count + i, check, &owners);
        xr_free(owners.types);
        xr_free(owners.values);
        xr_free(owners.forward);
        return checked;
    }
    XrLirInstruction instruction = {.op=code, .type=lower_type(c, op->type),
        .operands=operand ? &input : NULL, .operand_count=operand, .source=lower_source(c)};
    bool good = lower_build(c, instruction.type == XR_LIR_UNIT ?
        xr_lir_emit_effect(c->module, f->blocks[b], &instruction) :
        xr_lir_emit_value(c->module, f->blocks[b], &instruction, result));
    if (!good || op->op != XR_XIR_NULLABLE_IS_SOME || !op->immediate) return good;
    XrLirValue args[2] = {*result, {0}};
    XrLirInstruction zero = {.op=XR_LIR_CONST, .type=XR_LIR_I1};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &zero, &args[1]))) return false;
    XrLirInstruction invert = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_EQ,
        .operands=args, .operand_count=2, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &invert, result));
}

static bool lower_widen_integer(LowerFunction *f, uint32_t block, XrLirValue *value) {
    Lower *c = f->owner;
    XrLirValue input = *value;
    XrLirInstruction cast = {.op=XR_LIR_INTCAST, .type=XR_LIR_I64,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &cast, value));
}
static bool lower_display(LowerFunction *f, uint32_t block, XrLirValue argument, XrLirValue *output) {
    Lower *c = f->owner;
    uint32_t intrinsic = 0;
    if (!lower_build(c, xr_lir_display_operation(c->module, &intrinsic))) return false;
    XrLirInstruction call = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_STRING,
        .intrinsic=intrinsic, .operands=&argument, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call, output));
}
static bool lower_enum_tag(LowerFunction *f, uint32_t block, XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirInstruction tag = {.op=XR_LIR_SUM_TAG, .type=XR_LIR_I64,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &tag, output));
}

static bool lower_enum_equality_type(const Lower *c, XrXirType type) {
    const XrXirTypes *types = c->source->types;
    if (!xr_xir_type_is_enum(types, type)) return false;
    XrXirTypeDescription description = {0};
    return xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
        types, type, &description) == XR_XIR_OK && !description.field_count;
}

static bool lower_payloadless_enum_equality(const LowerFunction *f, const XrXirInstruction *op) {
    XrXirType type = xr_xir_operand_type(f->source, op->args[0]);
    /* Different nominal enums can have the same physical sum shape. */
    return type == xr_xir_operand_type(f->source, op->args[1]) && lower_enum_equality_type(f->owner, type);
}

#include "xlir_lower_nullable_equality.inc.c"
static bool lower_emit_json_owned(LowerFunction *, uint32_t, XrXirType, XrLirValue, unsigned, XrLirValue *);
#include "xlir_lower_json_scalar_array.inc.c"

static bool lower_data_union_test(LowerFunction *f, uint32_t block, XrXirType type, XrXirType member,
    XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    if (!lower_type(c, type)) return lower_unsupported(c, "data-union test has no physical carrier");
    XrLirSource source = lower_source(c);
    if (xr_xir_data_union_all_classes(c->source->types, type)) {
        const XrLirInstruction test = {.op=XR_LIR_CLASS_IS, .type=XR_LIR_I1, .bits=lower_type(c, member),
            .operands=&input, .operand_count=1, .source=source};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &test, output));
    }
    uint32_t variant = 0;
    if (!xr_xir_data_union_member_index(c->source->types, type, member, &variant))
        return lower_unsupported(c, "data-union test target is not a member");
    XrLirValue args[2] = {{0}};
    const XrLirInstruction ordinal = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .bits=variant, .source=source};
    const XrLirInstruction test = {.op=XR_LIR_ICMP, .type=XR_LIR_I1, .predicate=XR_LIR_EQ,
        .operands=args, .operand_count=2, .source=source};
    return lower_enum_tag(f, block, input, &args[0]) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &ordinal, &args[1])) &&
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &test, output));
}

/* Read the member a proven `is T` selected. A Class-only union is one handle
 * whose runtime class is already the member, so the read is a retaining retag.
 * A synthesized enum keeps the member in its variant's single field: the field
 * is borrowed for this block, and a managed member takes its own owner because
 * the Checked value can outlive the block and the union. */
static bool lower_data_union_project(LowerFunction *f, uint32_t b, XrXirType union_type,
    XrXirType member_type, XrLirValue input, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirType carrier = lower_type(c, union_type), member = lower_type(c, member_type);
    if (!carrier || !member) return lower_unsupported(c, "data-union read has no physical carrier");
    if (xr_xir_data_union_all_classes(c->source->types, union_type)) {
        const XrLirInstruction project = {.op=XR_LIR_CLASS_ADOPT, .type=member,
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &project, output));
    }
    uint32_t variant = 0;
    const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
    const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
    if (!xr_xir_data_union_member_index(c->source->types, union_type, member_type, &variant) ||
        !xr_lir_sum_variants(c->module, carrier, &fields, &field_count, &variants, &variant_count) ||
        variant >= variant_count || variants[variant].field_count != 1)
        return lower_unsupported(c, "data-union read has no single-field member variant");
    uint32_t at = variants[variant].field_begin;
    if (at >= field_count || fields[at].type != member)
        return lower_unsupported(c, "data-union member differs from its physical carrier");
    XrLirInstruction get = {.op=XR_LIR_SUM_GET, .type=fields[at].type, .bits=at,
        .operands=&input, .operand_count=1, .source=lower_source(c)};
    if (!lower_managed_type(c, fields[at].type))
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, output));
    XrLirValue borrowed = {0};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &borrowed)) &&
        lower_managed_copy(f, b, borrowed, output);
}

#include "xlir_lower_json_record.inc.c"
#include "xlir_lower_json_scalar_map.inc.c"
#include "xlir_lower_json_nullable.inc.c"
static XrLirOp lower_atomic_op(XrXirOp op) {
    switch (op) {
    case XR_XIR_ATOMIC_NEW: return XR_LIR_ATOMIC_NEW;
    case XR_XIR_ATOMIC_LOAD: return XR_LIR_ATOMIC_LOAD;
    case XR_XIR_ATOMIC_STORE: return XR_LIR_ATOMIC_STORE;
    case XR_XIR_ATOMIC_ADD: case XR_XIR_ATOMIC_FETCH_ADD: return XR_LIR_ATOMIC_FETCH_ADD;
    case XR_XIR_ATOMIC_SUB: case XR_XIR_ATOMIC_FETCH_SUB: return XR_LIR_ATOMIC_FETCH_SUB;
    case XR_XIR_ATOMIC_SWAP: return XR_LIR_ATOMIC_SWAP;
    case XR_XIR_ATOMIC_TOGGLE: return XR_LIR_ATOMIC_TOGGLE;
    case XR_XIR_ATOMIC_COMPARE_EXCHANGE: return XR_LIR_ATOMIC_COMPARE_EXCHANGE;
    default: return XR_LIR_OP_INVALID;
    }
}

static bool lower_atomic(LowerFunction *f, uint32_t block, uint32_t instruction,
    const XrXirInstruction *op, XrLirOp physical) {
    Lower *c = f->owner;
    bool create = physical == XR_LIR_ATOMIC_NEW;
    uint32_t count = create ? 1 : xr_xir_atomic_required_operands(op->op);
    const uint32_t *operands = create ? op->args : f->source->operands + op->args[0];
    XrXirType atomic = create ? op->type : xr_xir_operand_type(f->source, operands[0]);
    if (!xr_lir_atomic_handle(lower_type(c, atomic))) return lower_unsupported(c, "atomic element type");
    if (!xr_atomic_i64_lock_free()) return lower_unsupported(c, "target has no lock-free i64 atomic");
    int order = create ? 0 : XR_ORDER_SEQ_CST;
    if (!create && op->args[1] > count) {
        uint32_t last = operands[count];
        if (xr_xir_atomic_known_ordering(f->source, c->source->types, xr_xir_operand_type(f->source, last), last, &order) != XR_XIR_OK ||
            order < 0) return lower_unsupported(c, "dynamic atomic memory order");
    }
    XrLirValue args[3];
    const XrXirInstruction *field = f->source->blocks[block].frontier ?
        lower_class_atomic_rmw_field(c, f->source, block, op, f->local_uses) : NULL;
    uint64_t bits = (uint32_t)order;
    if (field) {
        if (!lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &args[0]))) return false;
        physical = XR_LIR_CLASS_ATOMIC_I64_RMW;
        bits |= (uint64_t)field->immediate << 32;
        if (op->op == XR_XIR_ATOMIC_FETCH_SUB) bits |= XR_LIR_CLASS_RMW_SUBTRACT;
    }
    for (uint32_t a = field ? 1u : 0u; a < count; ++a)
        if (!lower_value(f, operands[a], &args[a])) return false;
    XrLirInstruction call = {.op=physical, .type=lower_type(c,op->type), .operands=args,
        .operand_count=count, .bits=bits, .source=lower_source(c)};
    if (call.type == XR_LIR_UNIT) return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &call));
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &call,
        &f->values[f->source->parameter_count + instruction]));
}


/* SUM_NEW moves its owner operands. Each copy retains its own owner
 * before the sum can take it. Copies already made follow the next copy's
 * normal edge and retire with the other live owners if that copy fails. */
static bool lower_sum_operand(LowerFunction *f, uint32_t b, XrLirValue *arguments, uint32_t index) {
    XrLirValue *operand = &arguments[index];
    if (!lower_managed_type(f->owner, lower_value_type(f, *operand))) return true;
    XrLirValue copy = {0};
    if (!lower_managed_copy(f, b, *operand, &copy)) return false;
    *operand = copy;
    return lower_fail_runtime_forward(f, b, arguments, index + 1);
}

static bool lower_emit_scalar(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    if (op->op == XR_XIR_TIMER_AFTER_MS || op->op == XR_XIR_TASK_YIELD) {
        bool timed = op->op == XR_XIR_TIMER_AFTER_MS;
        XrLirValue ms = {0};
        if (timed && !lower_value(f, op->args[0], &ms)) return false;
        XrLirInstruction sleep = {.op=XR_LIR_SLEEP, .type=XR_LIR_UNIT, .operands=timed ? &ms : NULL,
            .operand_count=timed, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &sleep));
    }
    if (op->op == XR_XIR_CHANNEL_SELECT) {
        uint32_t count = op->args[1];
        uint32_t arms = count - (op->immediate == XR_LIR_SELECT_AFTER);
        XrLirValue *args = lower_alloc(c, count, sizeof(*args));
        if (!args) return false;
        bool good = true;
        for (uint32_t a = 0; good && a < count; ++a) {
            uint32_t id = f->source->operands[op->args[0] + a];
            if (a < arms && !xr_lir_channel_select_arm(c->module, lower_type(c, xr_xir_operand_type(f->source, id))))
                good = lower_unsupported(c, "select channel arm element type");
            else good = lower_value(f, id, &args[a]);
        }
        XrLirInstruction select = {.op=XR_LIR_CHANNEL_SELECT, .type=lower_type(c, op->type),
            .operands=args, .operand_count=count, .bits=(uint64_t)op->immediate, .source=lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &select,
            &f->values[f->source->parameter_count + i]));
        xr_free(args);
        return good;
    }
    XrLirOp atomic = lower_atomic_op(op->op);
    if (atomic != XR_LIR_OP_INVALID) return lower_atomic(f, b, i, op, atomic);
    if (op->op == XR_XIR_CHANNEL_PRODUCE || op->op == XR_XIR_CHANNEL_MERGE) {
        bool produce = op->op == XR_XIR_CHANNEL_PRODUCE;
        uint32_t count = produce ? 2u : op->args[1];
        if (count > (produce ? 2u : XR_LIR_STREAM_SOURCES))
            return lower_unsupported(c, "merge of more than 64 receivers");
        const uint32_t *inputs = produce ? op->args : &f->source->operands[op->args[0]];
        XrLirValue *args = lower_alloc(c, count, sizeof(*args));
        if (!args) return false;
        bool good = true;
        for (uint32_t a = 0; good && a < count; ++a) good = lower_value(f, inputs[a], &args[a]);
        XrLirInstruction stream = {.op=produce ? XR_LIR_CHANNEL_PRODUCE : XR_LIR_CHANNEL_MERGE,
            .type=lower_type(c, op->type), .operands=args, .operand_count=count, .source=lower_source(c)};
        if (good && stream.type != XR_LIR_RECEIVER_I64) good = lower_unsupported(c, "stream element type");
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &stream,
            &f->values[f->source->parameter_count + i]));
        xr_free(args);
        return good;
    }
    XrLirOp channel = XR_LIR_OP_INVALID;
    switch (op->op) {
    case XR_XIR_CHANNEL_NEW: channel = XR_LIR_CHANNEL_NEW; break;
    case XR_XIR_CHANNEL_SEND: channel = XR_LIR_CHANNEL_SEND; break;
    case XR_XIR_CHANNEL_RECV: channel = XR_LIR_CHANNEL_RECV; break;
    case XR_XIR_CHANNEL_RECV_OR: channel = XR_LIR_CHANNEL_RECV_OR; break;
    case XR_XIR_CHANNEL_RECV_TIMEOUT: channel = XR_LIR_CHANNEL_RECV_TIMEOUT; break;
    case XR_XIR_CHANNEL_SEND_TIMEOUT: channel = XR_LIR_CHANNEL_SEND_TIMEOUT; break;
    case XR_XIR_CHANNEL_TRY_SEND: channel = XR_LIR_CHANNEL_TRY_SEND; break;
    case XR_XIR_CHANNEL_TRY_RECV: channel = XR_LIR_CHANNEL_TRY_RECV; break;
    case XR_XIR_CHANNEL_CAPACITY: channel = XR_LIR_CHANNEL_CAPACITY; break;
    case XR_XIR_CHANNEL_IS_CLOSED: channel = XR_LIR_CHANNEL_IS_CLOSED; break;
    case XR_XIR_CHANNEL_CLOSE: channel = XR_LIR_CHANNEL_CLOSE; break;
    default: break;
    }
    if (channel) {
        XrLirValue args[3];
        uint32_t count = 1;
        if (channel == XR_LIR_CHANNEL_SEND_TIMEOUT) count = 3;
        else if (channel == XR_LIR_CHANNEL_TRY_SEND || channel == XR_LIR_CHANNEL_SEND ||
            channel == XR_LIR_CHANNEL_RECV_OR || channel == XR_LIR_CHANNEL_RECV_TIMEOUT) count = 2;
        const uint32_t *inputs = count > 1 ? &f->source->operands[op->args[0]] : op->args;
        if (count > 1 && op->args[1] != count) return lower_unsupported(c, "non-i64 channel argument");
        for (uint32_t n = 0; n < count; ++n)
            if (!lower_value(f, inputs[n], &args[n])) return false;
        XrLirType endpoint = lower_type(c, xr_xir_operand_type(f->source, inputs[0]));
        if (channel != XR_LIR_CHANNEL_NEW && !xr_lir_channel_endpoint(endpoint))
            return lower_unsupported(c, "channel endpoint element type");
        if (endpoint == XR_LIR_RECEIVER_STRING && channel == XR_LIR_CHANNEL_RECV_OR)
            return lower_unsupported(c, "default-valued string channel receive");
        if (endpoint == XR_LIR_RECEIVER_ARRAY_U8 && channel == XR_LIR_CHANNEL_RECV &&
            !xr_lir_task_continuation_result(lower_type(c, f->source->result), lower_array_element(c, f->source->result)))
            return lower_unsupported(c, "byte-array receive with an unsupported continuation result");
        if (xr_lir_channel_byte_array_endpoint(endpoint) &&
            (channel == XR_LIR_CHANNEL_SEND || channel == XR_LIR_CHANNEL_RECV_OR ||
                channel == XR_LIR_CHANNEL_SEND_TIMEOUT || channel == XR_LIR_CHANNEL_RECV_TIMEOUT))
            return lower_unsupported(c, "blocking byte-array channel operation");
        XrLirInstruction call = {.op=channel, .type=lower_type(c, op->type),
            .operands=args, .operand_count=count, .source=lower_source(c)};
        if (channel == XR_LIR_CHANNEL_CLOSE)
            return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &call));
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call,
            &f->values[f->source->parameter_count + i]));
    }
    if (op->op == XR_XIR_ASSERT_CONDITION) {
        XrLirValue arguments[2];
        if (!lower_value(f, op->args[0], &arguments[0]) || !lower_value(f, op->args[1], &arguments[1]))
            return false;
        XrLirInstruction assertion = {.op=XR_LIR_ASSERT_CONDITION, .type=XR_LIR_UNIT,
            .operands=arguments, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &assertion));
    }
    if (op->op == XR_XIR_COPY && c->owned_bindings && c->owned_bindings[c->function] &&
        c->owned_bindings[c->function][f->source->parameter_count + i])
        return lower_value(f, op->args[0], &f->values[f->source->parameter_count + i]);
    uint32_t result = f->source->parameter_count + i;
    if (op->op == XR_XIR_JSON_NULL || op->op == XR_XIR_JSON_VALUE_INJECT) {
        bool inject = op->op == XR_XIR_JSON_VALUE_INJECT;
        XrLirValue payload = {0};
        if (inject && !lower_value(f, op->args[0], &payload)) return false;
        XrXirType type = inject ? xr_xir_operand_type(f->source, op->args[0]) : XR_XIR_UNIT;
        if (xr_xir_json_object_type(c->source->types, op->type)) {
            if (type == op->type) return lower_managed_copy(f, b, payload, &f->values[result]);
            return lower_emit_json_record(f, b, type, payload, XIR_JSON_ENCODING_DEPTH, true, &f->values[result]);
        }
        if (type == XR_XIR_JSON_VALUE)
            return lower_managed_copy(f, b, payload, &f->values[result]);
        if (type == XR_XIR_RUNE)
            return lower_emit_json_owned(f, b, type, payload, XIR_JSON_ENCODING_DEPTH, &f->values[result]);
        const XrXirTypeNode *tuple = xr_xir_tuple_signature(c->source->types, type);
        if (tuple)
            return lower_emit_json_tuple(f, b, tuple, payload, XIR_JSON_ENCODING_DEPTH, &f->values[result]);
        XrXirJsonArm item = lower_json_scalar_array_arm(c, type);
        if (item != XR_XIR_JSON_ARM_COUNT)
            return lower_emit_json_scalar_array(f, b, item, payload, &f->values[result]);
        XrXirJsonArm entry = lower_json_scalar_map_arm(c, type);
        if (entry != XR_XIR_JSON_ARM_COUNT)
            return lower_emit_json_scalar_map(f, b, entry, payload, &f->values[result]);
        if (xr_xir_type_is_nullable(c->source->types, type) || xir_json_encoding_union(c->source->types, type) ||
            xir_json_composite_array_element(c->source->types, type) != XR_XIR_UNIT ||
            xir_json_record_map_element(c->source->types, type) != XR_XIR_UNIT)
            return lower_emit_json_branch_encoder(f, b, type, payload, &f->values[result]);
        if (xir_json_nominal_record(c->source->types, type))
            return lower_emit_json_record(f, b, type, payload, XIR_JSON_ENCODING_DEPTH, false, &f->values[result]);
        XrXirJsonArm arm = inject ? xr_xir_json_inject_arm(c->source->types, type) : XR_XIR_JSON_NULL_ARM;
        if (inject && !lower_sum_operand(f, b, &payload, 0)) return false;
        XrLirInstruction construct = {.op = XR_LIR_SUM_NEW, .type = c->json_scalar, .bits = arm,
            .operands = inject ? &payload : NULL, .operand_count = inject, .source = lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &f->values[result]));
    }
    if (op->op == XR_XIR_ENUM_NEW) {
        XrXirType enum_type = op->type;
        if (!lower_receive_type(c, enum_type)) return false;
        XrLirType sum = lower_type(c, enum_type);
        if (!sum) return lower_unsupported(c, "enum construction has no tagged-sum carrier");
        if (op->immediate < 0 || op->args[0] > f->source->operand_count ||
            op->args[1] > f->source->operand_count - op->args[0]) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid enum construction operands");
            return false;
        }
        uint32_t count = op->args[1];
        XrLirValue *arguments = count ? lower_alloc(c, count, sizeof(*arguments)) : NULL;
        if (count && !arguments) return false;
        bool good = true;
        for (uint32_t n = 0; n < count && good; ++n)
            good = lower_value(f, f->source->operands[op->args[0] + n], &arguments[n]) &&
                lower_sum_operand(f, b, arguments, n);
        XrLirInstruction construct = {.op=XR_LIR_SUM_NEW, .type=sum,
            .bits=(uint64_t)op->immediate, .operands=arguments, .operand_count=count,
            .source=lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &f->values[result]));
        xr_free(arguments);
        return good;
    }
    if (op->op == XR_XIR_ENUM_TAG) {
        XrXirType enum_type = xr_xir_operand_type(f->source, op->args[0]);
        if (!lower_receive_type(c, enum_type)) return false;
        XrLirType sum = lower_type(c, enum_type);
        XrLirValue input = {0};
        if (!sum || !lower_value(f, op->args[0], &input)) return lower_unsupported(c, "enum tag has no tagged-sum carrier");
        return lower_enum_tag(f, b, input, &f->values[result]);
    }
    if (op->op == XR_XIR_ENUM_GET && op->type == XR_XIR_ERROR) {
        /* The Error field holds the worker's business error erased; the read
         * rebuilds the exact fieldless error its Task type names. */
        XrXirType error = lower_task_result_error(c, f->source, op);
        XrLirType sum = lower_type(c, xr_xir_operand_type(f->source, op->args[0]));
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        XrLirValue input = {0}, borrowed = {0}, erased = {0};
        if (!error || !sum || !xr_lir_sum_variants(c->module, sum, &fields, &field_count, &variants, &variant_count) ||
            variant_count <= XR_XIR_TASK_RESULT_ERROR || !variants[XR_XIR_TASK_RESULT_ERROR].field_count)
            return lower_unsupported(c, "TaskResult error read has no erased error field");
        uint64_t at = variants[XR_XIR_TASK_RESULT_ERROR].field_begin;
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirInstruction get = {.op=XR_LIR_SUM_GET, .type=fields[at].type, .bits=at,
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        XrLirInstruction exact = {.op=XR_LIR_TASK_ERROR_EXACT, .type=lower_type(c, error),
            .operands=&erased, .operand_count=1, .source=lower_call_point(c)};
        /* Like a PanicInfo read, the field is read through an owner of its own,
         * which the block releases. */
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &borrowed)) &&
            lower_managed_copy(f, b, borrowed, &erased) &&
            lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &exact, &f->values[result]));
    }
    if (op->op == XR_XIR_ENUM_GET) {
        XrXirType enum_type = xr_xir_operand_type(f->source, op->args[0]);
        if (!lower_receive_type(c, enum_type)) return false;
        XrLirType sum = lower_type(c, enum_type);
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        if (!sum || !xr_lir_sum_variants(c->module, sum, &fields, &field_count, &variants, &variant_count) ||
            op->immediate < 0 || (uint64_t)op->immediate >= variant_count)
            return lower_unsupported(c, "enum payload read has no tagged-sum variant");
        const XrLirSumVariant *variant = &variants[(uint32_t)op->immediate];
        XrXirTaskResultType observation = {0};
        if (!variant->field_count && op->type == XR_XIR_UNIT && !op->args[1] &&
            op->immediate == XR_XIR_TASK_RESULT_SUCCESS &&
            xr_xir_task_result_type_info(c->source->types, enum_type, &observation) &&
            observation.element == XR_XIR_UNIT)
            return true;
        if (op->args[1] >= variant->field_count)
            return lower_unsupported(c, "enum payload field is not in its variant");
        uint64_t at = (uint64_t)variant->field_begin + (uint64_t)op->args[1];
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirType field = fields[at].type == XR_LIR_JSON_CONTAINER ? lower_type(c, op->type) : fields[at].type;
        XrLirInstruction get = {.op=XR_LIR_SUM_GET, .type=field, .bits=at,
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        if (!lower_managed_type(c, field))
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &f->values[result]));
        /* The read borrows the field for this block only. The Checked value it
         * defines can outlive the block or the sum, so it takes its own owner. */
        XrLirValue borrowed = {0};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &get, &borrowed)) &&
            lower_managed_copy(f, b, borrowed, &f->values[result]);
    }
    if (op->op == XR_XIR_DATA_UNION_INJECT) {
        XrXirType union_type = op->type;
        XrXirType actual = xr_xir_operand_type(f->source, op->args[0]);
        XrLirValue input = {0};
        if (!lower_receive_type(c, union_type)) return false;
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirType carrier = lower_type(c, union_type);
        if (!carrier) return lower_unsupported(c, "data-union injection has no physical carrier");
        if (xr_xir_data_union_all_classes(c->source->types, union_type)) {
            /* Retaining retag: the member handle keeps its runtime class identity. */
            XrLirInstruction adopt = {.op=XR_LIR_CLASS_ADOPT, .type=carrier,
                .operands=&input, .operand_count=1, .source=lower_source(c)};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &adopt, &f->values[result]));
        }
        uint32_t variant = 0;
        if (!xr_xir_data_union_member_index(c->source->types, union_type, actual, &variant))
            return lower_unsupported(c, "data-union injection lost its exact member");
        if (!lower_sum_operand(f, b, &input, 0)) return false;
        XrLirInstruction construct = {.op=XR_LIR_SUM_NEW, .type=carrier,
            .bits=(uint64_t)variant, .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &construct, &f->values[result]));
    }
    if (op->op == XR_XIR_DATA_UNION_IS) {
        XrXirType union_type = xr_xir_operand_type(f->source, op->args[0]);
        XrXirType target = (XrXirType)op->immediate;
        XrLirValue input = {0};
        return lower_receive_type(c, union_type) && lower_value(f, op->args[0], &input) &&
            lower_data_union_test(f, b, union_type, target, input, &f->values[result]);
    }
    if (op->op == XR_XIR_DATA_UNION_GET) {
        XrXirType union_type = xr_xir_operand_type(f->source, op->args[0]);
        XrLirValue input = {0};
        return lower_receive_type(c, union_type) && lower_receive_type(c, op->type) &&
            lower_value(f, op->args[0], &input) &&
            lower_data_union_project(f, b, union_type, op->type, input, &f->values[result]);
    }
    if (f->source->blocks[b].frontier && (op->op == XR_XIR_CLASS_GET || op->op == XR_XIR_PROTECTED_SLOT_READ)) {
        const XrXirInstruction *field = lower_guarded_slot_field(c, f->source, b, op, f->local_uses);
        if (field) {
            if (field == op) return true;
            XrLirValue receiver;
            if (!lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &receiver))) return false;
            uint32_t frontier = f->source->blocks[b].frontier;
            XrLirInstruction read = {.op=XR_LIR_GUARDED_CLASS_SLOT_READ,.type=lower_type(c, op->type),.operands=&receiver,
                .operand_count=1,.bits=(uint64_t)field->immediate,.source=lower_source(c),
                .callee=lower_cleanup_target(f, &f->source->instructions[frontier - 1])};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &f->values[result]));
        }
    }
    bool class_new = op->op == XR_XIR_CLASS_NEW;
    bool class_field = op->op == XR_XIR_CLASS_GET;
    if (class_field && f->source->blocks[b].frontier && lower_class_i64_atomic_field(c, f->source, op) &&
        lower_class_atomic_rmw_site(c, f->source, b, op, f->local_uses)) return true;
    bool aggregate_new = class_new || op->op == XR_XIR_STRUCT_NEW || op->op == XR_XIR_TUPLE_NEW;
    if (aggregate_new || class_field || op->op == XR_XIR_STRUCT_GET || op->op == XR_XIR_TUPLE_FIELD) {
        uint32_t count = aggregate_new ? op->args[1] : 1;
        if (aggregate_new && (op->args[0] > f->source->operand_count ||
            count > f->source->operand_count - op->args[0])) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked aggregate operand range");
            return false;
        }
        XrLirValue *arguments = count ? lower_alloc(c, count, sizeof(*arguments)) : NULL;
        if (count && !arguments) return false;
        bool good = true;
        bool borrow_receiver = class_field && (f->source->blocks[b].frontier ||
            c->source->declarations->functions[c->function].cleanup_owner) &&
            (lower_cleanup_atomic_field(c, f->source, op) || lower_cleanup_class_i64_field(c, f->source, op));
        for (uint32_t n = 0; n < count && good; ++n)
            good = borrow_receiver ? lower_build(c, xr_lir_function_parameter(c->module, f->function, 0,
                &arguments[n])) : lower_value(f, aggregate_new ? f->source->operands[op->args[0] + n] : op->args[0], &arguments[n]);
        XrLirInstruction value = {.op=class_new ? XR_LIR_CLASS_NEW : class_field ? XR_LIR_CLASS_FIELD :
            aggregate_new ? XR_LIR_RECORD_NEW : XR_LIR_RECORD_FIELD,
            .type=lower_type(c, op->type), .operands=arguments, .operand_count=count,
            .bits=aggregate_new ? 0 : (uint64_t)op->immediate, .source=lower_source(c)};
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &value, &f->values[result]));
        xr_free(arguments);
        return good;
    }
    if (op->op == XR_XIR_RANGE_CHECK) {
        XrLirValue operands[3] = {{0}};
        for (uint32_t p = 0; p < 3; ++p)
            if (!lower_value(f, f->source->operands[op->args[0] + p], &operands[p])) return false;
        XrLirInstruction check = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT,
            .operands=operands, .operand_count=3, .source=lower_source(c)};
        return lower_build(c, xr_lir_range_operation(c->module, &check.intrinsic)) &&
            lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &check));
    }
    if (op->op == XR_XIR_NULLABLE_NONE || op->op == XR_XIR_NULLABLE_SOME ||
        op->op == XR_XIR_NULLABLE_IS_SOME || op->op == XR_XIR_NULLABLE_UNWRAP)
        return lower_nullable_instruction(f, b, i);
    /* The immediate indirect invocation owns the entire loan. */
    if (op->op == XR_XIR_PROTECTED_SLOT_REF) return true;
    if (op->op == XR_XIR_PROTECTED_SLOT_NEW || op->op == XR_XIR_PROTECTED_SLOT_READ) {
        XrLirValue input;
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirInstruction slot = {.op=op->op == XR_XIR_PROTECTED_SLOT_NEW ? XR_LIR_PROTECTED_SLOT_NEW : XR_LIR_PROTECTED_SLOT_READ,
            .type=lower_type(c, op->type),.operands=&input,.operand_count=1,.source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &slot, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_RUNES) {
        XrLirValue text = {0};
        if (!lower_value(f, op->args[0], &text)) return false;
        const XrLirInstruction cursor = {.op=XR_LIR_STRING_RUNES,.type=XR_LIR_ITERATOR_RUNE,
            .operands=&text,.operand_count=1,.source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &cursor, &f->values[result]));
    }
    if (op->op == XR_XIR_FIXED_ARRAY_NEW || op->op == XR_XIR_FIXED_ARRAY_GET ||
        op->op == XR_XIR_FIXED_ARRAY_LEN || op->op == XR_XIR_FIXED_ARRAY_UPDATE)
        return lower_fixed_instruction(f, b, i);
    if (op->op == XR_XIR_CLOCK_NANOS || op->op == XR_XIR_UTC_OFFSET_AT) {
        bool offset = op->op == XR_XIR_UTC_OFFSET_AT;
        XrLirValue seconds = {0};
        if (offset && !lower_value(f, op->args[0], &seconds)) return false;
        XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_I64,
            .callee=c->clocks[offset ? 3 : op->immediate - 1], .operands=offset ? &seconds : NULL,
            .operand_count=offset, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[result])) &&
            (!lower_task_recovered(f) || !lower_fail_point_blocks(f) || lower_fail_edge(f, b, 0));
    }
    if (op->op == XR_XIR_CONST_STRING) {
        const XrXirLiteral *input = &c->source->declarations->literals[op->immediate];
        XrLirLiteral literal = {0};
        if (!lower_build(c, xr_lir_add_literal(c->module, input->bytes, input->length, &literal))) return false;
        XrLirInstruction owned = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &owned, &f->values[result]));
    }
    if (op->op == XR_XIR_FUNCTION_WEAKEN) {
        if (lower_identity_callable(c, f->source, b, op)) return lower_value(f, op->args[0], &f->values[result]);
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirInstruction weaken = {.op=XR_LIR_FUNCTION_WEAKEN, .type=lower_type(c, op->type),
            .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &weaken, &f->values[result]));
    }
    if (op->op == XR_XIR_COPY &&
        !lower_managed_type(f->owner, lower_type(c, op->type)))
        return lower_value(f, op->args[0], &f->values[result]);
    if (op->op == XR_XIR_FUNCTION_REF) {
        if (lower_direct_worker_reference(c, &f->source->blocks[b], f->source, op)) {
            if (!lower_scope_reference_uses(c, f->source, &f->scope_reference_uses)) return false;
            if (lower_unused_scope_reference(c, f->source, i, f->scope_reference_uses)) return true;
        }
        uint32_t callee = (uint32_t)op->immediate, hidden = lower_hidden_state(c, callee);
        if (op->args[1] > UINT32_MAX - hidden) return lower_unsupported(c, "function capture count");
        uint32_t count = op->args[1] + hidden;
        XrLirValue *captures = lower_alloc(c, count, sizeof(*captures));
        if (count && !captures) return false;
        bool good = true;
        for (uint32_t p = 0; p < op->args[1] && good; ++p)
            good = lower_value(f, f->source->operands[op->args[0] + p], &captures[p]);
        if (hidden) captures[op->args[1]] = f->state;
        XrLirInstruction reference = {.op=XR_LIR_FUNCTION_REF, .type=lower_type(c, op->type),
            .callee=c->functions[callee], .operands=captures, .operand_count=count, .source=lower_source(c)};
        XirClosureStorage placement = XIR_CLOSURE_UNRESOLVED;
        if (good && xr_xir_compile_closure_placement(c->request->closed, c->function, result, &placement) != XR_XIR_OK)
            good = lower_unsupported(c, "function environment placement disappeared during emission");
        if (good && (placement == XIR_CLOSURE_OWNED || lower_capture_owns_atomic(c, op) ||
            lower_resumable_sendable_environment(c, op)))
            reference.bits = XR_LIR_CLOSURE_OWNED;
        if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &reference, &f->values[result]));
        xr_free(captures);
        return good;
    }
    if (op->op == XR_XIR_CALL_INTRINSIC) {
        XrLirOp operation = lower_intrinsic_operation(op);
        const XrNativeIntrinsicDeclaration *intrinsic = xr_xir_intrinsic(op->immediate);
        if (operation == XR_LIR_OP_INVALID || !intrinsic || op->args[0] > f->source->operand_count ||
            op->args[1] > f->source->operand_count - op->args[0])
            return lower_unsupported(c, xr_xir_op_name(op->op));
        XrLirValue args[3] = {{0}};
        uint32_t operand_count = op->args[1];
        for (uint32_t a = 0; a < operand_count; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        if (operation == XR_LIR_CALL) {
            uint32_t math = xr_xir_intrinsic_math_id(intrinsic);
            XrLirFunction target = math == XR_NATIVE_CALLABLE_MATH_ABS ? c->math_abs :
                c->math_externals[lower_math_external_kind(math)];
            XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_F64, .callee=target,
                .operands=args, .operand_count=operand_count, .source=lower_source(c)};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[result]));
        }
        if (operation == XR_LIR_STRING_TEST) {
            XrLirInstruction test = {.op=operation, .type=XR_LIR_I1,
                .operands=args, .operand_count=operand_count, .bits=lower_string_test_selector(intrinsic->implementation),
                .source=lower_source(c)};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &test, &f->values[result]));
        }
        XrLirInstruction slice = {.op=operation, .type=XR_LIR_STRING,
            .operands=args, .operand_count=3, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &slice, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_INDEX_OF) {
        if (op->args[1] != 3 || op->args[0] > f->source->operand_count ||
            op->args[1] > f->source->operand_count - op->args[0])
            return lower_unsupported(c, "invalid String indexOf operand range");
        XrLirValue args[3] = {{0}};
        for (uint32_t a = 0; a < 3; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        XrLirInstruction search = {.op=XR_LIR_STRING_INDEX_OF, .type=XR_LIR_I64,
            .operands=args, .operand_count=3, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &search, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_REPLACE) {
        if (op->args[1] != 3 || op->args[0] > f->source->operand_count ||
            op->args[1] > f->source->operand_count - op->args[0] || op->immediate < 0 || op->immediate > 1)
            return lower_unsupported(c, "invalid String replace operand range");
        XrLirValue args[3] = {{0}};
        for (uint32_t a = 0; a < 3; ++a)
            if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
        XrLirInstruction replace = {.op=XR_LIR_STRING_REPLACE, .type=XR_LIR_STRING,
            .operands=args, .operand_count=3, .bits=(uint64_t)op->immediate, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &replace, &f->values[result]));
    }
    if (op->op == XR_XIR_LT_STRING || op->op == XR_XIR_LE_STRING ||
        op->op == XR_XIR_GT_STRING || op->op == XR_XIR_GE_STRING) {
        XrLirValue args[2] = {{0}};
        for (uint32_t a = 0; a < 2; ++a)
            if (!lower_value(f, op->args[a], &args[a])) return false;
        XrLirInstruction order = {.op=XR_LIR_STRING_ORDER, .type=XR_LIR_I1,
            .operands=args, .operand_count=2, .predicate=lower_predicate(op), .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &order, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_LAST_INDEX_OF) {
        XrLirValue args[2] = {{0}};
        for (uint32_t a = 0; a < 2; ++a)
            if (!lower_value(f, op->args[a], &args[a])) return false;
        XrLirInstruction search = {.op=XR_LIR_STRING_LAST_INDEX_OF, .type=XR_LIR_I64,
            .operands=args, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &search, &f->values[result]));
    }
    if (op->op == XR_XIR_STRING_LEN || op->op == XR_XIR_I64_TRY_PARSE || op->op == XR_XIR_F64_TRY_PARSE ||
        op->op == XR_XIR_BOOL_TRY_PARSE) {
        XrLirValue input = {0};
        if (!lower_value(f, op->args[0], &input)) return false;
        XrLirInstruction instruction = {
            .op=op->op == XR_XIR_STRING_LEN ? XR_LIR_STRING_LEN :
                op->op == XR_XIR_I64_TRY_PARSE ? XR_LIR_I64_TRY_PARSE :
                op->op == XR_XIR_BOOL_TRY_PARSE ? XR_LIR_BOOL_TRY_PARSE : XR_LIR_F64_TRY_PARSE,
            .type=lower_type(c, op->type), .operands=&input, .operand_count=1, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]));
    }
    if ((op->op == XR_XIR_COPY && lower_managed_type(f->owner, lower_type(c, op->type))) ||
        op->op == XR_XIR_TO_STRING || op->op == XR_XIR_CONCAT_STRING) {
        XrLirValue args[2] = {{0}};
        uint32_t count = op->op == XR_XIR_CONCAT_STRING ? 2u : 1u;
        for (uint32_t a = 0; a < count; ++a) if (!lower_value(f, op->args[a], &args[a])) return false;
        if (op->op == XR_XIR_TO_STRING && xr_lir_display_type(c->module, lower_type(c, xr_xir_operand_type(f->source, op->args[0]))))
            return lower_display(f, b, args[0], &f->values[result]);
        XrLirType output = lower_type(c, op->type);
        XrXirType physical_input = xr_xir_operand_type(f->source, op->args[0]);
        if (op->op == XR_XIR_TO_STRING && lower_widen_for_text(physical_input)) {
            if (!lower_widen_integer(f, b, &args[0])) return false;
            physical_input = XR_XIR_I64;
        }
        bool ancestor_view = physical_input != op->type &&
            xr_xir_class_is_subtype(c->source->types, physical_input, op->type);
        XrLirInstruction owned = {.op = op->op == XR_XIR_COPY ?
            (ancestor_view ? XR_LIR_CLASS_ADOPT : lower_retain_operation(output)) :
            op->op == XR_XIR_CONCAT_STRING ? XR_LIR_STRING_CONCAT :
            physical_input == XR_XIR_I64 ? XR_LIR_STRING_I64 :
            physical_input == XR_XIR_F64 ? XR_LIR_STRING_F64 :
            physical_input == XR_XIR_RUNE ? XR_LIR_STRING_RUNE : XR_LIR_STRING_RETAIN,
            .type=lower_type(c, op->type), .operands=args, .operand_count=count, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &owned, &f->values[result]));
    }
    XrLirInstruction instruction = {.op = lower_operation(f, op),
                                    .type = lower_type(c, op->type),
                                    .predicate = lower_predicate(op),
                                    .source = lower_source(c)};
    XrLirValue operands[2] = {{0}};
    if (instruction.op == XR_LIR_CONST) {
        instruction.bits = (uint64_t) op->immediate;
        if (instruction.type >= XR_LIR_I8 && instruction.type < XR_LIR_I64) {
            /* Checked signed constants carry a sign-extended value. LIR
             * constants carry just the declared width's bits. */
            unsigned width = 8u << (unsigned)(instruction.type - XR_LIR_I8);
            instruction.bits &= (UINT64_C(1) << width) - 1;
        }
    } else {
        instruction.operand_count =
            op->op == XR_XIR_NEG_FLOAT || op->op == XR_XIR_CONVERT_NUMBER ||
            op->op == XR_XIR_INTEGER_TO_RUNE || op->op == XR_XIR_RUNE_TO_INTEGER ||
            op->op == XR_XIR_RUNE_IS_LETTER || op->op == XR_XIR_RUNE_IS_NUMBER ||
            op->op == XR_XIR_RUNE_IS_ALPHANUMERIC || op->op == XR_XIR_RUNE_IS_WHITESPACE ? 1u : 2u;
        for (uint32_t a = 0; a < instruction.operand_count; ++a)
            if (!lower_value(f, op->args[a], &operands[a]))
                return false;
        if (instruction.op == XR_LIR_DIV || instruction.op == XR_LIR_REM) {
            /* Split at the division itself. The narrowing cast belongs only
             * to the success path, even if the caller discards the result. */
            bool narrow = instruction.type != XR_LIR_I64;
            if (narrow && (!lower_widen_integer(f, b, &operands[0]) || !lower_widen_integer(f, b, &operands[1])))
                return false;
            XrLirInstruction wide = {.op = instruction.op, .type = XR_LIR_I64,
                .operand_count = 2, .operands = operands, .source = instruction.source};
            XrLirValue value = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &wide, &value)) ||
                (!lower_cleanup_nonzero(c, f->source, b, op->args[1]) && !lower_fail_edge(f, b, 0)))
                return false;
            if (!narrow) {
                f->values[result] = value;
                return true;
            }
            /* Signed MIN / -1 wraps and MIN % -1 remains zero. */
            instruction.op = XR_LIR_INTCAST;
            instruction.operand_count = 1;
            operands[0] = value;
        }
        if (instruction.op == XR_LIR_FTOI && xr_xir_operand_type(f->source, op->args[0]) == XR_XIR_F32) {
            /* Every finite binary32 value widens exactly. Keep the checked
             * conversion and its failure location on the binary64 path. */
            XrLirInstruction widen = {.op = XR_LIR_FCAST, .type = XR_LIR_F64,
                .operand_count = 1, .operands = operands, .source = instruction.source};
            XrLirValue widened = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &widen, &widened)))
                return false;
            operands[0] = widened;
        }
        XrXirType optional = lower_nullable_equality_type(f, op);
        if (optional != XR_XIR_UNIT)
            return lower_emit_nullable_equality(f, b, optional, operands, 2, instruction.predicate, &f->values[result]);
        if (op->op == XR_XIR_EQUAL && lower_payloadless_enum_equality(f, op))
            for (uint32_t a = 0; a < 2; ++a)
                if (!lower_enum_tag(f, b, operands[a], &operands[a])) return false;
        instruction.operands = operands;
    }
    if (!instruction.op)
        return lower_unsupported(c, xr_xir_op_name(op->op));
    return lower_build(
        c, xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]));
}

static bool lower_array_borrow(LowerFunction *f, uint32_t b, XrLirValue *value) {
    Lower *c = f->owner;
    const XrLirValueData *input = &c->module->functions[f->function.id - 1].values[value->id - 1];
    XrLirType type = input->type;
    if (type == XR_LIR_ARRAY_REF) return true;
    if (type == XR_LIR_STATE_REF && xr_lir_internal_state_byte_sender_array(c->module,
        input->state_reference.array_element, input->state_reference.mutable))
        return lower_unsupported(c, "mutable borrow of module byte-sender array");
    XrLirInstruction borrow = {.op=XR_LIR_ARRAY_BORROW, .type=XR_LIR_ARRAY_REF,
        .operands=value, .operand_count=1, .source=lower_source(c)};
    XrLirValue output = {0};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, &output))) return false;
    *value = output;
    return true;
}

static bool lower_class_ref_borrow(LowerFunction *f, uint32_t b, XrLirType reference, XrLirValue *argument,
    XrLirValue *arguments, uint32_t count) {
    Lower *c = f->owner;
    const XrLirValueData *actual = &c->module->functions[f->function.id - 1].values[argument->id - 1];
    if (actual->type == reference) return true;
    if (actual->type != XR_LIR_STATE_REF || !actual->state_reference.mutable ||
        actual->state_reference.payload != xr_lir_class_ref_payload(c->module, reference))
        return lower_unsupported(c, "Class ref requires the original mutable Class State binding");
    XrLirValue state = *argument;
    XrLirInstruction borrow = {.op=XR_LIR_CLASS_REF_STATE, .type=reference,
        .operands=&state, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, argument)) &&
        lower_fail_runtime_forward(f, b, arguments, count);
}

static bool lower_map_borrow(LowerFunction *f, uint32_t b, XrLirValue *value) {
    Lower *c = f->owner;
    XrLirType type = c->module->functions[f->function.id - 1].values[value->id - 1].type;
    if (type == XR_LIR_MAP_STRING_I64_REF) return true;
    XrLirInstruction borrow = {.op=XR_LIR_MAP_BORROW, .type=XR_LIR_MAP_STRING_I64_REF,
        .operands=value, .operand_count=1, .source=lower_source(c)};
    XrLirValue output = {0};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, &output))) return false;
    *value = output; return true;
}

static bool lower_set_borrow(LowerFunction *f, uint32_t b, XrLirValue *value) {
    Lower *c = f->owner;
    XrLirType type = c->module->functions[f->function.id - 1].values[value->id - 1].type;
    if (type == XR_LIR_SET_I64_REF) return true;
    XrLirInstruction borrow = {.op=XR_LIR_SET_BORROW, .type=XR_LIR_SET_I64_REF,
        .operands=value, .operand_count=1, .source=lower_source(c)};
    XrLirValue output = {0};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &borrow, &output))) return false;
    *value = output; return true;
}
/* A function of no parameters whose whole body returns one String literal,
 * which is the shape of a literal parameter default. Its result is a fresh
 * owner of that literal, exactly what the literal itself produces. */
static bool lower_literal_thunk(const Lower *c, uint32_t callee, uint32_t *literal) {
    if (!c->source || callee >= c->source->function_count || !c->source->declarations) return false;
    const XrXirFunction *body = &c->source->functions[callee];
    if (body->parameter_count || body->result != XR_XIR_STRING || body->block_count != 1 ||
        body->instruction_count != 2 || !body->blocks || !body->instructions ||
        body->blocks[0].first || body->blocks[0].count != 2 || body->blocks[0].frontier ||
        lower_hidden_state(c, callee) || lower_core_builtin(c, callee)) return false;
    const XrXirInstruction *value = &body->instructions[0], *ret = &body->instructions[1];
    if (value->op != XR_XIR_CONST_STRING || ret->op != XR_XIR_RETURN || ret->args[0] != 0 ||
        value->immediate < 0 || (uint64_t)value->immediate >= c->source->declarations->literal_count) return false;
    *literal = (uint32_t)value->immediate;
    return true;
}

static bool lower_managed_append_worker(Lower *c, uint32_t index, XrLirFunction *out) {
    if (!c->checked_append_targets)
        c->checked_append_targets = lower_alloc(c, c->source->function_count, sizeof(*c->checked_append_targets));
    if (!c->checked_append_targets) return false;
    XrLirFunction *target = &c->checked_append_targets[index];
    if (!target->id) {
        char name[48];
        int n = snprintf(name, sizeof(name), "f%u_checked_class_append", index);
        XrLirType receiver = lower_type(c, c->source->functions[index].parameters[0]);
        XrLirFunctionSpec spec = {.name=name,.name_length=(size_t)n,.parameters=&receiver,
            .parameter_count=1,.result=XR_LIR_U64};
        if (n < 0 || (size_t)n >= sizeof(name) ||
            !lower_build(c, xr_lir_declare_function(c->module, &spec, target))) return false;
    }
    *out = *target;
    return true;
}

static bool lower_checked_append_call(LowerFunction *f, uint32_t block, uint32_t index) {
    Lower *c = f->owner;
    XrLirFunction target;
    XrLirValue receiver;
    if (!lower_managed_append_worker(c, index, &target) ||
        !lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &receiver))) return false;
    LowerGuardOwners owners = {.class_receiver=f->values[0].id,.class_parameter_type=lower_type(c, f->source->parameters[0])};
    XrLirInstruction check = {.op=XR_LIR_CHECKED_DIRECT_CALL,.type=XR_LIR_UNIT,.callee=target,
        .operands=&receiver,.operand_count=1,.source=lower_call_point(c)};
    bool good = lower_guard_owners(f, f->blocks[block], &owners) &&
        lower_checked_managed(f, block, 0, check, &owners);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return good;
}

/* Project canonical storage at the real call site. Its continuation owns
 * the source point, all incoming homes and the exact result shape. */
static bool lower_net_wait(LowerFunction *f, uint32_t b, uint32_t i, uint32_t native) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    const XrXirFunction *callee = &c->source->functions[op->immediate];
    const bool server = native == XR_NATIVE_CALLABLE_NET_TLS_SERVER_HANDSHAKE_CONTEXT;
    const XrXirTypeNode *wrapper = xr_xir_type_node(c->source->types, callee->parameters[server ? 1 : 0]);
    const uint32_t *inputs = f->source->operands + op->args[0];
    XrLirValue owner = {0}, operands[5] = {{0}};
    const XrLirSource source = lower_source_at(c, true);
    XrLirInstruction project = {.op=XR_LIR_CLASS_FIELD,.type=lower_type(c, wrapper->nominal.fields[0]),
        .operands=&owner,.operand_count=1,.source=source};
    XrLirOp operation = XR_LIR_NET_ACCEPT;
    if (server || native == XR_NATIVE_CALLABLE_NET_TLS_HANDSHAKE) operation = XR_LIR_NET_TLS_HANDSHAKE;
    if (native == XR_NATIVE_CALLABLE_NET_TLS_READ_OWNED) operation = XR_LIR_NET_TLS_READ_OWNED;
    if (native == XR_NATIVE_CALLABLE_NET_TCP_READ_OWNED) operation = XR_LIR_NET_TCP_READ_OWNED;
    if (native == XR_NATIVE_CALLABLE_NET_STREAM_READ_OWNED) operation = XR_LIR_NET_STREAM_READ_OWNED;
    if (xir_net_read_into(native)) operation = XR_LIR_NET_READ_INTO;
    if (xir_net_write(native)) operation = XR_LIR_NET_WRITE;
    if (xir_net_udp_send(native)) operation = XR_LIR_NET_UDP_SEND;
    XrLirInstruction wait = {
        .op=operation,
        .type=lower_type(c, op->type),.operands=operands,.operand_count=op->args[1],.bits=native,.source=source};
    if (!lower_value(f, inputs[server ? 1 : 0], &owner) ||
        !lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &project, &operands[0]))) return false;
    for (uint32_t p = 1; p < op->args[1]; ++p)
        if (!lower_value(f, inputs[server && p == 1 ? 0 : p], &operands[p])) return false;
    LowerUdpWrapper forwarding;
    if (native == XR_NATIVE_CALLABLE_NET_UDP_RECEIVE && lower_udp_receive_wrapper(c, (uint32_t)op->immediate, &forwarding)) {
        const uint32_t deadline_state = lower_hidden_state(c, forwarding.deadline);
        const uint32_t result_state = lower_hidden_state(c, forwarding.result);
        if ((deadline_state || result_state) && !f->state.id)
            return lower_unsupported(c, "UDP wrapper requires its caller's execution capability");
        XrLirValue before[] = {operands[2], f->state};
        XrLirInstruction deadline = {.op=XR_LIR_CALL,.type=XR_LIR_I64,.callee=c->functions[forwarding.deadline],
            .operands=before,.operand_count=1 + deadline_state,.source=source};
        XrLirValue limit = {0}, count = {0};
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &deadline, &limit))) return false;
        /* One source call expands into a deadline, a wait and a result
         * conversion. Each has its own failure and owner frontier. */
        bool landed = lower_task_recovered(f) && lower_fail_point_blocks(f);
        if (landed && !lower_fail_edge_forward(f, b, 0, operands, wait.operand_count)) return false;
        operands[2] = limit;
        wait.type = XR_LIR_I64;
        if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &wait, &count))) return false;
        if (landed && (!lower_fail_edge(f, b, 0) || !lower_value(f, inputs[0], &owner))) return false;
        XrLirValue pair[] = {owner, count, f->state};
        XrLirInstruction result = {.op=XR_LIR_CALL,.type=lower_type(c, op->type),.callee=c->functions[forwarding.result],
            .operands=pair,.operand_count=2 + result_state,.source=source};
        XrLirValue *value = &f->values[f->source->parameter_count + i];
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &result, value)) &&
            (!landed || lower_fail_edge(f, b, value->id));
    }
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &wait,
        &f->values[f->source->parameter_count + i]));
}

/* One PRINT writes the whole line. A value without a PRINT format first
 * becomes its display String, which PRINT borrows like any other String. */
static bool lower_print(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    XrLirValue *operands = lower_alloc(c, op->args[1], sizeof(*operands));
    if (!operands) return false;
    bool good = true;
    for (uint32_t a = 0; a < op->args[1] && good; ++a) {
        uint32_t value = f->source->operands[op->args[0] + a];
        good = lower_value(f, value, &operands[a]);
        if (!good) break;
        XrXirType type = xr_xir_operand_type(f->source, value);
        if (lower_widen_for_text(type)) good = lower_widen_integer(f, b, &operands[a]);
        else if (!lower_print_direct(type)) {
            XrLirValue text = {0};
            good = lower_display(f, b, operands[a], &text);
            operands[a] = text;
            /* Each conversion is a separate allocation. Earlier arguments
             * remain live for PRINT only on the success edge. */
            if (good && lower_task_recovered(f))
                good = lower_fail_edge_forward(f, b, text.id, operands, a + 1);
        }
    }
    XrLirInstruction print = {.op=XR_LIR_PRINT, .type=XR_LIR_UNIT,
        .operands=operands, .operand_count=op->args[1], .source=lower_source(c)};
    good = good && lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &print));
    xr_free(operands);
    return good;
}

static bool lower_call(LowerFunction *f, uint32_t b, uint32_t i) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    if (op->args[0] > f->source->operand_count ||
        op->args[1] > f->source->operand_count - op->args[0]) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked call argument range");
        return false;
    }
    if (op->op == XR_XIR_CALL_INDIRECT && i > f->source->blocks[b].first && op->args[1] == 1 &&
        f->source->operands[op->args[0]] == f->source->parameter_count + i - 1 &&
        op[-1].op == XR_XIR_PROTECTED_SLOT_REF) {
        if (op->type != XR_XIR_I64 && op->type != XR_XIR_BOOL)
            return lower_unsupported(c, "protected scalar write callback result");
        uint32_t frontier = f->source->blocks[b].frontier;
        if (frontier) {
            const XrXirInstruction *field = lower_guarded_slot_field(c, f->source, b, op, f->local_uses);
            if (!field) return lower_unsupported(c, "protected edit requires an immutable slot and a single writer release");
            XrLirValue operands[2];
            if (!lower_value(f, (uint32_t)op->immediate, &operands[0]) ||
                !lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &operands[1]))) return false;
            XrLirInstruction call = {.op=XR_LIR_GUARDED_CLASS_SLOT_WRITE, .type=lower_type(c, op->type),
                .operands=operands, .operand_count=2, .bits=(uint64_t)field->immediate, .source=lower_source(c),
                .callee=lower_cleanup_target(f, &f->source->instructions[frontier - 1])};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[f->source->parameter_count + i]));
        }
        XrLirValue operands[2];
        if (!lower_value(f, (uint32_t)op->immediate, &operands[0]) ||
            !lower_value(f, op[-1].args[0], &operands[1])) return false;
        XrLirInstruction call = {.op=XR_LIR_PROTECTED_I64_CALL, .type=lower_type(c, op->type),
            .operands=operands, .operand_count=2, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call,
            &f->values[f->source->parameter_count + i]));
    }
    const uint32_t once = lower_once_call(c, op);
    if (op->op == XR_XIR_CALL && (op->type == XR_XIR_I64 || op->type == XR_XIR_UNIT) && op->args[1] == 1 &&
        op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count) {
        uint32_t value = f->source->operands[op->args[0]];
        const XrXirInstruction *field = NULL;
        const XrXirInstruction *root = lower_class_i64_projection(c, f->source,
            lower_place_definition(f->source, value), &field);
        uint32_t target = (uint32_t)op->immediate;
        if (root && c->functions[target].id) {
            const XrLirFunctionData *callee = &c->module->functions[c->functions[target].id - 1];
            XrXirEffect effect;
            if (callee->parameter_count != 1 || callee->parameter_types[0] != XR_LIR_I64_REF ||
                xr_xir_compile_specialization_suspend(c->request->closed, target, &effect) != XR_XIR_OK ||
                effect != XR_XIR_EFFECT_NONE)
                return lower_unsupported(c, "class integer field reference requires a verified synchronous target");
            XrLirValue receiver = {0};
            if (!lower_value(f, root->args[0], &receiver)) return false;
            XrLirInstruction call = {.op=XR_LIR_CLASS_I64_REF_CALL,.type=lower_type(c, op->type),
                .callee=c->functions[target],.operands=&receiver,.operand_count=1,
                .bits=(uint64_t)field->immediate,.source=lower_source(c)};
            if (call.type == XR_LIR_UNIT)
                return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &call));
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &call,
                &f->values[f->source->parameter_count + i]));
        }
    }
    if (once) {
        /* The caller owns the continuation and restores its homes before acquiring the token. */
        const bool acquire = once == XR_NATIVE_CALLABLE_SYS_ONCE_ACQUIRE;
        XrLirValue gate = {0};
        if (acquire && !lower_value(f, f->source->operands[op->args[0]], &gate)) return false;
        XrLirInstruction call = {.op=acquire ? XR_LIR_HOST_ONCE_ACQUIRE : XR_LIR_HOST_ONCE_GATE,
            .type=acquire ? XR_LIR_UNIT : XR_LIR_ATOMIC_BOOL,.operands=acquire ? &gate : NULL,
            .operand_count=acquire ? 1u : 0u,.bits=once,.source=lower_source_at(c, true)};
        return lower_build(c, acquire ? xr_lir_emit_effect(c->module, f->blocks[b], &call) :
            xr_lir_emit_value(c->module, f->blocks[b], &call, &f->values[f->source->parameter_count + i]));
    }
    uint32_t net_wait = lower_net_wait_call(c, op);
    if (net_wait) return lower_net_wait(f, b, i, net_wait);
    XrLirArrayOperation aggregate = lower_task_aggregate(c,op);
    if (aggregate) {
        XrLirValue array={0};
        uint32_t intrinsic=0;
        XrLirType task=lower_type(c,op->type);
        XrLirType element=lower_array_element(c,c->source->functions[op->immediate].parameters[0]);
        if (!lower_value(f,f->source->operands[op->args[0]],&array) ||
            !lower_build(c,xr_lir_array_operation(c->module,element,aggregate,&intrinsic))) return false;
        XrLirInstruction begin={.op=XR_LIR_CALL_INTRINSIC,.type=task,.intrinsic=intrinsic,
            .operands=&array,.operand_count=1,.source=lower_source(c)};
        return lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&begin,&f->values[f->source->parameter_count+i]));
    }
    if (op->op == XR_XIR_PRINT) return lower_print(f, b, op);
    uint32_t frontier = f->source->blocks[b].frontier;
    const LowerClassCall *process_wait = lower_cleanup_process_wait(c, f->source, i, frontier);
    if (process_wait && (!lower_task_recovered(f) || lower_scope_pipe_chain(c, f->source, frontier))) {
        XrLirValue process;
        if (!lower_value(f, process_wait->receiver, &process)) return false;
        XrLirInstruction check = {.op=XR_LIR_CHECKED_PROCESS_WAIT,.type=XR_LIR_I64,
            .operands=&process,.operand_count=1,.source=lower_source(c)};
        LowerGuardOwners owners = {.class_receiver=process.id};
        if (lower_scope_pipe_chain(c, f->source, frontier) &&
            !lower_value(f, f->source->parameter_count + frontier, &owners.scope_process)) return false;
        bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
            lower_checked_managed(f, b, f->source->parameter_count + i, check, &owners);
        xr_free(owners.types);
        xr_free(owners.values);
        xr_free(owners.forward);
        return good;
    }
    if (lower_lexical_defer_frontier(f->source, frontier)) {
        uint32_t capture_fields = lower_task_recovered(f) ? 0 : lower_capture_constructor(c, op);
        if (capture_fields) {
            XrLirValue args[5];
            for (uint32_t a = 0; a < capture_fields; ++a)
                if (!lower_value(f, f->source->operands[op->args[0] + a], &args[a])) return false;
            XrLirInstruction check = {.op=XR_LIR_CHECKED_CAPTURE_NEW,.type=lower_type(c, op->type),
                .operands=args,.operand_count=capture_fields,.source=lower_source(c)};
            LowerGuardOwners owners = {.byte_arrays=true,.capture_carriers=capture_fields == 5,
                .capture_classes=capture_fields == 5};
            bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
                lower_checked_managed(f, b, f->source->parameter_count + i, check, &owners);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
            return good;
        }
        uint32_t receiver;
        uint32_t endpoint = lower_cleanup_pipe_endpoint(c, f->source, i, &receiver);
        if (endpoint) {
            XrLirValue pipe = {0};
            if (!lower_value(f, receiver, &pipe)) return false;
            XrLirInstruction read = {.op=XR_LIR_CLASS_FIELD,.type=XR_LIR_I64,.bits=endpoint - 1,
                .operands=&pipe,.operand_count=1,.source=lower_source(c)};
            return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read,
                &f->values[f->source->parameter_count + i]));
        }
        const LowerClassCall *pipe_read = lower_cleanup_pipe_read(c, f->source, i, frontier);
        if (pipe_read && !lower_task_recovered(f)) {
            XrLirValue pipe, args[2];
            if (!lower_value(f, pipe_read->receiver, &pipe) ||
                !lower_value(f, f->source->operands[op->args[0]], &args[1])) return false;
            XrLirInstruction field = {.op=XR_LIR_CLASS_FIELD,.type=XR_LIR_I64,
                .operands=&pipe,.operand_count=1,.source=lower_source(c)};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &field, &args[0]))) return false;
            XrLirInstruction check = {.op=XR_LIR_CHECKED_PIPE_READ,.type=lower_type(c, op->type),
                .operands=args,.operand_count=2,.source=field.source};
            LowerGuardOwners owners = {.class_receiver=pipe.id,.byte_arrays=true};
            bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
                lower_checked_managed(f, b, f->source->parameter_count + i, check, &owners);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
            return good;
        }
        uint32_t pipe_constructor = lower_cleanup_pipe_constructor(c, op);
        uint32_t pipe_call = pipe_constructor ? pipe_constructor : lower_cleanup_pipe_wrapper(c, op);
        uint32_t exec_spawn = lower_cleanup_exec_spawn(c, op);
        if (!lower_task_recovered(f) && (pipe_call || exec_spawn || lower_cleanup_pipe_open(c, op))) {
            XrLirValue args[3] = {{0}};
            uint32_t count = exec_spawn ? 3u : pipe_constructor ? 2u : 0u;
            for (uint32_t n = 0; n < count; ++n)
                if (!lower_value(f, f->source->operands[op->args[0] + n], &args[n])) return false;
            bool capture_open = !pipe_call && !exec_spawn &&
                c->source->declarations->functions[op->immediate].native_callable == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN;
            LowerGuardOwners owners = {.capture_carriers=capture_open || exec_spawn};
            XrLirInstruction check = {.op=exec_spawn ? XR_LIR_CHECKED_EXEC_SPAWN :
                pipe_call ? XR_LIR_CHECKED_PIPE_CALL :
                capture_open ? XR_LIR_CHECKED_EXEC_PIPE_OPEN : XR_LIR_CHECKED_PIPE_OPEN,
                .operands=count ? args : NULL,.operand_count=count,
                .type=lower_type(c, op->type),.source=lower_call_point(c)};
            if (exec_spawn) check.callee = c->functions[exec_spawn - 1];
            else if (pipe_call) check.callee = c->functions[pipe_call - 1];
            else check.bits = capture_open ? XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN : XR_NATIVE_CALLABLE_SYS_PIPE_OPEN;
            bool good = lower_guard_owners(f, f->blocks[b], &owners) &&
                lower_checked_managed(f, b, f->source->parameter_count + i, check, &owners);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
            return good;
        }
        if (lower_guarded_call(c, f->source, op, frontier)) {
            XrLirValue arguments[3];
            if (!lower_build(c, xr_lir_function_parameter(c->module, f->function, 1, &arguments[0])) ||
                !lower_build(c, xr_lir_function_parameter(c->module, f->function, 0, &arguments[1]))) return false;
            XrLirInstruction guarded = {.op=XR_LIR_GUARDED_UNIT_CALL,.type=XR_LIR_UNIT,
                .operands=arguments,.operand_count=2,.source=lower_source(c),
                .callee=lower_cleanup_target(f, &f->source->instructions[frontier - 1])};
            if (op->type == XR_XIR_I64 || op->type == XR_XIR_BOOL) {
                if (!lower_value(f, f->source->operands[op->args[0]], &arguments[2])) return false;
                guarded.op = XR_LIR_GUARDED_I64_CALL;
                guarded.type = lower_type(c, op->type);
                guarded.operand_count = 3;
                return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &guarded,
                    &f->values[f->source->parameter_count + i]));
            }
            return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &guarded));
        }
        uint32_t target = lower_managed_append_target(c, f->source, op, frontier);
        if (target && !lower_task_recovered(f)) return lower_checked_append_call(f, b, target - 1);
    }
    const LowerClassCall *method = lower_class_call(c,c->function,i);
    uint32_t thunk = 0;
    if (op->op == XR_XIR_CALL && !method && !op->args[1] && op->type == XR_XIR_STRING &&
        lower_literal_thunk(c, (uint32_t)op->immediate, &thunk)) {
        const XrXirLiteral *input = &c->source->declarations->literals[thunk];
        XrLirLiteral literal = {0};
        if (!lower_build(c, xr_lir_add_literal(c->module, input->bytes, input->length, &literal))) return false;
        XrLirInstruction owned = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING,
            .bits=literal.id, .source=lower_source(c)};
        return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &owned,
            &f->values[f->source->parameter_count + i]));
    }
    bool indirect = op->op == XR_XIR_CALL_INDIRECT && !method;
    bool spawn = xr_xir_op_is_spawn(op->op);
    bool scoped = xr_xir_op_is_scoped_spawn(op->op);
    bool direct = op->op == XR_XIR_CALL || spawn || method;
    uint32_t callee_index = method ? method->callee - 1 : (uint32_t)op->immediate;
    uint32_t parameters = op->args[1] + (method ? 1u : 0u);
    XrLirFunction selected = direct ? c->functions[callee_index] : (XrLirFunction){0};
    if (op->op == XR_XIR_CALL && !method && lower_call_outside(f, b) && c->fast_twins &&
        c->fast_twins[callee_index].id)
        selected = c->fast_twins[callee_index];
    uint32_t hidden = direct && !spawn ? lower_hidden_state(c,callee_index) : 0;
    if (method && !lower_class_dispatch(f,method,op,&selected,&hidden)) return false;
    if (hidden > UINT32_MAX - parameters) return lower_unsupported(c, "module argument count");
    if (indirect && parameters == UINT32_MAX) return lower_unsupported(c, "indirect argument count");
    uint32_t count = parameters + hidden + indirect;
    XrLirValue *arguments = lower_alloc(c, count, sizeof(*arguments));
    if (count && !arguments)
        return false;
    bool good = true;
    if (method) good = lower_value(f,method->receiver,&arguments[0]);
    else if (indirect) good = lower_value(f, (uint32_t)op->immediate, &arguments[0]);
    for (uint32_t a = 0; good && a < op->args[1]; ++a)
        if (!lower_value(f, f->source->operands[op->args[0] + a], &arguments[a + (indirect || method)])) {
            good = false;
            break;
        }
    if (good && direct && !spawn) {
        const XrLirFunctionData *callee = &c->module->functions[selected.id - 1];
        for (uint32_t a = 0; a < parameters && good; ++a)
            if (callee->parameter_types[a] == XR_LIR_ARRAY_REF)
                good = lower_array_borrow(f, b, &arguments[a]);
            else if(callee->parameter_types[a]==XR_LIR_SET_I64_REF)
                good=lower_set_borrow(f,b,&arguments[a]);
            else if (callee->parameter_types[a] == XR_LIR_MAP_STRING_I64_REF)
                good = lower_map_borrow(f, b, &arguments[a]);
            else if (callee->parameter_types[a] == XR_LIR_STRING_REF)
                good = lower_string_borrow(f, b, &arguments[a]);
    }
    if (good && !method && lower_direct_call(c, c->function, i))
        good = lower_consuming_call(f, b, op, arguments, &selected);
    if (hidden && good) {
        arguments[parameters] = f->state;
        if (!f->state.id) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "stateful call lacks its execution capability");
            good = false;
        }
    }
    if (good && direct && !spawn) {
        for (uint32_t a = 0; a < parameters && good; ++a) {
            XrLirType formal = c->module->functions[selected.id - 1].parameter_types[a];
            if (xr_lir_class_ref_payload(c->module, formal))
                good = lower_class_ref_borrow(f, b, formal, &arguments[a], arguments, count);
        }
    }
    XrLirInstruction call = {
        .op = scoped ? XR_LIR_SCOPED_GO : spawn ? XR_LIR_GO : indirect ? XR_LIR_CALL_INDIRECT : XR_LIR_CALL,
        .bits = spawn ? (uint64_t)(c->worker_modes[callee_index] - 1) |
            (xr_xir_op_is_main_spawn(op->op) ? XR_LIR_GO_MAIN : 0) |
            (xr_xir_op_is_background_spawn(op->op) ? XR_LIR_GO_BACKGROUND : 0) |
            (xr_xir_op_is_pinned_spawn(op->op) ? XR_LIR_GO_PINNED : 0) |
            (xr_xir_type_is_thread(c->source->types, op->type) ? XR_LIR_GO_THREAD : 0) : 0,
        .type = lower_type(c, op->type),
        .operands = arguments,
        .operand_count = count,
        .source = lower_source(c),
        .callee = indirect ? (XrLirFunction){0} : selected};
    if (op->op == XR_XIR_CALL && c->math_lerp.id && !hidden &&
        callee_index + 1 == c->math_lerp_source)
        call.callee = c->math_lerp;
    if (op->op == XR_XIR_CALL && lower_core_builtin(c,(uint32_t)op->immediate)==XR_CORE_BUILTIN_ASSERT_EQUAL) {
        const XrXirFunction *target=&c->source->functions[op->immediate];
        if (count!=3 || !target->instruction_count || target->instructions[0].op!=XR_XIR_EQUAL) {
            xr_free(arguments);
            return lower_error(c,XR_LIR_VERIFY_ERROR,"Core equality assertion lost its checked comparison recipe"),false;
        }
        LowerFunction comparison_owner={.owner=c,.source=target};
        XrLirValue condition={0};
        /* The checked recipe is the same equality operator, so a fieldless
         * enum compares through its tags here too. */
        bool tagged=lower_payloadless_enum_equality(&comparison_owner,&target->instructions[0]);
        XrLirValue tags[2]={{0}};
        for (uint32_t a=0; a<2 && tagged && good; ++a)
            good=lower_enum_tag(f,b,arguments[a],&tags[a]);
        XrLirInstruction compare={.op=lower_operation(&comparison_owner,&target->instructions[0]),
            .type=XR_LIR_I1,.predicate=lower_predicate(&target->instructions[0]),
            .operands=tagged?tags:arguments,.operand_count=2,.source=call.source};
        XrXirType optional = lower_nullable_equality_type(&comparison_owner, &target->instructions[0]);
        if (good && optional != XR_XIR_UNIT)
            good = lower_emit_nullable_equality(f, b, optional, arguments, count, compare.predicate, &condition);
        else if (good)
            good=lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&compare,&condition));
        arguments[0]=condition; arguments[1]=arguments[2];
        call.op=XR_LIR_ASSERT_CONDITION; call.callee=(XrLirFunction){0}; call.operand_count=2;
    }
    if (op->op == XR_XIR_CALL && lower_core_assertion(c, (uint32_t)op->immediate)) {
        call.op = XR_LIR_ASSERT_CONDITION;
        call.callee = (XrLirFunction){0};
    }
    if (direct && call.op == XR_LIR_CALL) call.source = lower_source_at(c,true);
    uint32_t native = op->op == XR_XIR_CALL ? c->source->declarations->functions[callee_index].native_callable : 0;
    XrLirOp host = native ? lower_inline_host_operation(native) : XR_LIR_OP_COUNT;
    uint32_t fields[2] = {0};
    XrNativeHostShape shape = good && host != XR_LIR_OP_COUNT ? lower_host_abi(c,callee_index,fields) : XR_NATIVE_HOST_NONE;
    if (shape != XR_NATIVE_HOST_NONE) {
        /* Host failures retain the extern invocation site, which a
         * source-less synthetic host body cannot supply. */
        call.op = host;
        call.bits = native == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN ? XR_NATIVE_CALLABLE_SYS_PIPE_OPEN : native;
        call.callee = (XrLirFunction){0};
        uint32_t paths = lower_host_path_count(native, shape);
        good = lower_host_call(c, f->blocks[b], &call, arguments, fields, &paths,
            &f->values[f->source->parameter_count + i]);
        if (good && paths)
            good = lower_fail_runtime_forward(f, b, arguments, paths) &&
                lower_host_release_paths(c, f->blocks[b], arguments, paths);
    } else if (good)
        good = lower_build(c, call.type == XR_LIR_UNIT
                                  ? xr_lir_emit_effect(c->module, f->blocks[b], &call)
                                  : xr_lir_emit_value(c->module, f->blocks[b], &call,
                                                      &f->values[f->source->parameter_count + i]));
    if (good && shape == XR_NATIVE_HOST_NONE && lower_fail_call(f, b, &call, direct ? callee_index : UINT32_MAX))
        good = lower_fail_edge(f, b, xr_lir_block_owner_type(c->module, call.type) ?
            f->values[f->source->parameter_count + i].id : 0);
    if (good && scoped) {
        XrLirValue *child = &f->values[f->source->parameter_count + i];
        const XrXirBlock *body = &f->source->blocks[b];
        uint32_t slot = lower_scope_observation(f,body->frontier,i);
        bool watched = slot != 0;
        XrLirValue observation[] = {arguments[0], *child};
        XrLirOp sink = call.type != XR_LIR_TASK_UNIT ? XR_LIR_SCOPE_WATCH_RESULT : XR_LIR_SCOPE_WATCH_UNIT;
        XrLirInstruction retire = {.op = watched ? sink : XR_LIR_TASK_RELEASE, .type = XR_LIR_UNIT,
            .bits = watched ? slot - 1 : 0,
            .operands = watched ? observation : child, .operand_count = watched ? 2 : 1, .source = call.source};
        good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &retire));
        *child = (XrLirValue){0};
        if (good && lower_scope_checked(f,body->frontier)) {
            XrLirInstruction guard = {.op=XR_LIR_SCOPE_SUBMIT_FAILED,.type=XR_LIR_I1,
                .source=call.source,.operands=arguments,.operand_count=1};
            LowerGuardOwners owners = lower_scope_guard_owners(f,body->frontier);
            good = lower_guard_owners(f,f->blocks[b],&owners) &&
                lower_guard_split(f,b,&guard,XR_LIR_SCOPE_RAISE_DRAINED,&owners,true);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
        }
    }
    xr_free(arguments);
    return good;
}

static bool lower_module_group(LowerFunction *f, uint32_t block, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t first = (uint32_t)((uint64_t)op->immediate >> 32), count = (uint32_t)op->immediate;
    XrLirValue *elements = lower_alloc(c, count, sizeof(*elements));
    if (!elements) return false;
    XrLirRecordField *fields = lower_alloc(c, count, sizeof(*fields));
    bool good = fields != NULL;
    for (uint32_t n = 0; n < count && good; ++n) {
        uint32_t value = f->source->operands[op->args[0] + n];
        if (c->source->declarations->slots[first + n].mutable) {
            if (value < f->source->parameter_count) {
                good = lower_unsupported(c, "module group Cell constructor");
                break;
            }
            const XrXirInstruction *cell = &f->source->instructions[value - f->source->parameter_count];
            if (cell->op != XR_XIR_CELL_NEW) {
                good = lower_unsupported(c, "module group Cell constructor");
                break;
            }
            value = cell->args[0];
        }
        const XrXirSlot *slot = &c->source->declarations->slots[first + n];
        XrXirType expected = slot->mutable ? xr_xir_cell_element(c->source->types, slot->type) : slot->type;
        fields[n] = (XrLirRecordField){.type=lower_type(c,expected)};
        if (xr_xir_operand_type(f->source, value) != expected) {
            good = lower_unsupported(c, "module group value disagrees with its receiving slot");
            break;
        }
        if (c->state_slots[first + n] != c->state_slots[first] + n) {
            good = lower_unsupported(c, "module group lost contiguous receiving slots");
            break;
        }
        good = lower_value(f, value, &elements[n]);
    }
    XrLirValue args[2] = {f->state, {0}};
    XrLirType type = XR_LIR_TYPE_INVALID;
    if (good) good = lower_build(c, xr_lir_tuple_type(c->module, fields, count, &type));
    xr_free(fields);
    /* Pack already evaluated fields into the existing atomic publication carrier. */
    XrLirInstruction tuple = {.op=XR_LIR_RECORD_NEW, .type=type,
        .operands=elements, .operand_count=count, .source=lower_source(c)};
    if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[block], &tuple, &args[1]));
    XrLirInstruction instruction = {.op=XR_LIR_STATE_GROUP_INITIALIZE, .type=XR_LIR_UNIT,
        .operands=args, .operand_count=2, .bits=c->state_slots[first], .source=lower_source(c)};
    if (good) good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &instruction));
    xr_free(elements);
    return good;
}

static bool lower_script_local_read(LowerFunction *f, uint32_t b, uint32_t cell, uint32_t result) {
    if (!f->current[cell].id) {
        lower_error(f->owner, XR_LIR_VERIFY_ERROR, "script-local Iterator read before its publication");
        return false;
    }
    return lower_managed_copy(f, b, f->current[cell], &f->values[result]);
}
static bool lower_module_operation(LowerFunction *f, uint32_t b, uint32_t i, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[i];
    uint32_t result = f->source->parameter_count + i;
    *handled = false;
    if (op->op == XR_XIR_SLOT_GROUP_INIT) {
        *handled = true;
        return lower_module_group(f, b, op);
    }
    if (op->op == XR_XIR_SLOT_LOAD || op->op == XR_XIR_SLOT_INIT ||
        op->op == XR_XIR_SLOT_PLACE) {
        *handled = true;
        const XrXirSlot *slot = &c->source->declarations->slots[op->immediate];
        uint32_t carried = f->slot_cells ? f->slot_cells[op->immediate] : UINT32_MAX;
        if (carried != UINT32_MAX) {
            if (op->op == XR_XIR_SLOT_INIT) {
                XrLirValue published = {0};
                const XrXirInstruction *cell = slot->mutable ? lower_place_definition(f->source, op->args[0]) : NULL;
                if (slot->mutable && !cell) return lower_unsupported(c, "script-local Iterator Cell publication");
                return lower_value(f, slot->mutable ? cell->args[0] : op->args[0], &published) &&
                    lower_managed_copy(f, b, published, &f->current[carried]);
            }
            if (slot->mutable) return true; /* the Cell; its read copies the owner */
            return lower_script_local_read(f, b, carried, result);
        }
        if (c->script_locals && c->script_locals[op->immediate]) {
            if (op->op == XR_XIR_SLOT_INIT) {
                if (!slot->mutable) return lower_value(f, op->args[0], &f->values[result]);
                const XrXirInstruction *cell = lower_place_definition(f->source, op->args[0]);
                return cell && lower_value(f, cell->args[0], &f->values[result]);
            }
            uint32_t publication = c->script_locals[op->immediate] - 1;
            if (!f->values[publication].id)
                return lower_unsupported(c, "module task or Iterator access before publication");
            f->values[result] = f->values[publication];
            return true;
        }
        uint32_t ordinal = c->state_slots[op->immediate];
        XrLirValue args[2] = {f->state, {0}};
        XrLirInstruction instruction = {.type = XR_LIR_UNIT, .operands = args,
            .operand_count = 1, .source = lower_source(c)};
        if (op->op != XR_XIR_SLOT_INIT) {
            instruction.op = XR_LIR_STATE_REFERENCE;
            instruction.type = XR_LIR_STATE_REF;
            instruction.bits = ordinal;
            XrLirValue reference = {0};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &instruction, &reference)))
                return false;
            if (slot->mutable || op->op == XR_XIR_SLOT_PLACE) { f->values[result] = reference; return true; }
            instruction.op = XR_LIR_STATE_READ;
            instruction.type = lower_type(c, slot->type);
            instruction.bits = 0;
            args[0] = reference;
            return lower_build(c, instruction.type == XR_LIR_UNIT
                ? xr_lir_emit_effect(c->module, f->blocks[b], &instruction)
                : xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]));
        }
        if (slot->mutable) {
            instruction.op = XR_LIR_STATE_PUBLISH;
            if (!lower_value(f, op->args[0], &args[0])) return false;
        } else {
            instruction.op = XR_LIR_STATE_INITIALIZE;
            instruction.bits = ordinal;
            if (slot->type != XR_XIR_UNIT) {
                if (!lower_value(f, op->args[0], &args[1])) return false;
                instruction.operand_count = 2;
            }
        }
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &instruction));
    }
    bool create = op->op == XR_XIR_CELL_NEW;
    if (!create && op->op != XR_XIR_CELL_READ && op->op != XR_XIR_CELL_WRITE) return true;
    if (!create && op->args[0] < f->source->parameter_count &&
        xr_lir_class_ref_payload(c->module, lower_type(c, f->source->parameters[op->args[0]]))) {
        *handled = true;
        bool read = op->op == XR_XIR_CELL_READ;
        XrLirValue arguments[2] = {{0}};
        if (!lower_value(f, op->args[0], &arguments[0]) ||
            (!read && !lower_value(f, op->args[1], &arguments[1]))) return false;
        if (!read && op->args[1] < f->source->parameter_count &&
            !lower_managed_copy(f, b, arguments[1], &arguments[1])) return false;
        XrLirInstruction access = {.op=read ? XR_LIR_CELL_READ : XR_LIR_CELL_WRITE,
            .type=lower_type(c, op->type), .operands=arguments, .operand_count=read ? 1u : 2u,
            .source=lower_source(c)};
        return lower_build(c, read ? xr_lir_emit_value(c->module, f->blocks[b], &access, &f->values[result]) :
            xr_lir_emit_effect(c->module, f->blocks[b], &access));
    }
    uint32_t slot = lower_module_cell(c, c->function, create ? result : op->args[0]);
    if (slot == UINT32_MAX && lower_unit_cell_access(c, f->source, op)) {
        *handled = true;
        return true;
    }
    if (slot != UINT32_MAX && c->script_locals && c->script_locals[slot]) {
        *handled = true;
        if (create) return true;
        if (f->slot_cells && f->slot_cells[slot] != UINT32_MAX)
            return op->op == XR_XIR_CELL_READ && lower_script_local_read(f, b, f->slot_cells[slot], result);
        return op->op == XR_XIR_CELL_READ && lower_value(f, op->args[0], &f->values[result]);
    }
    bool managed = lower_managed_storage(f, op);
    if (slot == UINT32_MAX && !managed) return true;
    *handled = true;
    XrLirValue args[2] = {{0}};
    XrLirInstruction instruction = {.type = lower_type(c, op->type), .operands = args,
        .operand_count = op->op == XR_XIR_CELL_WRITE ? 2u : 1u, .source = lower_source(c)};
    if (slot != UINT32_MAX) {
        XrXirType payload = xr_xir_cell_element(c->source->types,
            c->source->declarations->slots[slot].type);
        if (create) {
            instruction.op = XR_LIR_STATE_CONSTRUCT;
            instruction.type = XR_LIR_STATE_REF;
            instruction.bits = c->state_slots[slot];
            args[0] = f->state;
            if (payload != XR_XIR_UNIT) {
                if (!lower_value(f, op->args[0], &args[1])) return false;
                instruction.operand_count = 2;
            }
        } else {
            instruction.op = op->op == XR_XIR_CELL_READ ? XR_LIR_STATE_READ : XR_LIR_STATE_WRITE;
            if (!lower_value(f, op->args[0], &args[0])) return false;
            if (op->op == XR_XIR_CELL_WRITE && payload != XR_XIR_UNIT &&
                !lower_value(f, op->args[1], &args[1])) return false;
            if (payload == XR_XIR_UNIT) instruction.operand_count = 1;
        }
    } else {
        instruction.op = create ? XR_LIR_CELL_NEW :
            op->op == XR_XIR_CELL_READ ? XR_LIR_CELL_READ : XR_LIR_CELL_WRITE;
        if (create) {
            XrXirType element = xr_xir_cell_element(c->source->types, op->type);
            instruction.type = lower_array_element(c, element) ? XR_LIR_ARRAY_CELL : lower_type(c, op->type);
        }
        if (!lower_value(f, op->args[0], &args[0]) ||
            (op->op == XR_XIR_CELL_WRITE && !lower_value(f, op->args[1], &args[1]))) return false;
        if (!create && c->module->functions[f->function.id - 1].values[args[0].id - 1].type == XR_LIR_ARRAY_REF)
            instruction.op = op->op == XR_XIR_CELL_READ ? XR_LIR_ARRAY_REF_READ : XR_LIR_ARRAY_REF_WRITE;
        if (!create && c->module->functions[f->function.id - 1].values[args[0].id - 1].type == XR_LIR_MAP_STRING_I64_REF)
            instruction.op = op->op == XR_XIR_CELL_READ ? XR_LIR_MAP_REF_READ : XR_LIR_MAP_REF_WRITE;
        if(!create && c->module->functions[f->function.id-1].values[args[0].id-1].type==XR_LIR_SET_I64_REF)
            instruction.op=op->op==XR_XIR_CELL_READ?XR_LIR_SET_REF_READ:XR_LIR_SET_REF_WRITE;
        if (!create && c->module->functions[f->function.id - 1].values[args[0].id - 1].type == XR_LIR_STRING_REF) {
            instruction.op = XR_LIR_CALL_INTRINSIC;
            if (!lower_build(c, xr_lir_string_operation(c->module, op->op == XR_XIR_CELL_READ ?
                XR_LIR_STRING_OP_READ_REF : XR_LIR_STRING_OP_WRITE_REF, &instruction.intrinsic))) return false;
        }
    }
    return lower_build(c, instruction.type == XR_LIR_UNIT
        ? xr_lir_emit_effect(c->module, f->blocks[b], &instruction)
        : xr_lir_emit_value(c->module, f->blocks[b], &instruction, &f->values[result]));
}

static bool lower_managed_copy(LowerFunction *, uint32_t, XrLirValue, XrLirValue *);
#include "xlir_lower_string.inc.c"
#include "xlir_lower_view.inc.c"
static bool lower_release_task_definition(LowerFunction *f, uint32_t b, uint32_t definition) {
    if (!definition) return true;
    uint32_t owner = f->source->parameter_count + definition - 1;
    XrLirValue value = {0};
    if (!lower_value(f, owner, &value)) return false;
    XrLirInstruction release = {.op=XR_LIR_TASK_RELEASE, .type=XR_LIR_UNIT, .operands=&value,
        .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &release));
}

#include "xlir_lower_array.inc.c"
#include "xlir_lower_record_edit.inc.c"
#include "xlir_lower_map.inc.c"
#include "xlir_lower_set.inc.c"
#include "xlir_lower_thread.inc.c"

static bool lower_body_cell(LowerFunction *f,uint32_t block,uint32_t cell,uint32_t *position) {
    Lower *c=f->owner;
    if (lower_task_local(f, block, cell)) {
        uint32_t prior = f->task_predecessors[block].first_forward - 1;
        f->current[cell] = f->states[(size_t)prior * f->cell_count + cell];
        return f->current[cell].id || lower_unsupported(c, "uninitialized local across await");
    }
    uint32_t predecessor=lower_invoke_failure_predecessor(c,f->source,block);
    if (lower_block_state_parameter(f,block,cell))
        return lower_build(c,xr_lir_block_parameter(c->module,f->blocks[block],(*position)++,
            &f->current[cell]));
    /* The Checked invoke predecessor dominates its exclusive landing.
     * Scalars in the landing can still reuse that dominating SSA value. */
    XR_DCHECK(f->next[predecessor-1]<f->next[block], "the invoke precedes its exclusive landing");
    XrLirValue state=f->states[(size_t)(predecessor-1)*f->cell_count+cell];
    if (!state.id || lir_pod_scalar(f->cell_types[cell])>=XR_POD_SCALAR_COUNT)
        return lower_unsupported(c,lower_optional_error_predecessor(c,block) ?
            "non-scalar state across an optional error successor" : "non-scalar state across a catch predecessor");
    f->current[cell]=state;
    return true;
}

static bool lower_invoke_forward(LowerFunction *, uint32_t, uint32_t, XrLirValue, XrLirEdge *);
#include "xlir_lower_generator.inc.c"

static bool lower_buffer_pointer_instruction(LowerFunction *f, uint32_t block, uint32_t index, bool *handled) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[index];
    XrLirOp operation = lower_buffer_pointer_operation(op->op);
    *handled = operation != XR_LIR_OP_INVALID;
    if (!*handled) return true;

    bool writes = operation == XR_LIR_BUFFER_PTR_STORE || operation == XR_LIR_BUFFER_PTR_COPY;
    uint32_t count = writes ? 3u : operation == XR_LIR_BUFFER_PTR_READONLY ? 1u : 2u;
    const uint32_t *inputs = xr_xir_op_uses_operand_table(op->op) ? f->source->operands + op->args[0] : op->args;
    XrLirValue operands[3] = {{0}};
    for (uint32_t n = 0; n < count; ++n)
        if (!lower_value(f, inputs[n], &operands[n])) return false;
    const XrLirInstruction instruction = {.op=operation,.type=lower_type(c, op->type),.operands=operands,
        .operand_count=count,.source=lower_source(c)};
    return lower_build(c, writes ? xr_lir_emit_effect(c->module, f->blocks[block], &instruction) :
        xr_lir_emit_value(c->module, f->blocks[block], &instruction, &f->values[f->source->parameter_count + index]));
}

static bool lower_body(LowerFunction *f, uint32_t b) {
    Lower *c = f->owner;
    XR_DCHECK(f->reachable[b] && f->blocks[b].id, "only created reachable blocks receive bodies");
    const XrXirBlock *block = &f->source->blocks[b];
    const XrXirInstruction *directory_close = lower_directory_cleanup_call(c, c->function);
    const XrXirInstruction *pipe_close = lower_pipe_cleanup_call(c, c->function);
    c->block = b;
    /* A nominal Map copied into the entry frame may fail before the
     * first source operation. Keep those pieces in the entry's own range. */
    if (!b && !f->managed_append) {
        for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
            XrXirType type = f->source->parameters[p];
            if (type != XR_XIR_STRING && !xr_lir_boxed_type(c->module, lower_type(c, type))) continue;
            XrLirValue retained = {0};
            if (!lower_managed_copy(f, b, f->values[p], &retained) ||
                !lower_fail_runtime_forward(f, b, &retained, 1)) return false;
            f->values[p] = retained;
        }
    }
    if (f->array_task_resume && !lower_release_task_definition(f, b, f->array_task_resume[b])) return false;
    uint32_t position = f->phis[b] + (lower_invoke_parameter(f,b) != XR_LIR_TYPE_INVALID);
    if (f->cell_count)
        memset(f->current, 0, (size_t) f->cell_count * sizeof(*f->current));
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (f->live[(size_t) b * f->cell_count + cell] &&
            !lower_body_cell(f,b,cell,&position))
            return false;
    for (uint32_t p = 0; p < f->phis[b]; ++p) {
        uint32_t value = f->source->parameter_count + block->first + p;
        if (f->array_values && f->array_values[value] != UINT32_MAX)
            f->current[f->array_values[value]] = f->values[value];
    }
    if (!b && f->array_values)
        for (uint32_t p = 0; p < f->source->parameter_count; ++p)
            if (f->array_values[p] != UINT32_MAX) f->current[f->array_values[p]] = f->values[p];
    /* Lexical entry events can split the body. Read the source entry's
     * parameters first, so the split forwards the initialized Cell state. */
    if (!lower_lexical_block(f, b)) return false;
    uint32_t first = block->first + f->phis[b] + lower_optional_error_join(c,b);
    const XrXirInstruction *directory_tail = f->directory_first_tail ? lower_directory_tail(c, f->source, b) : NULL;
    const XrXirInstruction *array_return = f->directory_loop.call && block->frontier ?
        lower_directory_array_return(c, f->source, block) : NULL;
    if (c->recovery) {
        if (!lower_recovery_entries(f)) return false;
        if ((f->recovery_entries[b] & 1) &&
            !lower_recovery_set(f, f->blocks[b], lower_recovery_depth(f->source, b))) return false;
    }
    const XrXirInstruction *nil_return = !array_return && !c->source->declarations->functions[c->function].cleanup_owner ?
        lower_cleanup_nil_return(c, f->source, block) : NULL;
    for (uint32_t i = first; i < block->first + block->count - 1; ++i) {
        c->instruction = i;
        if (f->lexical.count && !lower_lexical_events(f, b, f->lexical.before[i])) return false;
        const XrXirInstruction *op = &f->source->instructions[i];
        if (lower_scope_observer_binding(f,block->frontier,i) || op == nil_return || lower_directory_projected_value(directory_tail, f->directory_loop, op)) continue;
        if (op == pipe_close && !lower_task_recovered(f)) {
            XrLirValue ends[2];
            XrLirInstruction close = {.op=XR_LIR_HOST_PIPE_CLEANUP_CLOSE,.type=XR_LIR_UNIT,
                .operands=ends,.operand_count=2,.source=lower_call_point(c)};
            if (!lower_value(f, f->source->operands[0], &ends[0]) ||
                !lower_value(f, f->source->operands[1], &ends[1]) ||
                !lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &close))) return false;
            continue;
        }
        if (op == array_return && !lower_directory_array_return_guard(f, b, op)) return false;
        uint32_t result = f->source->parameter_count + i;
        if (op->op == XR_XIR_PANIC_CATCH) {
            if (!lower_recovery_take(f, b, op, result)) return false;
            /* A catch binding used in another block must leave the handler
             * entry as a live owner just like an ordinary producer. */
            if (f->array_values && f->array_values[result] != UINT32_MAX)
                f->current[f->array_values[result]] = f->values[result];
            if (f->lexical.count && !lower_lexical_events(f, b, f->lexical.after[i])) return false;
            continue;
        }
        /* The fused checked form ends at MANAGED_FAILURE. Recovered
         * activations land the literal and the aggregate separately. */
        if (!lower_task_recovered(f) && block->frontier && (op->op == XR_XIR_ARRAY_NEW || lower_task_aggregate(c, op))) {
            if (!lower_scope_reference_uses(c, f->source, &f->scope_reference_uses)) return false;
            if (lower_cleanup_task_aggregate(c, f->source, block, i, f->scope_reference_uses)) {
                if (op->op == XR_XIR_CALL && !lower_checked_task_aggregate(f, b, result, op)) return false;
                if (f->lexical.count && !lower_lexical_events(f, b, f->lexical.after[i])) return false;
                continue;
            }
        }
        if (op->op == XR_XIR_GENERATOR_NEW || op->op == XR_XIR_GENERATOR_YIELD) {
            if (!(op->op == XR_XIR_GENERATOR_NEW ? lower_generator_new(f, b, op, result) :
                    lower_generator_yield(f, b, op))) return false;
            if (f->lexical.count && !lower_lexical_events(f, b, f->lexical.after[i])) return false;
            continue;
        }
        if (op->op == XR_XIR_CLASS_METHOD_REF) {
            if (!lower_class_call(c,c->function,i + 1))
                return lower_unsupported(c,xr_xir_op_name(op->op));
            if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
            continue;
        }
        /* Recovered waits already have a status edge, including the
         * resumed path. Only a group has to drain before that landing. */
        if (block->frontier && f->source->instructions[block->frontier - 1].op == XR_XIR_CLEANUP_REGISTER &&
            (!lower_task_recovered(f) || !lower_lexical_defer_frontier(f->source, block->frontier))) {
            const XrXirFunction *wrapper=xr_lir_checked_sleep_wrapper(c->source,op);
            if (wrapper || op->op==XR_XIR_TIMER_AFTER_MS || op->op==XR_XIR_TASK_YIELD) {
                XrLirValue ms={0};
                if (wrapper ? !lower_guarded_sleep_call(f,b,op,wrapper) :
                    ((op->op==XR_XIR_TIMER_AFTER_MS && !lower_value(f,op->args[0],&ms)) ||
                        !lower_guarded_sleep_wait(f,b,ms,lower_source(c),true))) return false;
                if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
                continue;
            }
        }
        if (!lower_task_recovered(f) && lower_lexical_defer_frontier(f->source, block->frontier) &&
            (op->op == XR_XIR_CHANNEL_NEW || lower_cleanup_channel_field(c, f->source, op))) {
            LowerGuardOwners owners = {0};
            bool ok = lower_guard_owners(f, f->blocks[b], &owners) &&
                lower_checked_channel(f, b, result, op, &owners);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
            if (!ok) return false;
            if (f->array_values && f->array_values[result] != UINT32_MAX)
                f->current[f->array_values[result]] = f->values[result];
            if (f->lexical.count && !lower_lexical_events(f, b, f->lexical.after[i])) return false;
            continue;
        }
        /* A recovered function lands a channel failure on its failure edge;
         * the guarded forms serve fast code under a defer. */
        bool guarded_channel = !lower_task_recovered(f);
        if (guarded_channel && lower_cleanup_receive_candidate(c, f->source, block->frontier, op)) {
            if (!lower_scope_reference_uses(c, f->source, &f->scope_reference_uses)) return false;
            if (!f->scope_reference_uses[i]) {
                if (!lower_cleanup_guard_edge(f,b,op)) return false;
                if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
                continue;
            }
        }
        if (guarded_channel && lower_cleanup_string_receive(c, f->source, block->frontier, op)) {
            bool timed = op->op == XR_XIR_CHANNEL_RECV_TIMEOUT;
            const uint32_t *inputs = timed ? f->source->operands + op->args[0] : op->args;
            XrLirValue arguments[2];
            LowerGuardOwners owners = {0};
            XrLirInstruction check = {.op=XR_LIR_CHECKED_STRING_RECV,.type=lower_type(c,op->type),
                .operands=arguments,.operand_count=1u+timed,.source=lower_source(c)};
            bool ok = lower_value(f, inputs[0], &arguments[0]) &&
                (!timed || lower_value(f, inputs[1], &arguments[1])) &&
                lower_guard_owners(f, f->blocks[b], &owners) &&
                lower_checked_managed(f, b, result, check, &owners);
            xr_free(owners.types);
            xr_free(owners.values);
            xr_free(owners.forward);
            if (!ok) return false;
            if (f->array_values && f->array_values[result] != UINT32_MAX)
                f->current[f->array_values[result]] = f->values[result];
            if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
            continue;
        }
        if (guarded_channel && lower_cleanup_channel_send(c,f->source,b,op)) {
            if (!lower_cleanup_guard_edge(f,b,op)) return false;
            XrLirInstruction unit = {.op=XR_LIR_CONST, .type=XR_LIR_I64, .source=lower_source(c)};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &unit, &f->values[result]))) return false;
            if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
            continue;
        }
        if (!c->fast && !c->recovery && block->frontier && lower_cleanup_arithmetic(op) &&
            !lower_cleanup_arithmetic_edge(f, b, op))
            return false;
        if (op->op == XR_XIR_INVOKE_RESULT || op->op == XR_XIR_INVOKE_ERROR || op->op == XR_XIR_INVOKE_DISCARD) {
            bool discarded = lower_discard_received(f,b);
            if (discarded) {
                XrLirType type = lower_invoke_parameter(f,b);
                if (lower_managed_type(c,type)) {
                    XrLirInstruction drop = {.op=lower_drop_operation(type), .type=XR_LIR_UNIT,
                        .operands=&f->values[result], .operand_count=1, .source=lower_source(c)};
                    if (!lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&drop))) return false;
                }
            }
            if (op->op == XR_XIR_INVOKE_RESULT && f->source->instructions[op->immediate].op == XR_XIR_TASK_AWAIT_RESULT) {
                XrLirValue task = {0}, observation = {0};
                XrLirType sum = lower_type(c, op->type), optional = XR_LIR_TYPE_INVALID;
                if (!lower_value(f, f->source->instructions[op->immediate].args[0], &task) ||
                    !lower_build(c, xr_lir_nullable_type(c->module, sum, &optional))) return false;
                XrLirInstruction poll = {.op=XR_LIR_TASK_POLL, .type=optional, .source=lower_call_point(c),
                    .operand_count=1, .operands=&task};
                XrXirType handle = xr_xir_operand_type(f->source, f->source->instructions[op->immediate].args[0]);
                XrXirType error = lower_task_error(c, handle);
                if (error != XR_XIR_NEVER) poll.bits = lower_type(c, error);
                /* A finished task always has its observation. */
                XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=sum, .source=lower_call_point(c),
                    .operand_count=1, .operands=&observation, .bits=XR_LIR_UNWRAP_PRESENT};
                /* The poll is a failure point; its normal edge renames the
                 * observation, which the result slot carries over it. */
                if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &poll, &f->values[result])) ||
                    !lower_fail_runtime(f, b)) return false;
                observation = f->values[result];
                if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &unwrap, &f->values[result]))) return false;
            }
            if (!discarded && op->op == XR_XIR_INVOKE_RESULT && f->array_values && f->array_values[result] != UINT32_MAX)
                f->current[f->array_values[result]] = f->values[result];
            if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
            continue;
        }
        if (op->op == XR_XIR_ERROR_IS || op->op == XR_XIR_ERROR_NARROW || op->op == XR_XIR_ERROR_ERASE) {
            if (!lower_catch_value(f,b,op,&f->values[result])) return false;
            /* A union member projection is a state of its own; an alias rewrites its root's same value. */
            if (f->array_values && f->array_values[result] != UINT32_MAX)
                f->current[f->array_values[result]] = f->values[result];
            if (f->lexical.count && !lower_lexical_events(f,b,f->lexical.after[i])) return false;
            continue;
        }
        bool handled;
        if (!lower_class_byte_repeat(f, b, i, &handled)) return false;
        if (handled) {
            i += 2;
            continue;
        }
        if (!lower_string_append(f, b, i, &handled)) return false;
        if (!handled && !lower_buffer_pointer_instruction(f, b, i, &handled)) return false;
        if (!handled && !lower_view_instruction(f, b, i, &handled)) return false;
        if (!handled && !lower_module_operation(f, b, i, &handled)) return false;
        if (!handled && !lower_set_instruction(f,b,i,&handled))return false;
        if (!handled && !lower_record_edit_instruction(f,b,i,&handled)) return false;
        if (!handled && !lower_class_field_instruction(f,b,i,&handled)) return false;
        if (!handled && !lower_map_instruction(f, b, i, &handled)) return false;
        if (!handled && !lower_array_instruction(f, b, i, &handled)) return false;
        /* A Thread read retires its Array-read owner itself, after the read. */
        if (!handled && !lower_thread_instruction(f, b, i, &handled)) return false;
        if (f->array_task_release && op->op != XR_XIR_THREAD_JOIN && op->op != XR_XIR_THREAD_DONE &&
            !lower_release_task_definition(f, b, f->array_task_release[i])) return false;
        if (!handled && lower_binding_storage(f, op)) {
            XrLirValue arguments[2] = {{0}};
            bool create = op->op == XR_XIR_CELL_NEW, read = op->op == XR_XIR_CELL_READ;
            if (!lower_value(f, op->args[0], &arguments[0]) ||
                (!create && !read && !lower_value(f, op->args[1], &arguments[1]))) return false;
            XrLirType binding_type = lower_type(c, op->type);
            if (create && !xr_lir_class_ref_payload(c->module, binding_type))
                binding_type = c->owned_bindings && c->owned_bindings[c->function] &&
                    c->owned_bindings[c->function][result] ? lower_owned_cell_type(c, op->type) : XR_LIR_I64_CELL;
            XrLirInstruction binding = {.op=create ? XR_LIR_CELL_NEW : read ? XR_LIR_CELL_READ : XR_LIR_CELL_WRITE,
                .type=create || read ? binding_type : XR_LIR_UNIT, .operands=arguments,
                .operand_count=create || read ? 1u : 2u, .source=lower_source(c)};
            if (!lower_build(c, read || create ? xr_lir_emit_value(c->module, f->blocks[b], &binding, &f->values[result]) :
                xr_lir_emit_effect(c->module, f->blocks[b], &binding))) return false;
            handled = true;
        }
        if (!handled && (lower_state_new(op->op) || lower_state_read(op->op) || lower_state_write(op->op))) {
            uint32_t cell = 0;
            if (!lower_cell_index(f, lower_state_new(op->op) ? result : op->args[0], &cell))
                return false;
            if (op->op == XR_XIR_LOCAL_UNINIT) {
                /* The Checked initialization proof allows SSA transport without an
                 * initial value. A later write must supply any observed state. */
                f->current[cell] = (XrLirValue){0};
            } else if (lower_state_read(op->op)) {
                if (!f->current[cell].id) {
                    lower_error(c, XR_LIR_VERIFY_ERROR, "Cell read has no SSA state");
                    return false;
                }
                if (op->op == XR_XIR_CELL_TAKE) {
                    f->values[result] = f->current[cell];
                    f->current[cell] = (XrLirValue){0};
                } else if (lower_managed_type(f->owner, f->cell_types[cell])) {
                    if (!lower_array_display_read(f, b, i, cell, result)) return false;
                } else f->values[result] = f->current[cell];
            } else {
                XrLirValue input = {0};
                if (!lower_value(f, op->args[lower_state_new(op->op) ? 0 : 1], &input)) return false;
                bool fresh = false;
                if (lower_state_new(op->op) && f->cell_types[cell] == XR_LIR_ARRAY &&
                    op->args[0] >= f->source->parameter_count) {
                    XrXirOp def = f->source->instructions[op->args[0] - f->source->parameter_count].op;
                    if ((def == XR_XIR_ARRAY_NEW || def == XR_XIR_ARRAY_REPEAT || def == XR_XIR_ARRAY_WITH_CAPACITY) &&
                        !lower_array_private_use(f, b, op->args[0], &fresh)) return false;
                }
                if (fresh || (op->op == XR_XIR_CELL_NEW_TAKE && (op->args[0] >= f->source->parameter_count ||
                    lower_array_formal_adopted(f, op->args[0])))) {
                    /* The take or consuming entry already produced this owner. */
                    f->current[cell] = input;
                } else if (lower_managed_type(f->owner, f->cell_types[cell])) {
                    /* The binding changes only after the new owner crossed
                     * the success edge. A landing still sees the old owner. */
                    XrLirValue next = {0};
                    if (!lower_managed_copy(f, b, input, &next) ||
                        !lower_fail_runtime_forward(f, b, &next, 1)) return false;
                    f->current[cell] = next;
                } else f->current[cell] = input;
            }
        } else if (!handled && op->op >= XR_XIR_TASK_LOCAL_LOOKUP && op->op <= XR_XIR_TASK_LOCAL_POP) {
            bool lookup = op->op == XR_XIR_TASK_LOCAL_LOOKUP;
            uint32_t count = lookup ? 1u : op->op == XR_XIR_TASK_LOCAL_PUSH ? 2u : 0u;
            XrLirValue inputs[2];
            for(uint32_t a=0;a<count;++a) if(!lower_value(f,op->args[a],&inputs[a])) return false;
            XrLirInstruction access = {.op=lookup ? XR_LIR_TASK_LOCAL_LOOKUP :
                count ? XR_LIR_TASK_LOCAL_PUSH : XR_LIR_TASK_LOCAL_POP,.type=lower_type(c,op->type),
                .operands=count?inputs:NULL,.operand_count=count,.source=lower_source(c)};
            if (!lower_build(c,lookup ? xr_lir_emit_value(c->module,f->blocks[b],&access,&f->values[result]) :
                xr_lir_emit_effect(c->module,f->blocks[b],&access))) return false;
        } else if (!handled && op->op == XR_XIR_CONTEXT_CAPTURE) {
            XrLirInstruction capture = {.op=XR_LIR_CONTEXT_CAPTURE,.type=XR_LIR_I64,.source=lower_source(c)};
            if (!lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&capture,&f->values[result]))) return false;
        } else if (!handled && op->op == XR_XIR_CONTEXT_SPREAD) {
            XrLirValue input;
            if (!lower_value(f,op->args[0],&input)) return false;
            XrLirInstruction spread = {.op=XR_LIR_CONTEXT_SPREAD,.type=XR_LIR_UNIT,.operands=&input,.operand_count=1,
                .source=lower_source(c)};
            if (!lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&spread))) return false;
        } else if (!handled && op->op == XR_XIR_SUSPEND) {
            if ((block->frontier || block->panic) && !lower_task_recovered(f))
                return lower_unsupported(c,"yield across a cleanup or panic frontier");
            XrLirInstruction yield = {.op=XR_LIR_TASK_YIELD,.type=XR_LIR_UNIT,.source=lower_source(c)};
            if (!lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&yield))) return false;
        } else if (!handled && op->op == XR_XIR_TASK_CHECK_CANCELLED) {
            XrLirInstruction check = {.op=XR_LIR_TASK_CHECK_CANCELLED, .type=XR_LIR_UNIT, .source=lower_source(c)};
            if (block->frontier && f->source->instructions[block->frontier - 1].op == XR_XIR_CLEANUP_REGISTER &&
                (!lower_task_recovered(f) || !lower_lexical_defer_frontier(f->source, block->frontier) ||
                    (!block->panic && lower_explicit_test_probe(c)))) {
                if (!lower_cleanup_guard_edge(f,b,NULL)) return false;
            } else if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &check))) return false;
        } else if (!handled && op->op == XR_XIR_TASK_IS_MAIN) {
            XrLirInstruction query = {.op=XR_LIR_TASK_IS_MAIN, .type=XR_LIR_I1, .source=lower_call_point(c)};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &query, &f->values[result]))) return false;
        } else if (!handled && (op->op == XR_XIR_PANIC_CODE || op->op == XR_XIR_PANIC_MESSAGE ||
                op->op == XR_XIR_PANIC_REPLACED_ERROR)) {
            XrLirValue info;
            if (!lower_value(f, op->args[0], &info)) return false;
            XrLirInstruction field = {.op=op->op == XR_XIR_PANIC_CODE ? XR_LIR_PANIC_INFO_CODE :
                op->op == XR_XIR_PANIC_MESSAGE ? XR_LIR_PANIC_INFO_MESSAGE : XR_LIR_PANIC_INFO_REPLACED_ERROR,
                .type=lower_type(c, op->type), .operands=&info, .operand_count=1, .source=lower_call_point(c)};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &field, &f->values[result]))) return false;
        } else if (!handled && op->op == XR_XIR_TASK_POLL) {
            XrLirValue task;
            if (!lower_value(f, op->args[0], &task)) return false;
            XrLirInstruction poll = {.op=XR_LIR_TASK_POLL, .type=lower_type(c, op->type),
                .operands=&task, .operand_count=1, .source=lower_call_point(c)};
            XrXirType error = lower_task_error(c, xr_xir_operand_type(f->source, op->args[0]));
            if (error != XR_XIR_NEVER) poll.bits = lower_type(c, error);
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &poll, &f->values[result]))) return false;
        } else if (!handled && op->op == XR_XIR_TASK_CANCEL) {
            XrLirValue task;
            if (!lower_value(f, op->args[0], &task)) return false;
            XrLirInstruction cancel = {.op=XR_LIR_TASK_CANCEL, .type=XR_LIR_UNIT,
                .operands=&task, .operand_count=1, .source=lower_source(c)};
            if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &cancel))) return false;
        } else if (!handled && op == directory_close) {
            XrLirValue token = {0};
            if (!lower_value(f, f->source->operands[op->args[0]], &token)) return false;
            XrLirInstruction close = {.op=XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE, .type=XR_LIR_UNIT,
                .operands=&token, .operand_count=1, .source=lower_call_point(c)};
            if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &close))) return false;
        } else if (!handled && op->op == XR_XIR_SCOPE_BEGIN) {
            bool checked = lower_scope_checked(f,block->frontier);
            XrLirInstruction begin = {.op = XR_LIR_SCOPE_BEGIN, .type = XR_LIR_TASK_GROUP, .source = lower_source(c),
                .bits=checked ? XR_LIR_SCOPE_CHECKED : 0};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &begin, &f->values[result]))) return false;
            if (checked) {
                XrLirInstruction guard = {.op=XR_LIR_SCOPE_OPEN_FAILED,.type=XR_LIR_I1,.source=begin.source,
                    .operands=&f->values[result],.operand_count=1};
                LowerGuardOwners owners = lower_scope_guard_owners(f,block->frontier);
                bool ok = lower_guard_owners(f,f->blocks[b],&owners) &&
                    lower_guard_split(f,b,&guard,XR_LIR_SCOPE_RAISE_OPEN,&owners,true);
                xr_free(owners.types);
                xr_free(owners.values);
                xr_free(owners.forward);
                if (!ok) return false;
            }
        } else if (!handled && (xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_CALL || op->op == XR_XIR_PRINT || op->op == XR_XIR_CALL_INDIRECT)) {
            if (!lower_call(f, b, i)) return false;
            /* A failed spawn publishes no Task owner. Only its successful
             * edge can retire the handle of a proven discard. */
            if (f->task_lifetimes && f->task_lifetimes[i] == LOWER_TASK_DISCARDED &&
                ((lower_task_recovered(f) && !lower_fail_runtime(f, b)) ||
                    !lower_release_task_definition(f, b, i + 1))) return false;
            if (f->task_lifetimes && f->task_lifetimes[i] >= LOWER_TASK_FIRST_SLOT) {
                XrLirInstruction track = {.op=XR_LIR_TASK_TRACK,.type=XR_LIR_UNIT,
                    .source=lower_source(c),.bits=f->task_lifetimes[i] - LOWER_TASK_FIRST_SLOT,
                    .operands=&f->values[result],.operand_count=1};
                if (!lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&track))) return false;
            }
        } else if (!handled && !lower_emit_scalar(f, b, i)) return false;
        if (!lower_fail_runtime(f, b)) return false;
        if (f->array_values && f->array_values[result] != UINT32_MAX) {
            uint32_t cell = f->array_values[result];
            f->current[cell] = f->values[result];
        }
        lower_lexical_value(f, i);
        if (f->lexical.count && !lower_lexical_events(f, b, f->lexical.after[i])) return false;
    }
    if (!lower_lexical_finish_body(f, b) || !lower_cleanup_refs(f, b)) return false;
    if (f->cell_count)
        memcpy(&f->states[(size_t) b * f->cell_count], f->current,
               (size_t) f->cell_count * sizeof(*f->current));
    return true;
}

static bool lower_edge_arguments(LowerFunction *f, uint32_t from, uint32_t target, XrLirEdge *edge, bool emit) {
    Lower *c = f->owner;
    const XrXirBlock *block = &f->source->blocks[target];
    uint32_t count = f->phis[target];
    const LowerTaskPredecessor *prior = f->task_predecessors ? &f->task_predecessors[target] : NULL;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        if (lower_block_state_parameter(f,target,cell)) ++count;
        else if (prior && prior->multiple && prior->first_forward && xr_lir_task_handle(f->cell_types[cell]) &&
            f->live[(size_t)target * f->cell_count + cell]) {
            size_t first = (size_t)(prior->first_forward - 1) * f->cell_count;
            if (f->states[first + cell].id !=
                f->states[(size_t)from * f->cell_count + cell].id) {
                lower_error(c, XR_LIR_VERIFY_ERROR, "task owner cannot be copied on an edge");
                return false;
            }
        }
    }
    XrLirValue *arguments = lower_alloc(c, count, sizeof(*arguments));
    if (count && !arguments)
        return false;
    // A split can move this block's terminator, but a backedge still enters its original block.
    *edge = (XrLirEdge) {target == from ? f->active_entry : f->blocks[target], arguments, count};
    for (uint32_t p = 0; p < f->phis[target]; ++p) {
        const XrXirInstruction *phi = &f->source->instructions[block->first + p];
        if (phi->args[0] > f->source->operand_count ||
            phi->args[1] > f->source->operand_count - phi->args[0]) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked PHI range");
            return false;
        }
        bool found = false;
        for (uint32_t a = 0; a + 1 < phi->args[1]; a += 2)
            if (f->source->operands[phi->args[0] + a] == from) {
                uint32_t input = f->source->operands[phi->args[0] + a + 1];
                if (!lower_value(f, input, &arguments[p])) return false;
                XrXirType into = phi->type == XR_XIR_ERROR ?
                    lower_catch_type(c, f->source, f->source->parameter_count + block->first + p) : XR_XIR_UNIT;
                if (emit && lower_is_error_union(c, into) && lower_value_type(f, arguments[p]) != lower_type(c, into)) {
                    XrLirValue converted = {0};
                    XrLirInstruction widen = {.op=XR_LIR_SUM_WIDEN, .type=lower_type(c, into),
                        .operands=&arguments[p], .operand_count=1, .source=lower_source(c)};
                    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[from], &widen, &converted)))
                        return false;
                    arguments[p] = converted;
                }
                found = true;
                break;
            }
        if (!found) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "Checked PHI has no incoming edge value");
            return false;
        }
    }
    uint32_t position = f->phis[target];
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f,target,cell)) {
            XrLirValue state = f->states[(size_t) from * f->cell_count + cell];
            if (!state.id) {
                lower_error(c, XR_LIR_VERIFY_ERROR, "Cell edge has no SSA state");
                return false;
            }
            arguments[position++] = state;
        }
    XR_DCHECK(position == count, "edge argument order matches target parameters");
    if (f->next[target] <= f->next[from])
        for (uint32_t a = 0; a < count; ++a) {
            XrLirType type = c->module->functions[f->function.id - 1].values[arguments[a].id - 1].type;
            if (type == XR_LIR_STRING_CELL || type == XR_LIR_ARRAY_CELL)
                return lower_unsupported(c, "loop-carried managed String transfer");
        }
    return true;
}
static bool lower_edge(LowerFunction *f, uint32_t from, uint32_t target, XrLirEdge *edge) {
    return lower_edge_arguments(f, from, target, edge, true);
}
#include "xlir_lower_array_cells.inc.c"
#include "xlir_lower_array_edges.inc.c"
static bool lower_managed_copy(LowerFunction *f, uint32_t block, XrLirValue input, XrLirValue *output) {
    XrLirType type = f->owner->module->functions[f->function.id - 1].values[input.id - 1].type;
    XrLirInstruction copy = {.op=lower_retain_operation(type), .type=type,
        .operands=&input, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[block], &copy, output));
}
static bool lower_managed_kept(const XrLirInstruction *term, uint32_t id) {
    /* A returned value, a propagated error and a reported failure leave
     * through their exit instead of being released here. */
    if (term->op == XR_LIR_RET || term->op == XR_LIR_RETURN_ERROR || term->op == XR_LIR_PANIC_ERROR ||
        term->op == XR_LIR_UNCAUGHT_ERROR) return term->operand_count && term->operands[0].id == id;
    for (uint32_t e = 0; e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a)
            if (term->edges[e].arguments[a].id == id) return true;
    return false;
}
static bool lower_managed_release(LowerFunction *f, uint32_t block,
    XrLirValue value, const XrLirInstruction *term) {
    XrLirType type = f->owner->module->functions[f->function.id - 1].values[value.id - 1].type;
    if (!lower_managed_type(f->owner, type) || lower_managed_kept(term, value.id) ||
        (value.id <= f->retired_value_count && f->retired_values && f->retired_values[value.id - 1]) ||
        lower_registered_capture(f, block, value))
        return true;
    /* The assertion gets its failure edge only after ordinary releases.
     * Keep exactly the incoming owners that its handler still observes. */
    if (term->op == XR_LIR_PANIC_ERROR) {
        uint32_t handler = lower_recovery_handler(f->owner, f->source, block);
        for (uint32_t k = 0; handler && k < f->cell_count; ++k)
            if (f->current[k].id == value.id && lower_block_state_parameter(f, handler, k) &&
                lower_assert_lands(f, block)) return true;
    }
    XrLirInstruction drop = {.op=lower_drop_operation(type),
        .type=XR_LIR_UNIT, .operands=&value, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[block], &drop));
}
static bool lower_managed_release_block(LowerFunction *f, uint32_t block, const XrLirInstruction *term) {
    XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    uint32_t block_id = f->blocks[block].id - 1;
    uint32_t parameters = function->blocks[block_id].parameter_count;
    uint32_t count = function->blocks[block_id].instruction_count;
    /* The terminator's widening, emitted after the retirement scan, moved
     * this error into the union that leaves through RETURN_ERROR. */
    uint32_t widened = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (function->blocks[block_id].instructions[i].view.op == XR_LIR_SUM_WIDEN)
            widened = function->blocks[block_id].instructions[i].view.operands[0];
    /* A split may have replaced the original receiver block. Its first
     * parameter then names a live forwarded owner, not the dropped result. */
    bool discarded = parameters && lower_discard_received(f, block) && lower_invoke_parameter(f, block) &&
        function->blocks[block_id].parameters[0] == f->values[f->source->parameter_count +
            f->source->blocks[block].first].id;
    for (uint32_t p = discarded ? 1 : 0; p < parameters; ++p) {
        XrLirValue value = {f->owner->module, f->function.id, function->blocks[block_id].parameters[p]};
        if (value.id != widened && !lower_managed_release(f, block, value, term)) return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const XrLirInstructionView *defining = &function->blocks[block_id].instructions[i].view;
        uint32_t result = defining->result;
        if (result && result == widened) continue;
        /* A sum field read borrows from the sum and owns nothing to release. */
        if (result && defining->op != XR_LIR_SUM_GET) {
            XrLirValue value = {f->owner->module, f->function.id, result};
            if (!lower_managed_release(f, block, value, term)) return false;
        }
    }
    if (xr_lir_function_exit(term->op))
        for (uint32_t i = 0; i < f->frame_cell_count; ++i) {
            XrLirInstruction drop = {.op=XR_LIR_STRING_CELL_DROP, .type=XR_LIR_UNIT,
                .operands=&f->frame_cells[i], .operand_count=1, .source=lower_source(f->owner)};
            if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[block], &drop)))
                return false;
        }
    if (!lower_array_cells_release(f, block, term, UINT32_MAX, f->blocks[block])) return false;
    /* A landed assertion retires its Cells on its sole failure edge. */
    f->cells_retired_at_exit = term->op != XR_LIR_PANIC_ERROR || !lower_assert_lands(f, block);
    return true;
}

/* Explicit temporary drops remain local. Only entry String Cells without
 * recovery keep the frame rule. Other bindings follow successor demand. */
static bool lower_frame_cells(LowerFunction *f) {
    XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    const XrLirBlockData *entry = &function->blocks[function->entry - 1];
    uint8_t *released = lower_alloc(f->owner, function->value_count, 1);
    f->cell_retired = released;
    if (function->value_count && !released) return false;
    uint32_t capture_cell = f->capture_byte_cell ? f->values[f->capture_byte_cell - 1].id : 0;
    bool explicit_retirements = false;
    for (uint32_t b = 0; b < function->block_count; ++b)
        for (uint32_t i = 0; i < function->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &function->blocks[b].instructions[i].view;
            /* A projected Path String can be the only temporary owner in a
             * scalar frame. Do not release its forwarded parameter twice. */
            explicit_retirements |= v->op == XR_LIR_STRING_DROP ||
                (v->op == XR_LIR_CALL && f->owner->module->functions[v->callee - 1].consumed_parameter_count);
            explicit_retirements |= (v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_WIDEN) &&
                xr_lir_boxed_type(f->owner->module, v->type);
        }
    if (f->array_values || explicit_retirements) {
        f->retired_value_count = function->value_count;
        f->retired_values = lower_alloc(f->owner, f->retired_value_count, 1);
        if (f->retired_value_count && !f->retired_values) return false;
    }
    for (uint32_t b = 0; b < function->block_count; ++b)
        for (uint32_t i = 0; i < function->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &function->blocks[b].instructions[i].view;
            if ((v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_MAP_CELL_DROP || v->op == XR_LIR_SET_CELL_DROP) &&
                v->operands[0] != capture_cell) released[v->operands[0] - 1] = 1;
            if (f->retired_values && (v->op == XR_LIR_STRING_HOLD || v->op == XR_LIR_STRING_UNHOLD ||
                v->op == XR_LIR_STRING_HELD_DROP || v->op == XR_LIR_ARRAY_HOLD || v->op == XR_LIR_ARRAY_UNHOLD ||
                v->op == XR_LIR_ARRAY_HELD_DROP || v->op == XR_LIR_ARRAY_DROP || v->op == XR_LIR_MAP_DROP ||
                v->op == XR_LIR_SET_DROP || v->op == XR_LIR_STRING_DROP || v->op == XR_LIR_VALUE_DROP ||
                xr_lir_string_role(f->owner->module, v) == XR_LIR_STRING_OP_APPEND_OWNED))
                f->retired_values[v->operands[0] - 1] = 1;
            if (f->retired_values && v->op == XR_LIR_CALL) {
                const XrLirFunctionData *callee = &f->owner->module->functions[v->callee - 1];
                for (uint32_t k = 0; k < callee->consumed_parameter_count; ++k)
                    f->retired_values[v->operands[callee->consumed_parameters[k]] - 1] = 1;
            }
            /* SUM_NEW and SUM_WIDEN moved each owner operand into their payload. */
            if (f->retired_values && (v->op == XR_LIR_SUM_NEW || v->op == XR_LIR_SUM_WIDEN))
                for (uint32_t k = 0; k < v->operand_count; ++k)
                    if (lower_managed_type(f->owner, function->values[v->operands[k] - 1].type))
                        f->retired_values[v->operands[k] - 1] = 1;
        }
    f->frame_cells = lower_alloc(f->owner, entry->instruction_count, sizeof(*f->frame_cells));
    if (entry->instruction_count && !f->frame_cells) return false;
    for (uint32_t i = 0; i < entry->instruction_count; ++i) {
        const XrLirInstructionView *v = &entry->instructions[i].view;
        if (v->op == XR_LIR_CELL_NEW && v->type == XR_LIR_STRING_CELL && !function->recovered)
            f->frame_cells[f->frame_cell_count++] = (XrLirValue){f->owner->module, f->function.id, v->result};
    }
    return lower_array_cells_inventory(f) && lower_fail_cell_pads(f);
}
static bool lower_invoke_forward(LowerFunction *f, uint32_t from, uint32_t target, XrLirValue produced,
    XrLirEdge *edge) {
    Lower *c=f->owner;
    if (!lower_edge(f,from,target,edge)) return false;
    if (!lower_invoke_parameter(f,target)) return true;
    if (!produced.id || edge->argument_count == UINT32_MAX) return lower_unsupported(c,"invoke result bridge");
    XrLirValue *arguments=lower_alloc(c,(size_t)edge->argument_count + 1,sizeof(*arguments));
    if (!arguments) return false;
    arguments[0]=produced;
    if (edge->argument_count) memcpy(arguments+1,edge->arguments,edge->argument_count*sizeof(*arguments));
    xr_free((void *)edge->arguments);
    edge->arguments=arguments;
    ++edge->argument_count;
    return true;
}

static bool lower_invoke_terminator(LowerFunction *f,uint32_t b,const XrXirInstruction *term) {
    Lower *c=f->owner;
    const LowerClassCall *method = lower_invoke_method(c, f->source, term);
    bool indirect = term->op == XR_XIR_INVOKE_INDIRECT && !method;
    uint32_t callee = method ? method->callee - 1 : (uint32_t)term->immediate;
    uint32_t hidden = indirect ? 0 : lower_hidden_state(c, callee);
    if (hidden && !f->state.id)
        return lower_error(c, XR_LIR_VERIFY_ERROR, "stateful invoke lacks its execution capability");
    uint32_t extra = hidden + indirect + (method != NULL);
    if (term->args[1] > UINT32_MAX - extra) return lower_unsupported(c,"invoke parameter count");
    uint32_t count = term->args[1] + extra;
    XrLirValue *arguments=lower_alloc(c,count,sizeof(*arguments));
    if (count && !arguments) return false;
    bool good = !indirect || lower_value(f, callee, &arguments[0]);
    uint32_t parameters = term->args[1] + (method != NULL);
    for (uint32_t a = 0; a < parameters && good; ++a) {
        uint32_t argument = lower_invoke_argument(f->source, term, method, a);
        XrLirValue *output = &arguments[a + indirect];
        const XrXirType parameter = indirect ? xr_xir_operand_type(f->source, argument) :
            c->source->functions[callee].parameters[a];
        if (!indirect && lower_invoke_array_ref(c, parameter)) {
            good = lower_value(f, argument, output) && lower_array_borrow(f, b, output);
        } else if (lower_invoke_borrows_formal(c, f->source, argument, parameter)) {
            good = lower_build(c, xr_lir_function_parameter(c->module, f->function, argument, output));
        } else if (!indirect && lower_type(c, parameter) == XR_LIR_STRING_CELL) {
            good = lower_value(f, argument, output) && lower_string_borrow(f, b, output);
        } else if (lower_invoke_owner_parameter(c, parameter)) {
            good = lower_value(f, argument, output);
        } else {
            good = lower_slice_source(f,argument,output);
        }
    }
    if (hidden) arguments[count-1]=f->state;
    XrLirType result=lower_type(c,term->type);
    XrLirInstruction call={.op=indirect ? XR_LIR_CALL_INDIRECT : XR_LIR_CALL,
        .type=result,.callee=indirect ? (XrLirFunction){0} : c->functions[callee],
        .operands=arguments,.operand_count=count,.source=lower_source_at(c,true)};
    XrLirInstruction forward={.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.source=call.source};
    XrLirValue produced={0};
    XrLirBlock normal=f->blocks[b];
    bool typed = indirect ? !lower_core_empty_invoke(c, f->source, term) :
        !lower_empty_error(c->source->functions[callee].error_type);
    XrLirOp invoke_op = indirect ? XR_LIR_INVOKE_INDIRECT : XR_LIR_INVOKE;
    bool owned_result=lower_managed_type(c,result);
    if (good && typed && (lower_invoke_owner_edges(f,term) || lower_array_cells_invoke_retires(f,b,term))) {
        /* The synchronous call borrows its operands. A receiver for each
         * possible return then transfers still-live owners or retires them. */
        call.op=invoke_op;
        call.edge_count=2;
        for (uint32_t e=0; e<2 && good; ++e)
            good=lower_edge(f,b,term->targets[e],&call.edges[e]);
        if (good) good=lower_selected_edges(f,b,&call) &&
            lower_managed_release_block(f,b,&call) && lower_lexical_terminator(f,b,NULL) &&
            lower_fail_invoke_dispatch(f,b,&call) &&
            lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],&call));
        for (uint32_t e=0; e<2; ++e) xr_free((void *)call.edges[e].arguments);
        xr_free(arguments);
        return good;
    }
    if (good && typed) {
        good=lower_build(c,xr_lir_add_block(c->module,f->function,result==XR_LIR_UNIT ? NULL : &result,
                result==XR_LIR_UNIT ? 0u : 1u,&normal)) &&
            (result==XR_LIR_UNIT || lower_build(c,xr_lir_block_parameter(c->module,normal,0,&produced)));
        if (good && result==XR_LIR_ARRAY) {
            XrLirArrayShape shape = {lower_array_element(c, term->type)};
            good=lower_build(c,xr_lir_set_array_shape(c->module,produced,&shape));
        }
        uint32_t role = lower_cleanup_role(f, f->source->blocks[b].frontier);
        if (good && role)
            good = lower_build(c, xr_lir_internal_cleanup_block(c->module, normal, role, 0, NULL, 0));
    } else if (good) {
        good=lower_build(c,result==XR_LIR_UNIT ? xr_lir_emit_effect(c->module,normal,&call) :
            xr_lir_emit_value(c->module,normal,&call,&produced));
        /* A resolved empty error set turns an INVOKE (including a
         * default argument) into an ordinary call. Its owned result
         * travels to the success continuation only. */
        if (good && lower_task_recovered(f) && lower_fail_call(f, b, &call, indirect ? UINT32_MAX : callee))
            good = lower_fail_edge_forward(f, b, owned_result ? produced.id : 0, &produced, 1);
    }
    if (good) good=lower_invoke_forward(f,b,term->targets[0],produced,&forward.edges[0]);
    const XrXirBlock *landed=&f->source->blocks[term->targets[0]];
    const XrXirInstruction *receiver=&f->source->instructions[landed->first];
    if (good && typed && owned_result && receiver->op==XR_XIR_INVOKE_DISCARD &&
        !lower_invoke_parameter(f,term->targets[0])) {
        XrLirInstruction drop={.op=lower_drop_operation(result),.type=XR_LIR_UNIT,
            .operands=&produced,.operand_count=1,.source=call.source};
        good=lower_build(c,xr_lir_emit_effect(c->module,normal,&drop));
    }
    if (good && typed) {
        for (uint32_t a=0;a<forward.edges[0].argument_count && good;++a) {
            XrLirValue value=forward.edges[0].arguments[a];
            bool result_owner = a == 0 && owned_result && lower_invoke_parameter(f,term->targets[0]) &&
                value.id == produced.id;
            if (!result_owner && lower_managed_type(c,lower_value_type(f,value)))
                good=lower_unsupported(c,"managed state across invoke successor");
        }
        if (good) good=lower_build(c,xr_lir_set_terminator(c->module,normal,&forward));
        if (good) {
            call.op=invoke_op;
            call.edge_count=2;
            call.edges[0].target=normal;
            call.edges[1].target=f->blocks[term->targets[1]];
        }
    } else if (good) {
        good=lower_selected_edges(f,b,&forward);
    }
    XrLirInstruction *exit=typed ? &call : &forward;
    if (good) good=lower_managed_release_block(f,b,exit) && lower_lexical_terminator(f,b,NULL) &&
        (!typed || lower_fail_invoke_dispatch(f,b,&call)) &&
        lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],exit));
    xr_free((void *)forward.edges[0].arguments);
    xr_free(arguments);
    return good;
}

static bool lower_directory_loop_branch(LowerFunction *f, uint32_t b, const XrXirInstruction *term) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    XrLirBlock normal = {0};
    XrLirValue result = {0}, present = {0};
    uint32_t role = lower_cleanup_role(f, f->source->blocks[b].frontier);
    if (!lower_directory_split(f, b, f->directory_loop.call, &normal, &result) ||
        !lower_build(c, xr_lir_internal_cleanup_block(c->module, normal, role, 0, NULL, 0))) return false;
    XrLirInstruction test = {.op=XR_LIR_NULLABLE_IS_SOME,.type=XR_LIR_I1,
        .operands=&result,.operand_count=1,.source=source};
    XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,
        .operands=&result,.operand_count=1,.source=source};
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,
        .operands=&present,.operand_count=1,.edge_count=2,.source=source};
    uint32_t invert = f->directory_loop.tag->immediate != 0;
    bool forwards = f->directory_loop.unwrap != NULL;
    if (forwards) {
        uint32_t value = f->source->parameter_count + (uint32_t)(f->directory_loop.call - f->source->instructions);
        uint32_t cell = f->array_values ? f->array_values[value] : UINT32_MAX;
        if (cell == UINT32_MAX) return lower_unsupported(c, "directory name has no incoming owner");
        f->states[(size_t)b * f->cell_count + cell] = result;
    }
    bool good = lower_build(c, xr_lir_emit_value(c->module, normal, &test, &present)) &&
        (forwards || lower_build(c, xr_lir_emit_effect(c->module, normal, &drop))) &&
        lower_edge(f, b, term->targets[0], &branch.edges[0]) &&
        lower_edge(f, b, term->targets[1], &branch.edges[1]) &&
        lower_selected_edges(f, b, &branch);
    if (good && invert) {
        XrLirEdge present_edge = branch.edges[1];
        branch.edges[1] = branch.edges[0];
        branch.edges[0] = present_edge;
    }
    if (good) good = lower_build(c, xr_lir_set_terminator(c->module, normal, &branch));
    xr_free((void *)branch.edges[0].arguments);
    xr_free((void *)branch.edges[1].arguments);
    return good;
}

static bool lower_directory_push_branch(LowerFunction *f, uint32_t b, const XrXirInstruction *term) {
    Lower *c = f->owner;
    const XrXirInstruction *push = f->directory_loop.push;
    uint32_t index = (uint32_t)(push - f->source->instructions);
    XrLirValue inputs[2] = {f->values[f->source->parameter_count + index], {0}};
    XrLirValue test = {0}, failed[2] = {inputs[0], {0}}, cell = {0};
    XrLirBlock block = f->blocks[b], fail = {0};
    uint32_t at = c->instruction;
    c->instruction = index;
    XrLirSource source = lower_source(c);
    c->instruction = at;
    XrLirInstruction forward = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.source=source};
    XrLirInstruction zero = {.op=XR_LIR_CONST,.type=XR_LIR_U64,.source=source};
    XrLirInstruction compare = {.op=XR_LIR_ICMP,.type=XR_LIR_I1,
        .operands=inputs,.operand_count=2,.predicate=XR_LIR_EQ,.source=source};
    XrLirInstruction drop = {.op=XR_LIR_ARRAY_CELL_DROP,.type=XR_LIR_UNIT,
        .operands=&cell,.operand_count=1,.source=source};
    XrLirInstruction report = {.op=XR_LIR_MANAGED_FAILURE,.type=XR_LIR_UNIT,
        .operands=failed,.operand_count=2,.source=source};
    bool good = lower_value(f,push->args[0],&cell) &&
        lower_edge(f,b,term->targets[0],&forward.edges[0]) && lower_selected_edges(f,b,&forward) &&
        lower_managed_release_block(f,b,&forward) && lower_lexical_terminator(f,b,NULL) &&
        lower_build(c,xr_lir_emit_value(c->module,block,&zero,&inputs[1])) &&
        lower_build(c,xr_lir_emit_value(c->module,block,&compare,&test)) &&
        lower_build(c,xr_lir_add_block(c->module,f->function,NULL,0,&fail)) &&
        lower_directory_close_chain(f,fail,f->source->blocks[b].frontier,&failed[1]) &&
        lower_build(c,xr_lir_emit_effect(c->module,fail,&drop)) &&
        lower_build(c,xr_lir_set_terminator(c->module,fail,&report));
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&test,.operand_count=1,
        .edge_count=2,.edges={forward.edges[0],{.target=fail}},.source=source};
    if (good) good = lower_build(c,xr_lir_set_terminator(c->module,block,&branch));
    xr_free((void *)forward.edges[0].arguments);
    return good;
}

static bool lower_directory_loop_exit(LowerFunction *f, uint32_t b, const XrLirInstruction *ret) {
    Lower *c = f->owner;
    XrLirValue status = {0};
    if (!lower_directory_close_chain(f, f->blocks[b], f->source->blocks[b].frontier, &status) ||
        !lower_managed_release_block(f, b, ret))
        return false;
    XrLirInstruction guard = {.op=XR_LIR_HOST_DIRECTORY_RETURN_GUARD,.type=XR_LIR_UNIT,
        .operands=&status,.operand_count=1,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &guard));
}

static bool lower_array_task_owner(const LowerFunction *f, const XrXirInstruction *op) {
    return (op->op == XR_XIR_ARRAY_GET || lower_task_aggregate(f->owner,op)) && lower_task_type(f->owner,op->type);
}

/* The binding and its one read only name the same owning local. */
static uint32_t lower_observed_local_task(const LowerFunction *f, const XrXirBlock *block, uint32_t at,
    const uint32_t *uses, const XirLexicalFunction *lexical) {
    const XrXirFunction *body = f->source;
    const uint32_t first = body->parameter_count;
    if (at == block->first || (!lower_task_recovered(f) && (block->frontier || block->panic))) return 0;
    const XrXirInstruction *read = &body->instructions[at - 1];
    const XrXirInstruction *await = &body->instructions[at];
    if (read->op != XR_XIR_CELL_READ || await->args[0] != first + at - 1 ||
        read->args[0] <= first || read->args[0] >= first + at - 1 ||
        uses[at - 1] != 1 || lower_edge_count(f->owner, body, await) != 1) return 0;
    uint32_t binding_at = read->args[0] - first;
    uint32_t spawn_at = binding_at - 1;
    const XrXirInstruction *spawn = &body->instructions[spawn_at];
    const XrXirInstruction *binding = &body->instructions[binding_at];
    if (spawn->op != XR_XIR_GO || binding->op != XR_XIR_CELL_NEW || binding->args[0] != first + spawn_at ||
        uses[spawn_at] != 1 || uses[binding_at] != 1) return 0;
    XrLirType task = lower_type(f->owner, spawn->type);
    if (task != XR_LIR_TASK_UNIT && task != XR_LIR_TASK_I64 && task != XR_LIR_TASK_BOOL && task != XR_LIR_TASK_CAPTURE) return 0;
    for (uint32_t n = 0; n < lexical->binding_count; ++n) {
        const XirLexicalBinding *local = &lexical->bindings[n];
        if (local->value == first + binding_at && local->role == XIR_LEXICAL_LOCAL &&
            local->logical == spawn->type && local->physical == binding->type) return spawn_at + 1;
    }
    return 0;
}

/* Span only a straight sequence of private resumes. A branch, another
 * entry, or a change of handler or cleanup frontier ends the proof. */
static bool lower_task_await_span(LowerFunction *f, uint32_t block, uint32_t owner,
    const uint8_t *incoming, uint32_t *ends) {
    const XrXirFunction *body = f->source;
    uint32_t rank = f->next[block], first = rank;
    const XrXirBlock *at = &body->blocks[block];
    const XrXirInstruction *await = &body->instructions[at->first + at->count - 1];
    if (incoming[await->targets[0]] != 1) return true;
    while (owner - 1 < at->first || owner - 1 >= at->first + at->count) {
        if (!first || incoming[f->order[first]] != 1) return true;
        const XrXirBlock *prev = &body->blocks[f->order[first - 1]];
        const XrXirInstruction *term = &body->instructions[prev->first + prev->count - 1];
        if (term->op != XR_XIR_TASK_AWAIT || term->targets[0] != f->order[first] ||
            lower_edge_count(f->owner, body, term) != 1 || prev->frontier != at->frontier ||
            prev->panic != at->panic) return true;
        --first;
        at = prev;
    }
    if (first != rank) {
        if (!f->task_predecessors) {
            f->task_predecessors = lower_alloc(f->owner, body->block_count, sizeof(*f->task_predecessors));
            if (!f->task_predecessors) return false;
        }
        for (uint32_t n = first + 1; n <= rank; ++n) {
            LowerTaskPredecessor *row = &f->task_predecessors[f->order[n]];
            if (!row->temporary_start || first + 1 < row->temporary_start) row->temporary_start = first + 1;
        }
        ends[owner - 1] = rank + 1;
    }
    f->array_task_resume[await->targets[0]] = owner;
    f->task_lifetimes[owner - 1] = LOWER_TASK_TEMPORARY;
    return true;
}

/* An Array read owns a separate handle. Multiple immutable observations
 * borrow that same handle, so only the last private resume may release
 * it. Any other use (including an escaping copy) invalidates this plan. */
static bool lower_array_observations(LowerFunction *f, const uint8_t *incoming, const uint32_t *uses,
    uint32_t *ends) {
    const XrXirFunction *body = f->source;
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n];
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            uint32_t count = xir_instruction_operand_count(body, op, f->owner->source);
            uint32_t stride = op->op == XR_XIR_PHI ? 2u : 1u;
            for (uint32_t a = stride - 1; a < count; a += stride) {
                uint32_t v = lower_operand_at(body, op, a);
                if (v < body->parameter_count) continue;
                uint32_t def = v - body->parameter_count;
                if (uses[def] < 2 || ends[def] == UINT32_MAX || body->instructions[def].op != XR_XIR_ARRAY_GET ||
                    !lower_array_task_owner(f, &body->instructions[def])) continue;
                ends[def] = op->op == XR_XIR_TASK_AWAIT && !a && lower_edge_count(f->owner, body, op) == 1 ?
                    b + 1 : UINT32_MAX;
            }
        }
    }
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        uint32_t observation = ends[i];
        ends[i] = 0;
        if (observation && observation != UINT32_MAX &&
            !lower_task_await_span(f, observation - 1, i + 1, incoming, ends)) return false;
    }
    return true;
}

static bool lower_tracked_task_operation(Lower *c, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_CELL_TAKE:
        return lower_net_task_argument(c, op->type, lower_type(c, op->type));
    case XR_XIR_GO: case XR_XIR_CELL_NEW: case XR_XIR_CELL_READ:
    case XR_XIR_TASK_AWAIT: case XR_XIR_INVOKE_RESULT:
    case XR_XIR_JUMP: case XR_XIR_BRANCH: case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT:
        return true;
    default:
        return false;
    }
}

/* A push retains its element. An array read or race produces an owner, which a completed
 * await has already observed. Retire direct expression temporaries at those
 * points, before the surrounding loop can re-enter their defining block. */
static bool lower_task_prefix_terminator(XrXirOp op) {
    return op == XR_XIR_RETURN || op == XR_XIR_JUMP || op == XR_XIR_BRANCH ||
        op == XR_XIR_TASK_AWAIT || op == XR_XIR_TASK_AWAIT_RESULT || op == XR_XIR_SCOPE_JOIN ||
        op == XR_XIR_CLEANUP_REGISTER || op == XR_XIR_CLEANUP_LEAVE || op == XR_XIR_INVOKE ||
        op == XR_XIR_TASK_TIMEOUT || op == XR_XIR_THROW || op == XR_XIR_PANIC_ERROR;
}

/* Two paths carrying ordered prefixes of different lengths disagree only
 * on the intervening owners. Record that half-open interval. */
static void lower_task_prefix_difference(uint32_t *ends, uint32_t a, uint32_t b) {
    if (a == b) return;
    uint32_t first = a < b ? a : b, end = a < b ? b : a;
    if (ends[first] < end) ends[first] = end;
}

typedef struct LowerTaskPrefix {
    uint32_t parent, before, after, required_before, required_after;
    bool on_path;
} LowerTaskPrefix;

/* A persistent spawn must occur on a path to normal return. Number its
 * constructors along one real path, then compare the prefixes on every
 * edge. A loop or bypass can only invalidate the owners it actually crosses.
 * If the required owners themselves disagree, leave their existing plan
 * alone (in particular, a loop can use a consuming await). */
static uint32_t lower_keep_discarded_tasks(LowerFunction *f, LowerTaskPrefix *state, uint32_t *ends) {
    const XrXirFunction *body = f->source;
    uint32_t normal = 0, required = 0, last = 0;
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n];
        const XrXirBlock *block = &body->blocks[b];
        const XrXirInstruction *term = &body->instructions[block->first + block->count - 1];
        if (!lower_task_prefix_terminator(term->op)) return 0;
        if (term->op == XR_XIR_RETURN) normal = b + 1;
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            /* These guarded exits presently require no transient task owners. */
            if (block->frontier && (lower_cleanup_class_array_edit(f->owner, body, block->frontier, op) ||
                lower_cleanup_class_shift_result(f->owner, body, block->frontier, op))) return 0;
            if (lower_persistent_task(f, i)) required = b + 1;
            if (f->task_lifetimes[i] == LOWER_TASK_DISCARDED) last = b + 1;
        }
        uint32_t count = lower_edge_count(f->owner, body, term);
        for (uint32_t e = 0; e < count; ++e) {
            uint32_t target = term->targets[e];
            if (n < f->next[target] && !state[target].parent) state[target].parent = b + 1;
        }
    }
    uint32_t exit_block = normal ? normal : required ? required : last;
    if (!exit_block) return 0;
    for (uint32_t b = exit_block; b; b = state[b - 1].parent) state[b - 1].on_path = true;
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n];
        LowerTaskPrefix *row = &state[b];
        if (row->parent) {
            row->before = state[row->parent - 1].after;
            row->required_before = state[row->parent - 1].required_after;
        }
        row->after = row->before;
        row->required_after = row->required_before;
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            if (lower_persistent_task(f, i)) {
                if (!row->on_path) return 0;
                ++row->required_after;
                ++row->after;
            } else if (row->on_path && f->task_lifetimes[i] == LOWER_TASK_DISCARDED) {
                ++row->after;
            }
        }
    }
    memset(ends, 0, (size_t)body->instruction_count * sizeof(*ends));
    const LowerTaskPrefix *exit = &state[exit_block - 1];
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n];
        const XrXirBlock *block = &body->blocks[b];
        const XrXirInstruction *term = &body->instructions[block->first + block->count - 1];
        if (term->op == XR_XIR_RETURN) {
            if (state[b].required_after != exit->required_after) return 0;
            lower_task_prefix_difference(ends, state[b].after, exit->after);
        }
        uint32_t count = lower_edge_count(f->owner, body, term);
        for (uint32_t e = 0; e < count; ++e) {
            const LowerTaskPrefix *target = &state[term->targets[e]];
            if (state[b].required_after != target->required_before) return 0;
            lower_task_prefix_difference(ends, state[b].after, target->before);
        }
    }
    uint32_t index = 0, end = 0, kept = 0;
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n];
        if (!state[b].on_path) continue;
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            bool discarded = f->task_lifetimes[i] == LOWER_TASK_DISCARDED;
            if (!discarded && !lower_persistent_task(f, i)) continue;
            if (end < ends[index]) end = ends[index];
            if (discarded && index >= end) {
                f->task_lifetimes[i] = 0;
                ++kept;
            }
            ++index;
        }
    }
    return kept;
}

static bool lower_task_lifetimes(LowerFunction *f) {
    const XrXirFunction *body = f->source;
    bool relevant = false;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        relevant |= lower_array_task_owner(f, op) || (op->op == XR_XIR_ARRAY_PUSH &&
            lower_task_type(f->owner, xr_xir_operand_type(body, op->args[1]))) ||
            (xr_xir_op_is_spawn(op->op) && !xr_xir_op_is_scoped_spawn(op->op));
    }
    if (!relevant) return true;
    uint32_t *uses = lower_alloc(f->owner, body->instruction_count, sizeof(*uses));
    f->array_task_release = lower_alloc(f->owner, body->instruction_count, sizeof(*uses));
    f->array_task_resume = lower_alloc(f->owner, body->block_count, sizeof(*uses));
    f->task_lifetimes = lower_alloc(f->owner, body->instruction_count, sizeof(*f->task_lifetimes));
    if (!uses || !f->array_task_release || !f->array_task_resume || !f->task_lifetimes) {
        xr_free(uses);
        return false;
    }
    bool repeated_array = false;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        uint32_t count = xir_instruction_operand_count(body, op, f->owner->source);
        uint32_t stride = op->op == XR_XIR_PHI ? 2u : 1u;
        for (uint32_t a = stride - 1; a < count; a += stride) {
            uint32_t v = lower_operand_at(body, op, a);
            if (v < body->parameter_count) continue;
            uint32_t def = v - body->parameter_count;
            if (uses[def] < 2 && ++uses[def] == 2 && body->instructions[def].op == XR_XIR_ARRAY_GET &&
                lower_array_task_owner(f, &body->instructions[def])) repeated_array = true;
        }
    }
    XirLexicalFunction lexical = {0};
    XrXirStatus status = xr_xir_compile_lexical_function(f->owner->request->closed, f->owner->function, &lexical);
    if (status != XR_XIR_OK && status != XR_XIR_UNRESOLVED) {
        xr_free(uses);
        return lower_unsupported(f->owner, "task binding provenance");
    }
    for (uint32_t n = 0; n < lexical.binding_count; ++n) {
        uint32_t v = lexical.bindings[n].value;
        if (v >= body->parameter_count && v - body->parameter_count < body->instruction_count &&
            xr_xir_op_is_spawn(body->instructions[v - body->parameter_count].op) &&
            !xr_xir_op_is_scoped_spawn(body->instructions[v - body->parameter_count].op)) uses[v - body->parameter_count] = 2;
    }
    for (uint32_t n = 0; n < lexical.event_count; ++n) {
        uint32_t value = lexical.events[n].value;
        if (value >= body->parameter_count && value - body->parameter_count < body->instruction_count &&
            !uses[value - body->parameter_count]) uses[value - body->parameter_count] = 2;
    }
    /* A Unit await can omit its result marker. Retire its owned input on
     * the normal landing only when that edge exclusively enters the block. */
    uint8_t *incoming = lower_alloc(f->owner, body->block_count, 1);
    if (!incoming) { xr_free(uses); return false; }
    for (uint32_t n = 0; n < f->ordered; ++n) {
        const XrXirBlock *block = &body->blocks[f->order[n]];
        const XrXirInstruction *term = &body->instructions[block->first + block->count - 1];
        for (uint32_t e = 0; e < lower_edge_count(f->owner, f->source, term); ++e)
            if (incoming[term->targets[e]] < 2) ++incoming[term->targets[e]];
    }
    uint32_t *awaits = lower_alloc(f->owner, body->instruction_count, sizeof(*awaits));
    if (!awaits) { xr_free(incoming); xr_free(uses); return false; }
    if (repeated_array && !lower_array_observations(f, incoming, uses, awaits)) {
        xr_free(awaits); xr_free(incoming); xr_free(uses);
        return false;
    }
    uint32_t task_owners = 0, consumed = 0;
    bool discarded = false;
    for (uint32_t b = 0; b < body->block_count; ++b) {
        if (!f->reachable[b]) continue;
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            bool ordinary_spawn = xr_xir_op_is_spawn(op->op) && !xr_xir_op_is_scoped_spawn(op->op);
            if (ordinary_spawn && status == XR_XIR_OK && !uses[i]) {
                /* A proven discard can retire early if it cannot live in the activation prefix. */
                f->task_lifetimes[i] = LOWER_TASK_DISCARDED;
                discarded = true;
                continue;
            }
            if (ordinary_spawn || lower_array_task_owner(f, op)) ++task_owners;
            uint32_t owner = op->op == XR_XIR_TASK_AWAIT ? lower_observed_local_task(f, block, i, uses, &lexical) : 0;
            if (owner && lower_task_recovered(f)) {
                if (!lower_task_await_span(f, b, owner, incoming, awaits)) {
                    xr_free(awaits); xr_free(incoming); xr_free(uses);
                    return false;
                }
                continue;
            }
            if (owner) {
                awaits[owner - 1] = i + 1;
                ++consumed;
                continue;
            }
            bool thread = op->op == XR_XIR_THREAD_JOIN || op->op == XR_XIR_THREAD_DONE;
            if (op->op != XR_XIR_ARRAY_PUSH && op->op != XR_XIR_TASK_AWAIT && !thread) continue;
            uint32_t v = op->op == XR_XIR_ARRAY_PUSH ? op->args[1] : op->args[0];
            if (v < body->parameter_count) continue;
            uint32_t def = v - body->parameter_count;
            if (def < block->first || def >= i || uses[def] != 1) continue;
            if (op->op == XR_XIR_ARRAY_PUSH) {
                XrXirOp constructor = body->instructions[def].op;
                if (!xr_xir_op_is_spawn(constructor) || xr_xir_op_is_scoped_spawn(constructor)) continue;
                f->array_task_release[i] = def + 1;
            } else if (thread) {
                /* A Thread read borrows its handle; retire the read owner after it. */
                if (!lower_array_task_owner(f, &body->instructions[def])) continue;
                f->array_task_release[i] = def + 1;
            } else {
                if (!lower_array_task_owner(f, &body->instructions[def]) || incoming[op->targets[0]] != 1) continue;
                f->array_task_resume[op->targets[0]] = def + 1;
            }
            f->task_lifetimes[def] = LOWER_TASK_TEMPORARY;
        }
    }
    if (discarded) {
        LowerTaskPrefix *state = lower_alloc(f->owner, body->block_count, sizeof(*state));
        if (!state) { xr_free(awaits); xr_free(incoming); xr_free(uses); return false; }
        task_owners += lower_keep_discarded_tasks(f, state, uses);
        xr_free(state);
    }
    /* An implicit failure can abandon this activation. Only introduce the
     * consuming path when all its ordinary local Task owners are protected. */
    uint32_t occupied_until[XR_LIR_TASK_OWNER_MAX] = {0};
    uint32_t limit = consumed < XR_LIR_TASK_OWNER_MAX ? consumed : XR_LIR_TASK_OWNER_MAX;
    bool tracked = consumed && consumed == task_owners;
    /* The ordinal ranges can include dead error blocks from a Never await.
     * Reuse the occurrence map now that the lexical proofs are complete. */
    memset(uses, 0, (size_t)body->instruction_count * sizeof(*uses));
    for (uint32_t n = 0; tracked && n < f->ordered; ++n) {
        const XrXirBlock *block = &body->blocks[f->order[n]];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) uses[i] = 1;
    }
    for (uint32_t i = 0; tracked && i < body->instruction_count; ++i) {
        if (!uses[i]) continue;
        if (!lower_tracked_task_operation(f->owner, &body->instructions[i]))
            for (uint32_t slot = 0; slot < limit; ++slot)
                if (occupied_until[slot] > i) { tracked = false; break; }
        if (!tracked) break;
        if (!awaits[i]) continue;
        uint32_t slot = 0;
        while (slot < limit && occupied_until[slot] > i) ++slot;
        if (slot == limit) { tracked = false; break; }
        occupied_until[slot] = awaits[i];
        f->task_lifetimes[i] = (uint16_t)(LOWER_TASK_FIRST_SLOT + slot);
        f->task_lifetimes[awaits[i] - 1] = LOWER_TASK_CONSUMING_AWAIT;
    }
    if (!tracked)
        for (uint32_t i = 0; i < body->instruction_count; ++i)
            if (f->task_lifetimes[i] >= LOWER_TASK_CONSUMING_AWAIT) f->task_lifetimes[i] = 0;
    if (f->task_predecessors) f->task_await_ends = awaits;
    else xr_free(awaits);
    xr_free(incoming);
    xr_free(uses);
    return true;
}
static bool lower_persistent_task(const LowerFunction *f, uint32_t instruction) {
    const XrXirInstruction *op = &f->source->instructions[instruction];
    return (!f->task_lifetimes || !f->task_lifetimes[instruction]) &&
        ((xr_xir_op_is_spawn(op->op) && !xr_xir_op_is_scoped_spawn(op->op)) || lower_array_task_owner(f, op));
}

/* Whether block B of a recovered function starts a panic handler. */
static bool lower_task_handler_block(const LowerFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->source->blocks[b];
    return block->count && f->source->instructions[block->first].op == XR_XIR_PANIC_CATCH;
}

/* The prefix a panic handler H, ranked N, starts with. Landings are its only
 * way in: it holds every constructor passed when it is visited, and those of
 * its try body are dead in it. Any other owner constructed since the try
 * began could be missing on a landing's path. */
static bool lower_task_handler_prefix(LowerFunction *f, uint32_t n, const uint32_t *incoming, uint32_t *prefix) {
    const XrXirFunction *body = f->source;
    uint32_t h = f->order[n], entry = UINT32_MAX;
    for (uint32_t m = 0; m < n; ++m)
        if (incoming[m] && incoming[m] < entry && lower_task_region_inside(f, h, f->order[m])) entry = incoming[m];
    uint32_t ordinal = 0;
    for (uint32_t m = 0; m < n; ++m) {
        const XrXirBlock *block = &body->blocks[f->order[m]];
        for (uint32_t i = block->first; i < block->first + block->count; ++i) {
            if (!lower_persistent_task(f, i)) continue;
            if (++ordinal >= entry && lower_task_live_at(f, lower_task_region(f, i), h))
                return lower_unsupported(f->owner, "task owner constructed beside a panic handler's try body");
        }
    }
    *prefix = ordinal + 1;
    return true;
}

/* Each persistent constructor appends one distinct owner in reverse postorder.
 * Carry the length of this ordered prefix over real edges. Joins and backedges
 * must agree on the entire prefix. Each normal return, typed error exit
 * and assertion failure retires the prefix it reached. A loop without
 * constructors preserves its input. In a recovered function an owner lives
 * only where the handler of the try body that constructed it cannot be
 * active: the try body's exits release it, and so do its landings. */
static bool lower_local_task_owners(LowerFunction *f) {
    const XrXirFunction *body = f->source;
    if (!lower_task_lifetimes(f)) return false;
    for (uint32_t i = 0; i < body->instruction_count && !f->local_tasks; ++i)
        f->local_tasks = lower_persistent_task(f, i);
    bool tracked = false;
    if (f->task_lifetimes)
        for (uint32_t i = 0; i < body->instruction_count && !tracked; ++i)
            tracked = f->task_lifetimes[i] >= LOWER_TASK_FIRST_SLOT;
    if (!f->local_tasks && !tracked && !f->task_predecessors) return true;
    if (!f->task_predecessors)
        f->task_predecessors = lower_alloc(f->owner, body->block_count, sizeof(*f->task_predecessors));
    if (!f->task_predecessors) return false;
    if (lower_task_recovered(f) && (f->local_tasks || f->task_await_ends)) {
        f->task_regions = lower_alloc(f->owner, body->instruction_count, sizeof(*f->task_regions));
        if (!f->task_regions) return false;
        for (uint32_t b = 0; b < body->block_count; ++b)
            for (uint32_t i = body->blocks[b].first; i < body->blocks[b].first + body->blocks[b].count; ++i)
                f->task_regions[i] = body->blocks[b].panic;
    }
    uint32_t *incoming = f->stack; /* The traversal stack is idle between graph passes. */
    memset(incoming, 0, (size_t)f->ordered * sizeof(*incoming));
    /* Zero means unseen and one is the empty prefix. Every constructor has
     * an instruction of its own besides its block's terminator. */
    incoming[0] = 1;
    uint32_t constructed = 1;
    bool good = true;
    for (uint32_t n = 0; n < f->ordered && good; ++n) {
        uint32_t b = f->order[n], current = incoming[n];
        if (!current && f->task_regions && lower_task_handler_block(f, b)) {
            if (!lower_task_handler_prefix(f, n, incoming, &current)) return false;
            incoming[n] = current;
        }
        XR_DCHECK(current, "reverse postorder visits each reachable block after an incoming edge");
        f->task_predecessors[b].incoming = current - 1;
        const XrXirBlock *block = &body->blocks[b];
        const XrXirInstruction *term = lower_term(f->owner, body, b);
        if (!term) { good = false; break; }
        if (!lower_task_prefix_terminator(term->op)) {
            good = lower_unsupported(f->owner, "task owner across an exceptional exit"); break;
        }
        for (uint32_t i = 0; i < block->count; ++i) {
            if (!lower_persistent_task(f, block->first + i)) continue;
            if (current != constructed) { good = false; break; }
            current = ++constructed;
        }
        uint32_t count = lower_edge_count(f->owner, f->source, term);
        for (uint32_t e = 0; e < count && good; ++e) {
            uint32_t target = term->targets[e], rank = f->next[target];
            if (incoming[rank] && incoming[rank] != current) { good = false; break; }
            incoming[rank] = current;
            LowerTaskPredecessor *prior = &f->task_predecessors[target];
            if (!prior->first_forward && n < rank) prior->first_forward = b + 1;
            else prior->multiple = true;
        }
    }
    if (!good)
        return lower_unsupported(f->owner, "conditional or repeated task owner construction");
    return true;
}

static bool lower_release_tasks(LowerFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->source->blocks[b];
    return lower_task_releases(f, b, block->first + block->count - 1, f->blocks[b], XR_LIR_TASK_RELEASE,
        lower_source(f->owner), 0, LOWER_NO_BLOCK, LOWER_NO_BLOCK, NULL);
}

/* A try body's normal exit releases the Task owners it constructed, which
 * its successor no longer owns. Only a single-edge exit can: an owner a
 * later binding still names keeps the exit unsupported. */
static bool lower_task_region_exit(LowerFunction *f, uint32_t b, const XrXirInstruction *term) {
    if (!f->task_regions) return true;
    Lower *c = f->owner;
    const XrXirBlock *block = &f->source->blocks[b];
    uint32_t limit = block->first + block->count - 1, count = lower_edge_count(c, f->source, term);
    for (uint32_t e = 0; e < count; ++e) {
        uint32_t target = term->targets[e], leaving = 0;
        if (!lower_task_releases(f, b, limit, (XrLirBlock){0}, XR_LIR_TASK_RELEASE, lower_source(c), 0, target,
                LOWER_NO_BLOCK, &leaving)) return false;
        if (!leaving) continue;
        if (count != 1 || (term->op != XR_XIR_JUMP && term->op != XR_XIR_CLEANUP_LEAVE))
            return lower_unsupported(c, "task owner leaves its panic handler's try body on a branch");
        for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
            if (!xr_lir_task_handle(f->cell_types[cell]) || !f->live[(size_t)target * f->cell_count + cell]) continue;
            for (uint32_t i = 0; i < f->source->instruction_count; ++i)
                if (lower_persistent_task(f, i) && f->current[cell].id &&
                    f->current[cell].id == f->values[f->source->parameter_count + i].id &&
                    !lower_task_live_at(f, lower_task_region(f, i), target))
                    return lower_unsupported(c, "task owner used after its panic handler's try body");
        }
        return lower_task_releases(f, b, limit, f->blocks[b], XR_LIR_TASK_RELEASE, lower_source(c), 0, target,
            LOWER_NO_BLOCK, NULL);
    }
    return true;
}

static bool lower_timeout_terminator(LowerFunction *f, uint32_t b, const XrXirInstruction *term) {
    Lower *c = f->owner;
    XrLirValue operands[2] = {{0}}, expired = {0}, error = {0}, value = {0}, carrier = {0};
    XrLirSource site = lower_source_at(c,true);
    XrLirType task = lower_timeout_task(c,f->source,term);
    bool typed = lower_timeout_typed(c,f->source,term), scalar = task == XR_LIR_TASK_I64 && !typed;
    XrLirType bound = lower_type(c,term->type), result = XR_LIR_I1;
    if (scalar || typed) {
        const XrLirRecordField fields[] = {{.type=typed ? bound : XR_LIR_I64},{.type=XR_LIR_I1}};
        if (!lower_build(c,xr_lir_tuple_type(c->module,fields,2,&result))) return false;
    }
    XrLirInstruction probe = {.op=typed ? XR_LIR_TASK_TIMEOUT_ERROR :
        scalar ? XR_LIR_TASK_TIMEOUT_I64 : XR_LIR_TASK_TIMEOUT_UNIT,.type=result,.source=site,
        .operands=operands,.operand_count=2};
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.source=site,
        .operands=&expired,.operand_count=1,.edge_count=2};
    bool ok = lower_value(f,term->args[0],&operands[0]) && lower_value(f,term->args[1],&operands[1]) &&
        lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&probe,&carrier)) &&
        lower_fail_runtime_forward(f, b, &carrier, 1);
    if (ok && (scalar || typed)) {
        XrLirInstruction get = {.op=XR_LIR_RECORD_FIELD,.type=typed ? bound : XR_LIR_I64,.source=site,
            .operands=&carrier,.operand_count=1};
        ok = lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&get,typed ? &error : &value));
        get.type = XR_LIR_I1;
        get.bits = 1;
        ok = ok && lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&get,&expired));
    } else expired = carrier;
    if (ok && !typed) {
        XrLirInstruction make_error = {.op=XR_LIR_SUM_NEW,.type=bound,.source=site};
        ok = lower_build(c,xr_lir_emit_value(c->module,f->blocks[b],&make_error,&error));
    }
    ok = ok && lower_invoke_forward(f,b,term->targets[1],error,&branch.edges[0]) &&
        lower_invoke_forward(f,b,term->targets[0],value,&branch.edges[1]) && lower_selected_edges(f,b,&branch) &&
        lower_managed_release_block(f,b,&branch) && lower_lexical_terminator(f,b,NULL) &&
        lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],&branch));
    for (uint32_t e=0; e<branch.edge_count; ++e) xr_free((void *)branch.edges[e].arguments);
    return ok;
}

static bool lower_guarded_discard_await(LowerFunction *f, uint32_t b, const XrXirInstruction *term, bool valued) {
    Lower *c = f->owner;
    XrLirValue task = {0};
    if (!lower_value(f, term->args[0], &task)) return false;
    XrLirInstruction guard = {.op=XR_LIR_TASK_AWAIT_DISCARD_GUARD,.type=XR_LIR_I1,
        .source=lower_source(c),.operands=&task,.operand_count=1};
    LowerGuardOwners owners = {0};
    bool ok = lower_guard_owners(f, f->blocks[b], &owners) &&
        lower_guard_split(f,b,&guard,XR_LIR_TASK_AWAIT_RAISE,&owners,true);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    if (!ok || !lower_cleanup_block(f,b,term)) return false;
    XrLirValue result = {0};
    if (valued) {
        XrLirValue handle = {0};
        XrLirInstruction read = {.op=XR_LIR_TASK_GUARDED_I64,.type=XR_LIR_I64,.source=guard.source,
            .operands=&handle,.operand_count=1};
        if (!lower_value(f, term->args[0], &handle) ||
            !lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &result))) return false;
    }
    XrLirInstruction resume = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.source=guard.source,.edge_count=1};
    if (f->cell_count)
        memcpy(&f->states[(size_t)b * f->cell_count], f->current, (size_t)f->cell_count * sizeof(*f->current));
    ok = (valued ? lower_invoke_forward(f,b,term->targets[0],result,&resume.edges[0]) :
            lower_edge(f,b,term->targets[0],&resume.edges[0])) && lower_selected_edges(f,b,&resume) &&
        lower_managed_release_block(f,b,&resume) && lower_lexical_terminator(f,b,NULL) &&
        lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],&resume));
    xr_free((void *)resume.edges[0].arguments);
    return ok;
}

static bool lower_scope_checked(const LowerFunction *f, uint32_t frontier) {
    if (!frontier) return false;
    for (uint32_t b = 0; b < f->source->block_count; ++b) {
        const XrXirBlock *block = &f->source->blocks[b];
        if (block->frontier != frontier) continue;
        for (uint32_t n = 0; n < block->count; ++n) {
            const XrXirInstruction *op = &f->source->instructions[block->first + n];
            if (op->op == XR_XIR_TIMER_AFTER_MS || op->op == XR_XIR_TASK_YIELD ||
                (op->op == XR_XIR_CLASS_METHOD_REF &&
                 lower_cleanup_process_wait_site(f->owner, f->source, frontier, block->first + n)) ||
                xr_lir_checked_sleep_wrapper(f->owner->source,op) ||
                xr_lir_scope_observed_await(f->owner->source,f->source,b,op)) return true;
        }
    }
    return false;
}

static bool lower_guarded_scope_wait(LowerFunction *f, uint32_t b, const XrXirInstruction *term) {
    Lower *c = f->owner;
    bool joining = term->op == XR_XIR_SCOPE_JOIN;
    uint32_t owner = joining ? term->args[0] : f->source->parameter_count + f->source->blocks[b].frontier;
    XrLirValue group = {0};
    if (!lower_value(f,owner,&group)) return false;
    bool capture = !joining && lower_task_type(c,xr_xir_operand_type(f->source,term->args[0])) != XR_LIR_TASK_UNIT;
    uint32_t result = f->source->parameter_count + f->source->blocks[term->targets[0]].first;
    XrLirInstruction guard = {.op=joining ? XR_LIR_SCOPE_JOIN_CHECK :
        capture ? XR_LIR_SCOPE_AWAIT_RESULT : XR_LIR_SCOPE_AWAIT_UNIT,
        .type=capture ? lower_invoke_parameter(f,term->targets[0]) : XR_LIR_I1,
        .source=lower_source(c),.operands=&group,.operand_count=1};
    if (capture) {
        uint32_t slot = lower_scope_observation(f,f->source->blocks[b].frontier,(uint32_t)(term - f->source->instructions));
        if (!slot) return lower_unsupported(c,"scope capture without its verified observer");
        guard.bits = slot - 1;
    }
    LowerGuardOwners owners = lower_scope_guard_owners(f,f->source->blocks[b].frontier);
    bool ok = lower_guard_owners(f,f->blocks[b],&owners) && (capture ?
        lower_checked_managed(f,b,result,guard,&owners) :
        lower_guard_split(f,b,&guard,XR_LIR_SCOPE_RAISE_DRAINED,&owners,true));
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    if (!ok || !lower_cleanup_block(f,b,term)) return false;
    XrLirInstruction finish = {.op=XR_LIR_SCOPE_FINISH_OK,.type=XR_LIR_UNIT,
        .source=guard.source,.operands=&group,.operand_count=1};
    XrLirInstruction branch = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.source=guard.source,.edge_count=1};
    if (f->cell_count)
        memcpy(&f->states[(size_t)b * f->cell_count], f->current, (size_t)f->cell_count * sizeof(*f->current));
    ok = (!joining || lower_build(c,xr_lir_emit_effect(c->module,f->blocks[b],&finish))) &&
        (capture ? lower_invoke_forward(f,b,term->targets[0],f->values[result],&branch.edges[0]) :
         lower_edge(f,b,term->targets[0],&branch.edges[0])) && lower_selected_edges(f,b,&branch) &&
        lower_managed_release_block(f,b,&branch) && lower_lexical_terminator(f,b,NULL) &&
        lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],&branch));
    xr_free((void *)branch.edges[0].arguments);
    return ok;
}

/* A committed temporary node already owns its exact returned Path. Returning
 * the fresh, adjacent result moves the owner without a second retain. */
static bool lower_temp_path_return(const LowerFunction *f, const XrXirBlock *block,
    const XrXirInstruction *ret) {
    const Lower *c = f->owner;
    if (block->frontier || block->count < 2 ||
        !xir_io_native_module_scope(c->source->declarations, c->function, c->source->function_count))
        return false;
    const XrXirInstruction *call = ret - 1;
    if (ret->args[0] != f->source->parameter_count + (uint32_t)(call - f->source->instructions) ||
        call->op != XR_XIR_CALL || call->immediate >= c->source->function_count) return false;
    const uint32_t target = (uint32_t)call->immediate;
    uint32_t fields[2] = {0};
    uint32_t callable = c->source->declarations->functions[target].native_callable;
    return (callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_DIR || callable == XR_NATIVE_CALLABLE_IO_MAKE_TEMP_FILE) &&
        lower_host_abi(c, target, fields) == XR_NATIVE_HOST_TEXT_RESULT;
}

/* The absent value carries no guest effects. Its receiving home may still
 * require allocation, so create it only after normal cleanup and retirement. */
static bool lower_cleanup_finish_nil(LowerFunction *f, uint32_t b, const XrXirInstruction *none, bool pipe_closed) {
    Lower *c = f->owner;
    XrLirSource exit_source = lower_source(c);
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.source=exit_source};
    if (f->local_tasks && !lower_release_tasks(f, b)) return false;
    if (!lower_managed_release_block(f, b, &ret) || !lower_lexical_terminator(f, b, NULL)) return false;
    if (pipe_closed) {
        XrLirInstruction finish = {.op=XR_LIR_HOST_PIPE_CLEANUP_FINISH,.type=XR_LIR_UNIT,.source=exit_source};
        if (!lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &finish))) return false;
    }
    XrLirBlock done = {0};
    if (!lower_build(c, xr_lir_add_block(c->module, f->function, NULL, 0, &done))) return false;
    XrLirInstruction branch = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.source=exit_source,
        .edge_count=1,.edges={{.target=done}}};
    if (!lower_build(c, xr_lir_set_terminator(c->module, f->blocks[b], &branch))) return false;
    uint32_t exit = c->instruction;
    c->instruction = (uint32_t)(none - f->source->instructions);
    XrLirSource none_source = lower_source(c);
    c->instruction = exit;
    XrLirInstruction make = {.op=XR_LIR_NULLABLE_NONE,.type=lower_type(c, none->type),.source=none_source};
    XrLirValue value = {0};
    ret.operands = &value;
    ret.operand_count = 1;
    return lower_build(c, xr_lir_emit_value(c->module, done, &make, &value)) &&
        lower_build(c, xr_lir_set_terminator(c->module, done, &ret));
}

static bool lower_terminator(LowerFunction *f, uint32_t b) {
    Lower *c = f->owner;
    if (f->lexical.count) f->lexical.current = f->lexical.term_scope[b];
    const XrXirBlock *block = &f->source->blocks[b];
    c->block = b;
    if (f->cell_count)
        memcpy(f->current, &f->states[(size_t)b * f->cell_count],
            (size_t)f->cell_count * sizeof(*f->current));
    c->instruction = block->first + block->count - 1;
    const XrXirInstruction *term = lower_term(c, f->source, b);
    if (!term)
        return false;
    if (f->deadline_checks && f->deadline_checks[b]) {
        XrLirInstruction poll = {.op=XR_LIR_TASK_BEGIN_CANCEL_UNWIND,.type=XR_LIR_I1,
            .bits=XR_LIR_TEST_DEADLINE_GUARD,.source=lower_source(c)};
        LowerGuardOwners owners = {0}; /* Verification permits only scalar values before the guard. */
        if (!lower_guard_split(f, b, &poll, XR_LIR_TASK_RAISE_CANCEL, &owners, false)) return false;
    }
    /* In a recovered function an await's failure landing runs the cleanup. */
    if (!lower_task_recovered(f) &&
        lower_cleanup_discard_await(c, f->source, block->frontier, term, f->scope_reference_uses))
        return lower_guarded_discard_await(f,b,term,false);
    if (!lower_task_recovered(f) && lower_cleanup_value_await(c, f->source, block->frontier, term))
        return lower_guarded_discard_await(f,b,term,true);
    if ((term->op == XR_XIR_SCOPE_JOIN && lower_scope_checked(f,block->frontier)) ||
        xr_lir_scope_observed_await(c->source,f->source,b,term)) return lower_guarded_scope_wait(f,b,term);
    bool directory_closed = false, pipe_closed = false;
    /* A registration commits only after every edge argument has been
     * prepared. Until then failures unwind the preceding frontier. */
    if (term->op != XR_XIR_CLEANUP_REGISTER && !lower_cleanup_block(f, b, term)) return false;
    const XrXirInstruction *directory_tail = f->directory_first_tail ? lower_directory_tail(c, f->source, b) : NULL;
    if (directory_tail) return lower_directory_next(f, b, directory_tail);
    if (f->directory_loop.call && f->directory_loop.block == b)
        return lower_directory_loop_branch(f, b, term);
    if (f->directory_loop.push && f->directory_loop.push_block == b)
        return lower_directory_push_branch(f,b,term);
    bool directory_exit = f->directory_loop.call && block->frontier && term->op == XR_XIR_RETURN;
    bool array_exit = directory_exit && lower_directory_array_return(c, f->source, block);
    if (!lower_recovery_exit(f, b, term)) return false;
    if (!directory_exit && !lower_cleanup_exit(f, b, term, &directory_closed, &pipe_closed)) return false;
    if (!lower_task_region_exit(f, b, term)) return false;
    if (!directory_exit && !directory_closed && !c->source->declarations->functions[c->function].cleanup_owner) {
        const XrXirInstruction *none = lower_cleanup_nil_return(c, f->source, block);
        if (none) return lower_cleanup_finish_nil(f, b, none, pipe_closed);
    }
    if (term->op == XR_XIR_TASK_AWAIT || term->op == XR_XIR_TASK_AWAIT_RESULT || term->op == XR_XIR_SCOPE_JOIN) {
        bool joining = term->op == XR_XIR_SCOPE_JOIN;
        XrLirValue task = {0};
        XrXirType handle = xr_xir_operand_type(f->source, term->args[0]);
        XrLirInstruction await = {.op = lower_terminator_op(term->op),
            .type = joining || term->op == XR_XIR_TASK_AWAIT_RESULT ? XR_LIR_UNIT : lower_type(c, xr_xir_task_element(c->source->types, handle)), .source = lower_source(c),
            .operands = &task, .operand_count = 1, .edge_count = lower_edge_count(c, f->source, term)};
        if (f->task_lifetimes && f->task_lifetimes[term - f->source->instructions] == LOWER_TASK_CONSUMING_AWAIT)
            await.bits = XR_LIR_AWAIT_CONSUME;
        XrLirEdge failure = {0};
        bool landed = false;
        bool good = lower_value(f, term->args[0], &task);
        for (uint32_t e = 0; e < await.edge_count && good; ++e)
            good = lower_edge(f, b, term->targets[e], &await.edges[e]);
        /* The failure edge carries the owners left live once the block has
         * released those its ordinary edges do not pass. */
        good = good && lower_selected_edges(f, b, &await) &&
            lower_managed_release_block(f, b, &await) && lower_lexical_terminator(f, b, NULL) &&
            lower_fail_await(f, b, &await, &failure, &landed);
        /* The failure edge follows the ordinary ones, which it never selects. */
        uint32_t ordinary = await.edge_count;
        if (landed) {
            XR_DCHECK(await.bits != XR_LIR_AWAIT_CONSUME, "a recovered function tracks no Task owner");
            await.bits = XR_LIR_AWAIT_LANDED;
            await.edges[await.edge_count++] = failure;
        }
        good = good && lower_build(c, xr_lir_set_terminator(c->module, f->blocks[b], &await));
        for (uint32_t e = 0; e < ordinary; ++e) xr_free((void *)await.edges[e].arguments);
        if (landed) xr_free((void *)failure.arguments);
        return good;
    }
    if (term->op == XR_XIR_INVOKE || term->op == XR_XIR_INVOKE_INDIRECT)
        return lower_invoke_terminator(f,b,term);
    if (term->op == XR_XIR_TASK_TIMEOUT) return lower_timeout_terminator(f,b,term);
    XrLirOp op = lower_checked_terminator_op(c, term->op);
    if (op == XR_LIR_OP_INVALID) return false;
    if (op == XR_LIR_CONDBR && lower_edge_count(c, f->source, term) == 1) op = XR_LIR_BR;
    XrLirValue value = {0};
    XrLirInstruction instruction = {.op = op, .type = XR_LIR_UNIT, .source = lower_source(c)};
    bool good = true;
    if (op == XR_LIR_RET) {
        if (f->local_tasks && !lower_release_tasks(f, b)) return false;
        if (f->managed_append) {
            XrLirInstruction zero = {.op=XR_LIR_CONST,.type=XR_LIR_U64};
            good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &zero, &value));
            instruction.operands = &value;
            instruction.operand_count = 1;
        } else if (f->source->result != XR_XIR_UNIT && !lower_generator_body(c, c->function)) {
            good = lower_value(f, term->args[0], &value);
            bool checked_spawn_result = lower_lexical_defer_frontier(f->source, block->frontier) &&
                lower_cleanup_exec_spawn(c, lower_place_definition(f->source, term->args[0]));
            /* A split moved this result into the normal block. A return
             * transfers that owner directly, including after the final
             * cleanup. A borrowed formal still needs an independent copy. */
            const XrLirFunctionData *body = &c->module->functions[f->function.id - 1];
            bool transfer = good && lower_task_recovered(f) && block->frontier && value.id &&
                body->values[value.id - 1].parameter && body->values[value.id - 1].block == f->blocks[b].id &&
                xr_lir_block_owner_type(c->module, body->values[value.id - 1].type) &&
                !lower_registered_capture(f, b, value);
            if (good && !transfer && !array_exit && !checked_spawn_result &&
                lower_managed_type(f->owner, lower_type(c, f->source->result)) &&
                !lower_temp_path_return(f, block, term) && !lower_pipe_constructor_return(c, f->source, block, term) &&
                !lower_pipe_read_return(c, f->source, block, term) &&
                !lower_capture_constructor_return(c, f->source, block, term)) {
                XrLirValue result = {0};
                instruction.operands = &value;
                instruction.operand_count = 1;
                good = lower_managed_copy(f, b, value, &result);
                value = result;
                if (good) good = lower_copy_status(f, b, UINT32_MAX, &f->blocks[b], result, &instruction, NULL, 0);
            }
            instruction.operands = &value;
            instruction.operand_count = 1;
        }
    } else if (op == XR_LIR_RETURN_ERROR || op == XR_LIR_PANIC_ERROR) {
        if (op == XR_LIR_RETURN_ERROR && !lower_guard_release_tasks(f,b,f->blocks[b],instruction.source,0)) return false;
        XrXirType remainder=op == XR_LIR_RETURN_ERROR ?
            lower_catch_remainder(c,f->source,b,term->args[0]) : XR_XIR_UNIT;
        if (remainder) {
            uint32_t variant=0;
            good=lower_error_union_member(c,lower_error_operand(c,f->source,term->args[0]),remainder,&variant) &&
                lower_catch_member(f,b,term->args[0],remainder,variant,&value);
        } else good = lower_value(f,term->args[0],&value);
        XrLirType bound = op == XR_LIR_RETURN_ERROR ? lower_function_error_type(c, c->function) : XR_LIR_TYPE_INVALID;
        if (good && bound && lower_value_type(f,value) != bound) {
            /* A member or smaller union enters the declared error union. */
            XrLirValue widened = {0};
            XrLirInstruction widen = {.op=XR_LIR_SUM_WIDEN, .type=bound, .operands=&value, .operand_count=1,
                .source=lower_source(c)};
            good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &widen, &widened));
            value = widened;
        }
        instruction.operands = &value;
        instruction.operand_count = 1;
        if (good && op == XR_LIR_PANIC_ERROR) {
            XrLirLiteral literal={0};
            good=lower_build(c,xr_lir_error_literal(c->module,lower_value_type(f,value),&literal));
            instruction.bits=literal.id;
        }
    } else if (lower_iterator_pull(term->op)) {
        good = lower_iterator_terminator(f, b, term, &instruction);
    } else {
        if (op == XR_LIR_CONDBR) {
            good = lower_value(f, term->args[0], &value);
            instruction.operands = &value;
            instruction.operand_count = 1;
        }
        instruction.edge_count = lower_edge_count(c,f->source,term);
        for (uint32_t e = 0; e < instruction.edge_count && good; ++e)
            good = lower_edge(f, b, term->targets[e], &instruction.edges[e]);
    }
    if (good) good = lower_selected_edges(f, b, &instruction);
    if (good && term->op == XR_XIR_CLEANUP_REGISTER) good = lower_cleanup_block(f, b, term);
    if (good) good = directory_exit && !array_exit ? lower_directory_loop_exit(f, b, &instruction) :
        lower_managed_release_block(f, b, &instruction);
    if (good) good = lower_lexical_terminator(f, b,
        op == XR_LIR_RET && lower_callable_type(f, f->source->result) ? &value : NULL);
    /* The landing receives the owners left once the block released those
     * the assertion does not need. */
    if (good && op == XR_LIR_PANIC_ERROR) {
        bool landed = false;
        good = lower_fail_assert(f, b, value, &instruction.edges[0], &landed);
        if (landed) instruction.edge_count = 1;
        /* The landing retires the prefix after unwinding its defers. A
         * terminal assertion has no such edge and retires it here. */
        else if (good) good = lower_guard_release_tasks(f, b, f->blocks[b], instruction.source, 0);
    }
    if (good && directory_closed) {
        XrLirInstruction poll = {.op=XR_LIR_HOST_DIRECTORY_CLEANUP_POLL, .type=XR_LIR_UNIT,
            .source=instruction.source};
        good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &poll));
    }
    if (good && pipe_closed) {
        XrLirInstruction finish = {.op=XR_LIR_HOST_PIPE_CLEANUP_FINISH,.type=XR_LIR_UNIT,.source=instruction.source};
        good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &finish));
    }
    if (good)
        good = lower_build(c, xr_lir_set_terminator(c->module, f->blocks[b], &instruction));
    for (uint32_t e = 0; e < 2; ++e)
        xr_free((void *) instruction.edges[e].arguments);
    return good;
}

static const char *lower_os_target_name(const XrXirTarget *target, uint32_t callable) {
    if (callable == XR_NATIVE_CALLABLE_OS_PLATFORM) {
        switch (target->os) {
        case XR_TARGET_QUERY_VALUE_OS_WINDOWS: return "windows";
        case XR_TARGET_QUERY_VALUE_OS_LINUX: return "linux";
        case XR_TARGET_QUERY_VALUE_OS_MACOS: return "darwin";
        }
    } else {
        switch (target->architecture) {
        case XR_TARGET_QUERY_VALUE_ARCH_X86_64: return "x64";
        case XR_TARGET_QUERY_VALUE_ARCH_AARCH64: return "arm64";
        case XR_TARGET_QUERY_VALUE_ARCH_POWERPC64: return "ppc64";
        case XR_TARGET_QUERY_VALUE_ARCH_LOONGARCH64: return "loongarch64";
        }
    }
    return NULL;
}

static bool lower_os_target_body(Lower *c, XrLirFunction function, uint32_t callable) {
    const XrXirTarget *target = xr_xir_compile_artifact_target(c->request->closed);
    const char *name = xr_xir_target_valid(target) ? lower_os_target_name(target, callable) : NULL;
    if (!name)
        return lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked target for OS query"), false;
    XrLirBlock block = {0};
    XrLirLiteral literal = {0};
    XrLirValue result = {0};
    if (!lower_build(c, xr_lir_add_literal(c->module, name, strlen(name), &literal)) ||
        !lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block))) return false;
    XrLirInstruction owned = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING, .bits=literal.id};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
    return lower_build(c, xr_lir_emit_value(c->module, block, &owned, &result)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

/* A synthesized operation transfers an owned result only on success.
 * A projected storage owner crosses both edges; a failed operation
 * must retire it before propagating the status. */
static bool lower_synthetic_status_projected(Lower *c, XrLirFunction function, XrLirBlock *block,
    XrLirType type, XrLirValue *result, XrLirSource source, XrLirValue *projected, uint32_t projections) {
    if (!lower_source_recovered(c, c->function)) return true;
    XR_CHECK(projections <= 2 && (!projections || projected), "a synthetic call projects at most two owners");
    XrLirBlock normal, failure;
    XrLirValue status = {0}, delivered = {0}, formal = {0};
    XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS, .type=XR_LIR_U8, .source=source};
    XrLirInstruction branch = {.op=XR_LIR_FAIL_BR, .type=XR_LIR_UNIT, .operands=&status, .operand_count=1,
        .edge_count=2, .source=source};
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN, .type=XR_LIR_UNIT, .operands=&delivered,
        .operand_count=1, .source=source};
    bool owned = type != XR_LIR_UNIT && xr_lir_block_owner_type(c->module, type);
    XrLirType success[3] = {type}, failed[3] = {XR_LIR_U8};
    XrLirValue arguments[3] = {{0}};
    if (owned) arguments[0] = *result;
    for (uint32_t p = 0; p < projections; ++p) {
        success[owned + p] = failed[1 + p] = c->module->functions[function.id - 1].values[projected[p].id - 1].type;
        arguments[owned + p] = projected[p];
    }
    uint32_t count = owned + projections;
    if (!lower_build(c, xr_lir_add_block(c->module, function, count ? success : NULL, count, &normal)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, failed, 1 + projections, &failure)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &delivered)) ||
        !lower_build(c, xr_lir_emit_value(c->module, *block, &read, &status))) return false;
    if (owned) {
        const XrLirValueData *made = &c->module->functions[function.id - 1].values[result->id - 1];
        XrLirArrayShape shape = {made->array_element};
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, 0, &formal)) ||
            (xr_lir_internal_array_type(type) &&
                !lower_build(c, xr_lir_set_array_shape(c->module, formal, &shape)))) return false;
    }
    for (uint32_t p = projections; p-- > 0;) {
        XrLirValue retired = {0};
        XrLirInstruction drop = {.op=lower_drop_operation(failed[1 + p]), .type=XR_LIR_UNIT,
            .operands=&retired, .operand_count=1};
        if (!lower_build(c, xr_lir_block_parameter(c->module, normal, owned + p, &projected[p])) ||
            !lower_build(c, xr_lir_block_parameter(c->module, failure, 1 + p, &retired)) ||
            !lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    branch.edges[0] = (XrLirEdge){normal, count ? arguments : NULL, count};
    branch.edges[1] = (XrLirEdge){failure, projections ? &arguments[owned] : NULL, projections};
    if (!lower_build(c, xr_lir_set_terminator(c->module, *block, &branch)) ||
        !lower_build(c, xr_lir_set_terminator(c->module, failure, &leave))) return false;
    *block = normal;
    if (owned) *result = formal;
    return true;
}

static bool lower_synthetic_status(Lower *c, XrLirFunction function, XrLirBlock *block,
    XrLirType type, XrLirValue *result, XrLirSource source) {
    return lower_synthetic_status_projected(c, function, block, type, result, source, NULL, 0);
}

static bool lower_strict_utf8_body(Lower *c, uint32_t index) {
    XrLirFunction function = c->functions[index];
    XrLirType optional = XR_LIR_TYPE_INVALID;
    XrLirType error = lower_type(c, c->source->functions[index].error_type);
    XrLirBlock entry = {0}, normal = {0}, failure = {0};
    XrLirValue bytes = {0}, decoded = {0}, present = {0}, string = {0}, invalid = {0};
    XrLirValue normal_value = {0}, failure_value = {0};
    uint32_t intrinsic = 0;
    if (!lower_build(c, xr_lir_nullable_type(c->module, XR_LIR_STRING, &optional)) ||
        !lower_build(c, xr_lir_slice_operation(c->module, XR_LIR_SLICE_OP_STRICT_UTF8, XR_LIR_U8, 0, &intrinsic)) ||
        !lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &entry)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, &optional, 1, &normal)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, &optional, 1, &failure)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, normal, 0, &normal_value)) ||
        !lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &failure_value)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, entry)) ||
        !lower_build(c, xr_lir_function_parameter(c->module, function, 0, &bytes))) return false;
    c->module->functions[function.id - 1].strict_utf8 = true;
    XrLirInstruction decode = {.op=XR_LIR_CALL_INTRINSIC, .type=optional,
        .intrinsic=intrinsic, .operand_count=1, .operands=&bytes};
    XrLirInstruction test = {.op=XR_LIR_NULLABLE_IS_SOME, .type=XR_LIR_I1, .operand_count=1, .operands=&decoded};
    XrLirInstruction branch = {.op=XR_LIR_CONDBR, .type=XR_LIR_UNIT, .operand_count=1, .operands=&present,
        .edge_count=2, .edges={{.target=normal,.arguments=&decoded,.argument_count=1},
            {.target=failure,.arguments=&decoded,.argument_count=1}}};
    /* The true edge of IS_SOME forwards that exact decoded owner. */
    XrLirInstruction unwrap = {.op=XR_LIR_NULLABLE_UNWRAP, .type=XR_LIR_STRING, .operand_count=1,
        .operands=&normal_value, .bits=XR_LIR_UNWRAP_PRESENT};
    XrLirInstruction drop_normal = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operand_count=1, .operands=&normal_value};
    XrLirInstruction drop_failure = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operand_count=1, .operands=&failure_value};
    XrLirInstruction returned = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operand_count=1, .operands=&string};
    /* The authenticated prelude enum has exactly one variant, InvalidUtf8. */
    XrLirInstruction construct = {.op=XR_LIR_SUM_NEW, .type=error};
    XrLirInstruction thrown = {.op=XR_LIR_RETURN_ERROR, .type=XR_LIR_UNIT, .operand_count=1, .operands=&invalid};
    return lower_build(c, xr_lir_emit_value(c->module, entry, &decode, &decoded)) &&
        lower_synthetic_status(c, function, &entry, optional, &decoded, decode.source) &&
        lower_build(c, xr_lir_emit_value(c->module, entry, &test, &present)) &&
        lower_build(c, xr_lir_set_terminator(c->module, entry, &branch)) &&
        lower_build(c, xr_lir_emit_value(c->module, normal, &unwrap, &string)) &&
        lower_build(c, xr_lir_emit_effect(c->module, normal, &drop_normal)) &&
        lower_build(c, xr_lir_set_terminator(c->module, normal, &returned)) &&
        lower_build(c, xr_lir_emit_effect(c->module, failure, &drop_failure)) &&
        lower_build(c, xr_lir_emit_value(c->module, failure, &construct, &invalid)) &&
        lower_build(c, xr_lir_set_terminator(c->module, failure, &thrown));
}

static bool lower_crypto_random_bytes_body(Lower *c, XrLirFunction function) {
    XrLirBlock block = {0};
    XrLirValue reference = {0};
    XrLirInstruction fill = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_UNIT, .operands=&reference, .source=lower_source(c),
        .operand_count=1};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
    return lower_build(c, xr_lir_array_mutator(c->module, XR_LIR_U8, XR_LIR_ARRAY_REF,
               XR_LIR_ARRAY_OP_RANDOM_BYTES, &fill.intrinsic)) &&
        lower_build(c, xr_lir_define_function(c->module, function)) &&
        lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) &&
        lower_build(c, xr_lir_set_entry(c->module, function, block)) &&
        lower_build(c, xr_lir_function_parameter(c->module, function, 0, &reference)) &&
        lower_build(c, xr_lir_emit_effect(c->module, block, &fill)) &&
        lower_synthetic_status(c, function, &block, XR_LIR_UNIT, NULL, fill.source) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_crypto_timing_equal_body(Lower *c, XrLirFunction function) {
    XrLirBlock block = {0};
    XrLirValue arguments[2] = {{0}}, result = {0};
    XrLirInstruction compare = {.op=XR_LIR_CALL_INTRINSIC, .type=XR_LIR_I1, .source=lower_source(c),
        .operand_count=2, .operands=arguments};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operand_count=1, .operands=&result};
    return lower_build(c, xr_lir_array_operation(c->module,XR_LIR_U8,
               XR_LIR_ARRAY_OP_TIMING_EQUAL,&compare.intrinsic)) &&
        lower_build(c, xr_lir_define_function(c->module,function)) &&
        lower_build(c, xr_lir_add_block(c->module,function,NULL,0,&block)) &&
        lower_build(c, xr_lir_set_entry(c->module,function,block)) &&
        lower_build(c, xr_lir_function_parameter(c->module,function,0,&arguments[0])) &&
        lower_build(c, xr_lir_function_parameter(c->module,function,1,&arguments[1])) &&
        lower_build(c, xr_lir_emit_value(c->module,block,&compare,&result)) &&
        lower_synthetic_status(c, function, &block, XR_LIR_I1, &result, compare.source) &&
        lower_build(c, xr_lir_set_terminator(c->module,block,&ret));
}

static bool lower_unicode_body(Lower *c, uint32_t index, XrLirOp operation) {
    XrLirFunction function = c->functions[index];
    XrLirBlock block = {0};
    XrLirValue operands[2] = {{0}}, result = {0};
    bool lookup = operation == XR_LIR_UNICODE_PROPERTY_ID;
    XrLirInstruction query = {.op=operation, .type=lookup ? XR_LIR_I64 : XR_LIR_I1,
        .operands=operands, .operand_count=lookup ? 1u : 2u};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
    return lower_build(c, xr_lir_define_function(c->module, function)) &&
        lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) &&
        lower_build(c, xr_lir_set_entry(c->module, function, block)) &&
        lower_build(c, xr_lir_function_parameter(c->module, function, 0, &operands[0])) &&
        (lookup || lower_build(c, xr_lir_function_parameter(c->module, function, 1, &operands[1]))) &&
        lower_build(c, xr_lir_emit_value(c->module, block, &query, &result)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_net_storage_body(Lower *c, uint32_t index, uint32_t id) {
    const XrXirFunction *body = &c->source->functions[index];
    const XrXirTypeNode *wrapper = xr_xir_type_node(c->source->types, body->parameters[0]);
    XrLirType storage = lower_type(c, wrapper->nominal.fields[0]);
    XrLirType result_type = lower_type(c, body->result);
    XrLirFunction function = c->functions[index];
    XrLirBlock block = {0};
    XrLirValue handle = {0}, operands[3] = {{0}}, result = {0};
    XrLirOp op;
    uint32_t operation_id = id;
    uint32_t count = body->parameter_count;
    switch (id) {
    case XR_NATIVE_CALLABLE_NET_CONN_FD: case XR_NATIVE_CALLABLE_NET_LISTENER_FD: op = XR_LIR_NET_SOCKET_FD; break;
    case XR_NATIVE_CALLABLE_NET_CONN_ERRNO: case XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO: op = XR_LIR_NET_SOCKET_ERRNO; break;
    case XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST: op = XR_LIR_NET_UDP_PEER_HOST; break;
    case XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT: op = XR_LIR_NET_UDP_PEER_PORT; break;
    case XR_NATIVE_CALLABLE_NET_LISTENER_PORT: op = XR_LIR_NET_LISTENER_PORT; break;
    case XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE: op = XR_LIR_NET_LISTENER_CODE; break;
    case XR_NATIVE_CALLABLE_NET_CONN_CLOSE: op = XR_LIR_NET_CONN_CLOSE; break;
    case XR_NATIVE_CALLABLE_NET_CONN_IS_TLS: op = XR_LIR_NET_CONN_IS_TLS; break;
    case XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL:
#ifdef XR_PRODUCT_NET_TLS
        op = XR_LIR_NET_TLS_PROTOCOL;
#else
        op = XR_LIR_NULLABLE_NONE;
        operation_id = 0;
        count = 0;
#endif
        break;
    case XR_NATIVE_CALLABLE_NET_CONN_IO_CODE:
        /* After projection, this is the same authenticated storage read. */
        op = XR_LIR_NET_CONN_CODE;
        operation_id = XR_NATIVE_CALLABLE_NET_CONN_LAST_CODE;
        break;
    case XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE: op = XR_LIR_NET_LISTENER_CLOSE; break;
    case XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE: op = XR_LIR_NET_ACCEPT_DEADLINE; break;
    case XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE: op = XR_LIR_NET_CONN_SET_DEADLINE; break;
    case XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN: op = XR_LIR_NET_CONN_SHUTDOWN; break;
    default: return false;
    }
    bool returns_value = result_type != XR_LIR_UNIT;
    XrLirInstruction project = {.op=XR_LIR_CLASS_FIELD,.type=storage,.operands=&handle,.operand_count=1};
    XrLirInstruction call = {.op=op,.type=result_type,.operands=count ? operands : NULL,.operand_count=count,
        .bits=operation_id};
    XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP,.type=XR_LIR_UNIT,.operands=operands,.operand_count=1};
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,
        .operands=returns_value ? &result : NULL,.operand_count=returns_value ? 1u : 0u};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block)) ||
        !lower_build(c, xr_lir_function_parameter(c->module, function, 0, &handle))) return false;
    for (uint32_t p = 1; p < body->parameter_count; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, p, &operands[p]))) return false;
    return lower_build(c, xr_lir_emit_value(c->module, block, &project, &operands[0])) &&
        lower_build(c, returns_value ? xr_lir_emit_value(c->module, block, &call, &result) :
            xr_lir_emit_effect(c->module, block, &call)) &&
        (!xr_lir_internal_status_point(op) || lower_synthetic_status_projected(c, function, &block,
            result_type, &result, call.source, &operands[0], 1)) &&
        lower_build(c, xr_lir_emit_effect(c->module, block, &drop)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_net_body(Lower *c, uint32_t index, uint32_t id) {
    if (id == XR_NATIVE_CALLABLE_NET_UDP_PEER_HOST || id == XR_NATIVE_CALLABLE_NET_UDP_PEER_PORT ||
        id == XR_NATIVE_CALLABLE_NET_CONN_FD || id == XR_NATIVE_CALLABLE_NET_LISTENER_FD ||
        id == XR_NATIVE_CALLABLE_NET_CONN_ERRNO || id == XR_NATIVE_CALLABLE_NET_LISTENER_ERRNO ||
        id == XR_NATIVE_CALLABLE_NET_CONN_CLOSE || id == XR_NATIVE_CALLABLE_NET_LISTENER_PORT ||
        id == XR_NATIVE_CALLABLE_NET_LISTENER_LAST_CODE ||
        id == XR_NATIVE_CALLABLE_NET_LISTENER_CLOSE || id == XR_NATIVE_CALLABLE_NET_CONN_IS_TLS ||
        id == XR_NATIVE_CALLABLE_NET_CONN_IO_CODE ||
        id == XR_NATIVE_CALLABLE_NET_ACCEPT_DEADLINE || id == XR_NATIVE_CALLABLE_NET_CONN_SET_DEADLINE ||
        id == XR_NATIVE_CALLABLE_NET_CONN_SHUTDOWN || id == XR_NATIVE_CALLABLE_NET_TLS_PROTOCOL)
        return lower_net_storage_body(c, index, id);
    XrLirFunction function = c->functions[index];
    XrLirBlock block = {0};
    XrLirValue operands[5] = {{0}}, result = {0};
    const XrXirFunction *body = &c->source->functions[index];
    XrLirOp op;
    uint64_t bits = id;
    switch (id) {
    case XR_NATIVE_CALLABLE_NET_HAS_TLS:
        op = XR_LIR_CONST;
        bits = lower_product_has_tls();
        break;
    case XR_NATIVE_CALLABLE_NET_CONNECT_FD: op = XR_LIR_NET_CONNECT; break;
    case XR_NATIVE_CALLABLE_NET_CONN_LAST_CODE: op = XR_LIR_NET_CONN_CODE; break;
    case XR_NATIVE_CALLABLE_NET_LISTEN_FD: op = XR_LIR_NET_LISTEN; break;
    case XR_NATIVE_CALLABLE_NET_UDP_BIND: op = XR_LIR_NET_UDP_BIND; break;
    case XR_NATIVE_CALLABLE_NET_TLS_SERVER_CONTEXT:
#ifdef XR_PRODUCT_NET_TLS
        op = XR_LIR_NET_TLS_SERVER_CONTEXT;
        break;
#else
        return lower_unsupported(c, "TLS context provider linkage");
#endif
    case XR_NATIVE_CALLABLE_NET_UDP_MULTICAST_BIND: op = XR_LIR_NET_UDP_MULTICAST_BIND; break;
    case XR_NATIVE_CALLABLE_NET_RESOLVE_ALL: op = XR_LIR_NET_RESOLVE; break;
    default: return lower_unsupported(c, "unregistered Net host leaf");
    }
    XrLirInstruction call = {.op=op,.type=lower_type(c,body->result),
        .operands=operands,.operand_count=body->parameter_count,.bits=bits};
    XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.operands=&result,.operand_count=1};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block))) return false;
    for (uint32_t i = 0; i < body->parameter_count; ++i)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, i, &operands[i]))) return false;
    return lower_build(c, xr_lir_emit_value(c->module, block, &call, &result)) &&
        (!xr_lir_internal_status_point(op) || lower_synthetic_status(c, function, &block, call.type, &result, call.source)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_mem_body(Lower *c, uint32_t index, uint32_t id) {
    XrLirFunction function = c->functions[index];
    XrLirBlock block = {0};
    XrLirValue arguments[3] = {{0}}, result = {0};
    XrLirOp operation;
    switch (id) {
    case XR_NATIVE_CALLABLE_BUFFER_LENGTH: operation = XR_LIR_BUFFER_LENGTH; break;
    case XR_NATIVE_CALLABLE_BUFFER_BORROW_PTR: operation = XR_LIR_BUFFER_BORROW_PTR; break;
    case XR_NATIVE_CALLABLE_BUFFER_RESIZE: operation = XR_LIR_BUFFER_RESIZE; break;
    case XR_NATIVE_CALLABLE_MEM_MOVE: operation = XR_LIR_BUFFER_PTR_MOVE; break;
    case XR_NATIVE_CALLABLE_MEM_FENCE: operation = XR_LIR_MEM_FENCE; break;
    default: operation = XR_LIR_BUFFER_ALLOC; break;
    }
    const XrXirFunction *body = &c->source->functions[index];
    const bool effect = body->result == XR_XIR_UNIT;
    const uint32_t count = body->parameter_count;
    const XrLirInstruction call = {.op=operation,.type=lower_type(c, body->result),
        .operands=arguments,.operand_count=count,.bits=effect ? 0 : id,.source=lower_source(c)};
    const XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,
        .operands=effect ? NULL : &result,.operand_count=effect ? 0u : 1u};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block))) return false;
    for (uint32_t n = 0; n < count; ++n)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, n, &arguments[n]))) return false;
    return lower_build(c, effect ? xr_lir_emit_effect(c->module, block, &call) :
        xr_lir_emit_value(c->module, block, &call, &result)) &&
        (!xr_lir_internal_status_point(operation) ||
            lower_synthetic_status(c, function, &block, call.type, &result, call.source)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_host_function(Lower *c, uint32_t index) {
    uint32_t memory = lower_mem_native(c, index);
    if (memory) return lower_mem_body(c, index, memory);
    uint32_t net = lower_net_native(c, index);
    if (net) return lower_net_body(c, index, net);
    if (lower_crypto_timing_equal(c,index)) return lower_crypto_timing_equal_body(c,c->functions[index]);
    if (lower_crypto_random_bytes(c, index)) return lower_crypto_random_bytes_body(c, c->functions[index]);
    if (xir_strict_utf8_callable(c->source, index)) return lower_strict_utf8_body(c, index);
    uint32_t os_query = lower_os_query(c, index);
    if (os_query == XR_NATIVE_CALLABLE_OS_CPU_COUNT || lower_host_external(c, index)) return true;
    if (os_query) return lower_os_target_body(c, c->functions[index], os_query);

    XrLirOp unicode = lower_unicode_operation(c, index);
    if (unicode != XR_LIR_OP_INVALID) return lower_unicode_body(c, index, unicode);
    uint32_t math = lower_math_native_id(c, index);
    XrLirExternKind math_external = lower_math_external_kind(math);
    if (math_external) return lower_math_external_body(c, c->functions[index], math_external);
    if (math == XR_NATIVE_CALLABLE_MATH_ABS) return lower_math_abs_body(c, c->functions[index]);
    if (math) return lower_math_rounding_body(c, c->functions[index], math);
    uint32_t fields[2] = {0};
    XrNativeHostShape shape = lower_host_abi(c, index, fields);
    XrLirOp operation;
    switch (shape) {
    case XR_NATIVE_HOST_PATH_BOOL: case XR_NATIVE_HOST_PATH_PAIR_BOOL:
        operation = XR_LIR_HOST_PATH_BOOL; break;
    case XR_NATIVE_HOST_FILE_OPEN_WRITE: operation = XR_LIR_HOST_FILE_OPEN_WRITE; break;
    case XR_NATIVE_HOST_FILE_OPEN_READ: case XR_NATIVE_HOST_FILE_STAT: operation = XR_LIR_HOST_PATH_CLASS; break;
    case XR_NATIVE_HOST_FILE_READ: operation = XR_LIR_HOST_FILE_READ; break;
    case XR_NATIVE_HOST_OPTIONAL_STRING_QUERY: operation = XR_LIR_HOST_OPTIONAL_STRING_QUERY; break;
    case XR_NATIVE_HOST_OWNED_STRING_QUERY: operation = XR_LIR_HOST_STRING_QUERY; break;
    case XR_NATIVE_HOST_IDENTITY_QUERY: operation = XR_LIR_HOST_IDENTITY_QUERY; break;
    case XR_NATIVE_HOST_LOAD_AVERAGE: operation = XR_LIR_HOST_LOAD_AVERAGE; break;
    case XR_NATIVE_HOST_PROCESS_EXIT: operation = XR_LIR_HOST_PROCESS_EXIT; break;
    case XR_NATIVE_HOST_PROCESS_SIGNAL: operation = XR_LIR_HOST_PROCESS_SIGNAL; break;
    case XR_NATIVE_HOST_EXEC_SHELL_SPAWN: operation = XR_LIR_HOST_EXEC_SHELL_SPAWN; break;
    case XR_NATIVE_HOST_PROCESS_TRY_WAIT: operation = XR_LIR_HOST_PROCESS_TRY_WAIT; break;
    case XR_NATIVE_HOST_PROCESS_SPAWN: operation = XR_LIR_HOST_PROCESS_SPAWN; break;
    case XR_NATIVE_HOST_ENVIRONMENT_EDIT: operation = XR_LIR_HOST_ENVIRONMENT_EDIT; break;
    case XR_NATIVE_HOST_ENVIRONMENT_SNAPSHOT: operation = XR_LIR_HOST_ENVIRONMENT_SNAPSHOT; break;
    case XR_NATIVE_HOST_CWD_CHANGE: operation = XR_LIR_HOST_CHDIR; break;
    case XR_NATIVE_HOST_FILE_MODE_CHANGE: operation = XR_LIR_HOST_CHMOD; break;
    case XR_NATIVE_HOST_PIPE_OPEN: operation = XR_LIR_HOST_PIPE_OPEN; break;
    case XR_NATIVE_HOST_PIPE_CLOSE: operation = XR_LIR_HOST_PIPE_CLOSE; break;
    case XR_NATIVE_HOST_PIPE_READ: operation = XR_LIR_HOST_PIPE_READ; break;
    case XR_NATIVE_HOST_PIPE_WRITE: operation = XR_LIR_HOST_PIPE_WRITE; break;
    case XR_NATIVE_HOST_TEXT_RESULT: operation = XR_LIR_HOST_TEXT_RESULT; break;
    case XR_NATIVE_HOST_DIRECTORY: operation = XR_LIR_HOST_DIRECTORY; break;
    case XR_NATIVE_HOST_FILE_CLOSE: operation = XR_LIR_HOST_FILE_CLOSE; break;
    case XR_NATIVE_HOST_FILE_STANDARD: operation = XR_LIR_HOST_FILE_STANDARD; break;
    case XR_NATIVE_HOST_FILE_FLUSH: operation = XR_LIR_HOST_FILE_FLUSH; break;
    case XR_NATIVE_HOST_FILE_WRITE_BYTES: case XR_NATIVE_HOST_FILE_WRITE_STRING:
        operation = XR_LIR_HOST_FILE_WRITE; break;
    default: return lower_unsupported(c, "unregistered host leaf");
    }
    uint32_t paths = lower_host_path_count(
        c->source->declarations->functions[index].native_callable, shape);
    const XrXirFunction *body = &c->source->functions[index];
    XrLirFunction function = c->functions[index];
    XrLirBlock block = {0};
    XrLirValue arguments[9] = {{0}}, result = {0};
    XR_CHECK(body->parameter_count <= sizeof(arguments) / sizeof(*arguments),
        "verified host signatures fit the largest fixed host call");
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block))) return false;
    for (uint32_t p = 0; p < body->parameter_count; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, p, &arguments[p]))) return false;
    if (operation == XR_LIR_HOST_PROCESS_EXIT) {
        XrLirInstruction exit = {.op=operation, .type=XR_LIR_UNIT, .operands=arguments, .operand_count=1};
        XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT};
        return lower_build(c, xr_lir_emit_effect(c->module, block, &exit)) &&
            lower_synthetic_status(c, function, &block, XR_LIR_UNIT, NULL, exit.source) &&
            lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
    }
    uint32_t native = c->source->declarations->functions[index].native_callable;
    XrLirInstruction call = {.op=operation, .type=lower_type(c, body->result),
        .operands=arguments, .operand_count=body->parameter_count,
        .bits=native == XR_NATIVE_CALLABLE_OS_EXEC_PIPE_OPEN ? XR_NATIVE_CALLABLE_SYS_PIPE_OPEN : native};
    if (!lower_host_call(c,block,&call,arguments,fields,&paths,&result)) return false;
    if (xr_lir_internal_status_point(operation) &&
        !lower_synthetic_status_projected(c, function, &block, call.type, &result, call.source, arguments, paths))
        return false;
    if (!lower_host_release_paths(c, block, arguments, paths)) return false;
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
    return lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_math_lerp_callable(Lower *c, XrLirFunction function) {
    XrLirBlock block = {0};
    XrLirValue arguments[3] = {{0}}, result = {0};
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block)))
        return false;
    for (uint32_t p = 0; p < 3; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, p, &arguments[p])))
            return false;
    XrLirInstruction call = {.op=XR_LIR_CALL, .type=XR_LIR_F64, .callee=c->math_lerp,
        .operands=arguments, .operand_count=3, .source=lower_source(c)};
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .operands=&result, .operand_count=1};
    return lower_build(c, xr_lir_emit_value(c->module, block, &call, &result)) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_constructor_fields_supported(Lower *c, uint32_t index) {
    const XrXirDeclarations *declarations = c->source->declarations;
    if (!declarations || !declarations->functions) return true;
    const XrXirFunctionIdentity *identity = &declarations->functions[index];
    if (identity->method_kind != XR_XIR_CONSTRUCTOR_FIELDS) return true;
    const XrXirTypes *types = c->source->types;
    const XrXirNominalTable *nominals = types ? types->nominals : NULL;
    XrXirType result = c->source->functions[index].result;
    // Checked constructor stages return Unit when the class has no fields.
    if (result == XR_XIR_UNIT) return true;
    const XrXirTypeNode *tuple = xr_xir_type_node(types, result);
    if (!nominals || !identity->nominal_owner || identity->nominal_owner > nominals->count ||
        !tuple || tuple->kind != XR_XIR_TYPE_TUPLE || (tuple->parameter_count && !tuple->parameters)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked class constructor field signature");
        return false;
    }
    const uint32_t owner = identity->nominal_owner - 1;
    const XrXirNominalIdentity *projected = nominals->identities ? &nominals->identities[owner] : NULL;
    const XrXirNominalDeclaration *declared = nominals->declarations ? &nominals->declarations[owner] : NULL;
    if (projected ? projected->field_count != tuple->parameter_count || (tuple->parameter_count && !projected->fields) :
        !declared || declared->field_count != tuple->parameter_count || (tuple->parameter_count && !declared->fields)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked class constructor field owner");
        return false;
    }
    /* Implicit construction already admits readonly projections of legacy
     * nullable Bool Map slots. The new staged constructor requires const. */
    for (uint32_t field = 0; field < tuple->parameter_count; ++field) {
        const uint32_t flags = projected ? projected->fields[field].flags : declared->fields[field].flags;
        const XrXirTypeNode *type = xr_xir_type_node(types, tuple->parameters[field].type);
        if ((flags & XR_XIR_FIELD_MUTABLE) && type && type->kind == XR_XIR_TYPE_NULLABLE &&
            xr_xir_map_key(types, type->element) == XR_XIR_STRING && xr_xir_map_element(types, type->element) == XR_XIR_BOOL)
            return lower_unsupported(c, "constructor staging for a writable optional Bool Map field");
    }
    return true;
}

static bool lower_parallel_range_body(Lower *c, XrLirFunction function, XrLirOp operation) {
    XrLirValue arguments[7], result;
    XrLirType type = c->module->functions[function.id - 1].result;
    uint32_t count = c->module->functions[function.id - 1].parameter_count;
    if (count > sizeof(arguments) / sizeof(arguments[0]))
        return lower_unsupported(c, "parallel batch physical parameters");
    XrLirBlock block;
    if (!lower_build(c, xr_lir_define_function(c->module, function)) ||
        !lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, function, block))) return false;
    for (uint32_t p = 0; p < count; ++p)
        if (!lower_build(c, xr_lir_function_parameter(c->module, function, p, &arguments[p]))) return false;
    XrLirInstruction batch = {.op=operation, .type=type,
        .operands=arguments, .operand_count=count, .source=lower_source(c)};
    bool value = type != XR_LIR_UNIT;
    XrLirInstruction ret = {.op=XR_LIR_RET, .type=XR_LIR_UNIT,
        .operands=value ? &result : NULL, .operand_count=value ? 1u : 0u};
    if (!lower_build(c, value ? xr_lir_emit_value(c->module, block, &batch, &result) :
            xr_lir_emit_effect(c->module, block, &batch))) return false;
    if (xr_lir_internal_status_point(operation) &&
        !lower_synthetic_status(c, function, &block, type, &result, batch.source)) return false;
    return lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
}

static bool lower_function_body(Lower *c, uint32_t index, bool consuming, XrLirFunction status) {
    c->function = index;
    c->block = 0;
    c->instruction = UINT32_MAX;
    if (!lower_constructor_fields_supported(c, index)) return false;
    if (c->math_lerp.id && index + 1 == c->math_lerp_source)
        return lower_math_lerp_callable(c, c->functions[index]);
    if (lower_package_c_i64(c, index)) return true;
    static const char parallel_range[] = "_runRangeBatch";
    static const char parallel_map[] = "_runMapBatch";
    static const char parallel_map_into[] = "_runMapIntoBatch";
    static const char parallel_reduce[] = "_runReduceBatch";
    static const char plan_limit[] = "_planLaneCount";
    if (xir_parallel_declaration(c->source, index, parallel_range, sizeof(parallel_range) - 1, false))
        return lower_parallel_range_body(c, c->functions[index], XR_LIR_PARALLEL_RANGE);
    if (xir_parallel_declaration(c->source, index, parallel_map, sizeof(parallel_map) - 1, false)) {
        XrLirType element = lower_array_element(c, c->source->functions[index].result);
        if (element != XR_LIR_STRING && !xr_lir_array_holdable(element))
            return lower_unsupported(c, "parallel.map result element type");
        return lower_parallel_range_body(c, c->functions[index], XR_LIR_PARALLEL_MAP);
    }
    if (xir_parallel_declaration(c->source, index, parallel_map_into, sizeof(parallel_map_into) - 1, false)) {
        const XrXirFunction *body = &c->source->functions[index];
        if (body->parameter_count != 5 ||
            !xr_lir_array_holdable(lower_array_element(c, xr_xir_cell_element(c->source->types, body->parameters[4]))))
            return lower_unsupported(c, "parallel.mapInto result element type");
        return lower_parallel_range_body(c, c->functions[index], XR_LIR_PARALLEL_MAP_INTO);
    }
    if (xir_parallel_declaration(c->source, index, parallel_reduce, sizeof(parallel_reduce) - 1, false)) {
        if (!xr_lir_parallel_reduce_type(lower_type(c, c->source->functions[index].result)))
            return lower_unsupported(c, "parallel.reduce accumulator type");
        return lower_parallel_range_body(c, c->functions[index], XR_LIR_PARALLEL_REDUCE);
    }
    if (xir_parallel_declaration(c->source, index, plan_limit, sizeof(plan_limit) - 1, false))
        return lower_parallel_range_body(c, c->functions[index], XR_LIR_PARALLEL_PLAN_LIMIT);
    XrLirOp plan_batch = lower_plan_batch(c, index);
    if (plan_batch != XR_LIR_OP_INVALID)
        return lower_parallel_range_body(c, c->functions[index], plan_batch);
    if (!c->source->functions[index].block_count) return lower_host_function(c, index);
    uint64_t cleanup_path;
    bool counted;
    if (lower_class_guard_cleanup(c, &c->source->functions[index], &cleanup_path, &counted)) {
        if (consuming) return lower_unsupported(c, "consuming Class cleanup receiver");
        XrLirFunction function = c->functions[index];
        XrLirBlock block;
        XrLirValue receiver;
        c->instruction = 0;
        XrLirInstruction clear = {.op=counted ? XR_LIR_CLEANUP_CLASS_READ_RELEASE : XR_LIR_CLEANUP_CLASS_BOOL_CLEAR,
            .type=XR_LIR_UNIT,
            .operands=&receiver,.operand_count=1,.bits=cleanup_path,.source=lower_source(c)};
        XrLirInstruction ret = {.op=XR_LIR_RET,.type=XR_LIR_UNIT,.source=clear.source};
        return lower_build(c, xr_lir_define_function(c->module, function)) &&
            lower_build(c, xr_lir_add_block(c->module, function, NULL, 0, &block)) &&
            lower_build(c, xr_lir_set_entry(c->module, function, block)) &&
            lower_build(c, xr_lir_function_parameter(c->module, function, 0, &receiver)) &&
            lower_build(c, xr_lir_emit_effect(c->module, block, &clear)) &&
            lower_build(c, xr_lir_set_terminator(c->module, block, &ret));
    }
    LowerFunction f = {.owner = c, .source = &c->source->functions[index],
        .function = status.id ? status : consuming ? c->consuming[index] :
            c->fast_twin_body == index + 1 ? c->fast_twins[index] : c->functions[index],
        .consuming = consuming, .managed_append = status.id != 0};
    if (lower_automatic_test_deadline(c, index))
        c->module->functions[f.function.id - 1].test_deadline_guarded = true;
    f.directory_first_tail = lower_directory_tail_frame(c, f.source);
    f.directory_loop = lower_directory_loop(c, f.source);
    const XrXirInstruction *directory_source = f.directory_first_tail ? f.directory_first_tail : f.directory_loop.call;
    if (f.directory_loop.allocation) f.checked_empty_array = f.directory_loop.allocation;
    /* The ordinary constructor in a recovered frame reports its status
     * before cleanup. Directory chains carry a separate close result. */
    else if (!directory_source && !lower_task_recovered(&f))
        f.checked_empty_array = lower_empty_array_site(c, f.source);
    f.local_uses = lower_local_uses(c, f.source);
    bool good = f.local_uses && (!f.directory_loop.unwrap || lower_receive_type(c, f.directory_loop.call->type)) &&
                lower_build(c, xr_lir_define_function(c->module, f.function)) && lower_order(&f) && lower_local_task_owners(&f) &&
                lower_cell_inventory(&f) && lower_lexical_inventory(&f) && lower_string_updates(&f) &&
                lower_liveness(&f) && lower_blocks(&f);
    for (uint32_t p = 0; p < f.source->parameter_count && good; ++p)
        good = lower_build(c, xr_lir_function_parameter(c->module, f.function, p, &f.values[p]));
    if (lower_hidden_state(c, index) && good)
        good = lower_build(c, xr_lir_function_parameter(c->module, f.function,
            f.source->parameter_count, &f.state));
    /* A recovered entry Cell observes the same selected-edge lifetime as
     * a later constructor. Record this before the first failure point. */
    if (good && lower_task_recovered(&f) &&
        (!c->source->declarations->functions[index].cleanup_owner || c->cleanup_landed[index]))
        c->module->functions[f.function.id - 1].recovered = true;
    if (good) good = lower_adopt_formals(&f);
    if (good && directory_source) {
        XrLirInstruction frame = {.op=XR_LIR_HOST_DIRECTORY_FRAME,.type=XR_LIR_UNIT,
            .source=lower_directory_source(c, index, directory_source)};
        good = lower_build(c, xr_lir_emit_effect(c->module, f.blocks[0], &frame));
    }
    if (good && lower_task_recovered(&f)) {
        f.body_blocks = lower_alloc(c, (size_t)f.source->block_count * 2, sizeof(*f.body_blocks));
        good = f.body_blocks != NULL;
    }
    for (uint32_t n = 0; n < f.ordered && good; ++n) {
        uint32_t b = f.order[n];
        XrLirBlock entry = f.blocks[b];
        if (f.body_blocks) f.body_blocks[2 * b] = c->module->functions[f.function.id - 1].block_count + 1;
        good = lower_body(&f, b);
        if (f.body_blocks) f.body_blocks[2 * b + 1] = c->module->functions[f.function.id - 1].block_count + 1;
        if (f.exits) f.exits[b] = f.blocks[b];
        f.blocks[b] = entry;
    }
    if (good) good = lower_view_cleanups_finish(&f);
    if (good) good = lower_frame_cells(&f);
    for (uint32_t b = 0; b < f.source->block_count && good; ++b) {
        if (!f.reachable[b]) continue;
        f.active_entry = f.blocks[b];
        f.cells_retired_at_exit = false;
        if (f.exits && f.exits[b].id) f.blocks[b] = f.exits[b];
        good = lower_terminator(&f, b);
        f.blocks[b] = f.active_entry;
    }
    if (good) good = lower_recovery_handlers_landed(&f);
    if (good && lower_task_recovered(&f)) good = lower_view_failure_cleanups(&f);
    lower_function_free(&f);
    return good;
}
static bool lower_function(Lower *c, uint32_t index) {
    return lower_function_body(c, index, false, (XrLirFunction){0}) &&
        (!c->consumed || !c->consumed[index] || lower_function_body(c, index, true, (XrLirFunction){0}));
}

static bool lower_uncaught_invoke(Lower *c,XrLirFunction wrapper,XrLirBlock *block,
    XrLirInstruction call,XrLirType error) {
    XrLirBlock success={0},failure={0};
    XrLirValue received={0};
    XrLirLiteral metadata={0};
    if (!lower_build(c,xr_lir_add_block(c->module,wrapper,NULL,0,&success)) ||
        !lower_build(c,xr_lir_add_block(c->module,wrapper,&error,1,&failure)) ||
        !lower_build(c,xr_lir_block_parameter(c->module,failure,0,&received)) ||
        !lower_build(c,xr_lir_error_literal(c->module,error,&metadata))) return false;
    call.op=XR_LIR_INVOKE;
    call.edges[0].target=success;
    call.edges[1].target=failure;
    call.edge_count=2;
    XrLirInstruction uncaught={.op=XR_LIR_UNCAUGHT_ERROR,.type=XR_LIR_UNIT,
        .operands=&received,.operand_count=1,.bits=metadata.id};
    if (!lower_build(c,xr_lir_set_terminator(c->module,*block,&call)) ||
        !lower_build(c,xr_lir_set_terminator(c->module,failure,&uncaught))) return false;
    *block=success;
    return true;
}

/* Test sessions execute unit actions. Preserve the uncaught typed result at
 * the action boundary while leaving the file initializer owned by the session. */
static bool lower_test_action(Lower *c, uint32_t selected, XrLirFunction *output) {
    if (!lower_function_error(c, selected)) {
        *output = c->functions[selected];
        return true;
    }
    char name[48];
    int length = snprintf(name, sizeof(name), "$test_error_%u", selected);
    XR_DCHECK(length > 0 && (size_t)length < sizeof(name), "test action name fits");
    XrLirType capability = XR_LIR_STATE;
    bool stateful = lower_hidden_state(c, selected);
    XrLirFunctionSpec spec = {.name = name, .name_length = (size_t)length,
        .parameters = stateful ? &capability : NULL, .parameter_count = stateful,
        .result = XR_LIR_UNIT};
    XrLirFunction wrapper = {0};
    XrLirBlock block = {0};
    XrLirValue state = {0};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, &wrapper)) ||
        !lower_build(c, xr_lir_define_function(c->module, wrapper)) ||
        !lower_build(c, xr_lir_add_block(c->module, wrapper, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, wrapper, block)) ||
        (stateful && !lower_build(c, xr_lir_function_parameter(c->module, wrapper, 0, &state))))
        return false;
    c->module->functions[wrapper.id - 1].test_error_boundary = true;
    XrLirInstruction call = {.type = XR_LIR_UNIT, .callee = c->functions[selected],
        .operands = stateful ? &state : NULL, .operand_count = stateful};
    XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT};
    XrLirType error = lower_function_error_type(c, selected);
    if (!lower_uncaught_invoke(c, wrapper, &block, call, error) ||
        !lower_build(c, xr_lir_set_terminator(c->module, block, &ret)))
        return false;
    *output = wrapper;
    return true;
}

static bool lower_wrapper(Lower *c, uint32_t entry, XrLirFunction *output) {
    const XrXirDeclarations *d = c->source->declarations;
    XrLirType capability = XR_LIR_STATE;
    bool stateful = c->state_layout.slot_count != 0;
    XrLirFunctionSpec spec = {.name = "main", .name_length = 4,
        .parameters = stateful ? &capability : NULL, .parameter_count = stateful ? 1u : 0u,
        .result = entry == UINT32_MAX ? XR_LIR_UNIT : lower_type(c, c->source->functions[entry].result)};
    XrLirFunction wrapper = {0};
    XrLirBlock block = {0};
    XrLirValue result = {0}, state = {0};
    if (!lower_build(c, xr_lir_declare_function(c->module, &spec, &wrapper)) ||
        (stateful && !lower_build(c, xr_lir_set_state_entry(c->module, wrapper))) ||
        !lower_build(c, xr_lir_define_function(c->module, wrapper)) ||
        (c->initializer_errors && !lower_build(c,xr_lir_set_startup_entry(c->module,wrapper,d->module_count))) ||
        !lower_build(c, xr_lir_add_block(c->module, wrapper, NULL, 0, &block)) ||
        !lower_build(c, xr_lir_set_entry(c->module, wrapper, block)) ||
        (stateful && !lower_build(c, xr_lir_function_parameter(c->module, wrapper, 0, &state))))
        return false;
    uint32_t call_count = c->initialization_count + (entry != UINT32_MAX);
    for (uint32_t i = 0; i < call_count; ++i) {
        bool initializer = i < c->initialization_count;
        uint32_t module = initializer ? c->module_order[i] : d->root_module;
        uint32_t selected = initializer ? d->modules[module].initializer : entry;
        if (c->source->functions[selected].parameter_count)
            return lower_unsupported(c, "module execution root parameters");
        XrLirInstruction boundary = {.op = XR_LIR_MODULE_BEGIN, .type = XR_LIR_UNIT,
            .operands = &state, .operand_count = 1, .bits = module};
        if (stateful && initializer &&
            !lower_build(c, xr_lir_emit_effect(c->module, block, &boundary))) return false;
        XrLirInstruction call = {.op = XR_LIR_CALL,
            .type = lower_type(c, c->source->functions[selected].result),
            .callee = c->functions[selected], .operands = &state,
            .operand_count = lower_hidden_state(c, selected)};
        if (initializer && lower_function_error(c,selected)) {
            if (!lower_uncaught_invoke(c,wrapper,&block,call,lower_function_error_type(c, selected))) return false;
        } else if (!lower_build(c, call.type == XR_LIR_UNIT
            ? xr_lir_emit_effect(c->module, block, &call)
            : xr_lir_emit_value(c->module, block, &call, &result))) return false;
        boundary.op = XR_LIR_MODULE_READY;
        if (stateful && initializer &&
            !lower_build(c, xr_lir_emit_effect(c->module, block, &boundary))) return false;
    }
    XrLirInstruction ret = {.op = XR_LIR_RET, .type = XR_LIR_UNIT,
        .operands = spec.result == XR_LIR_UNIT ? NULL : &result,
        .operand_count = spec.result == XR_LIR_UNIT ? 0u : 1u};
    if (!lower_build(c, xr_lir_set_terminator(c->module, block, &ret))) return false;
    *output = wrapper;
    return true;
}

/* Calls end their blocks while callee failure facts are unknown. Once the
 * module is finished, the edges after callees that cannot fail go away so
 * owner elision sees each call's block whole again. *changed reports whether
 * any edge went away. */
enum { LOWER_PRUNE_ROUNDS = 8 };
static bool lower_fail_prune(Lower *c, XrLirFunction *entry, bool *changed) {
    XrLirModule *pruned = NULL;
    XrLirStatus status = xr_lir_fail_prune(c->module, &pruned);
    *changed = pruned != NULL;
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "failure edge pruning failed");
        return false;
    }
    if (!pruned) return true;
    XR_DCHECK(entry->module == c->module, "the entry belongs to the pruned module");
    xr_lir_module_destroy(c->module);
    c->module = pruned;
    entry->module = pruned;
    return true;
}

/* Only inspect a finished module. Elision needs a retained String, Array
 * or Map result, and held chains start at String or Array values. With
 * none of those SSA types both projections would rebuild the same module. */
static bool lower_has_consumable_values(const XrLirModule *module) {
    for (uint32_t i = 0; i < module->function_count; ++i) {
        const XrLirFunctionData *function = &module->functions[i];
        if (function->kind == XR_LIR_FUNCTION_EXTERNAL) continue;
        for (uint32_t v = 0; v < function->value_count; ++v)
            if (xr_lir_consumable_type(function->values[v].type)) return true;
    }
    return false;
}

/* Copy bindings above retain unconditionally and blocks drop every remaining
 * owner. The published module shares one reference wherever a copy or its
 * source would otherwise only be dropped; the entry handle follows it. */
static bool lower_elide(Lower *c, XrLirFunction *entry) {
    XrLirModule *elided = NULL;
    XrLirStatus status = xr_lir_owner_elide(c->module, &elided);
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "owner reference elision failed");
        return false;
    }
    XR_DCHECK(entry->module == c->module, "the entry belongs to the elided module");
    xr_lir_module_destroy(c->module);
    c->module = elided;
    entry->module = elided;
    return true;
}

/* Local Arrays of fixed scalar elements are held between their aliases, so
 * both backends execute element access through one verified view. */
static bool lower_hold(Lower *c, XrLirFunction *entry) {
    XrLirModule *held = NULL;
    XrLirStatus status = xr_lir_array_hold(c->module, &held);
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "held Array projection failed");
        return false;
    }
    XR_DCHECK(entry->module == c->module, "the entry belongs to the held module");
    xr_lir_module_destroy(c->module);
    c->module = held;
    entry->module = held;
    return true;
}

/* Small direct calls expand into their callers, including calls that pass or
 * return managed values. An expansion that does not verify keeps the module
 * as it was: inlining only removes calls, it never decides admission. */
static bool lower_inline(Lower *c, XrLirFunction *entry) {
    XrLirModule *inlined = NULL;
    XrLirStatus status = xr_lir_inline_managed(c->module, &inlined);
    if (status == XR_LIR_OUT_OF_MEMORY) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "call inlining failed");
        return false;
    }
    XR_DCHECK(status == XR_LIR_OK, "managed inlining produces a verified module");
    if (status != XR_LIR_OK || !inlined) return true;
    XR_DCHECK(entry->module == c->module, "the entry belongs to the inlined module");
    xr_lir_module_destroy(c->module);
    c->module = inlined;
    entry->module = inlined;
    return true;
}

/* Repeated pure integer work and held reads inside a block share one result,
 * so both backends execute every equivalent spelling of an expression once. */
static bool lower_number(Lower *c, XrLirFunction *entry) {
    XrLirModule *numbered = NULL;
    XrLirStatus status = xr_lir_value_number(c->module, &numbered);
    if (status != XR_LIR_OK) {
        c->instruction = UINT32_MAX;
        lower_error(c, status, "value numbering failed");
        return false;
    }
    XR_DCHECK(entry->module == c->module, "the entry belongs to the numbered module");
    xr_lir_module_destroy(c->module);
    c->module = numbered;
    entry->module = numbered;
    return true;
}

XR_FUNC void xr_lir_lowered_free(XrLirLowered *result) {
    if (!result)
        return;
    xr_lir_module_destroy(result->module);
    *result = (XrLirLowered) {0};
}
XR_FUNC void xr_lir_lower_failure_free(XrLirLowerFailure *failure) {
    if (!failure)
        return;
    xr_free(failure->owned_path);
    *failure = (XrLirLowerFailure) {0};
}

/* Error payload fields are scalars or Strings: the failure snapshot formats
 * exactly those, so any other field type stays unreported and refused. */
static bool lower_error_field(const Lower *c,XrXirType type) {
    XrLirType lowered=lower_type(c,type);
    return lowered==XR_LIR_STRING || lir_pod_scalar(lowered)<XR_POD_SCALAR_COUNT;
}
static bool lower_error_class(const Lower *c,XrXirType type) {
    if (!xr_xir_type_is_class(c->source->types,type)) return false;
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description = {0};
    if (xr_xir_compile_type_description(context,c->source->types,type,&description) != XR_XIR_OK ||
        !description.instance || description.instance->argument_count ||
        (!description.definition && !description.identity) ||
        (description.definition ? description.definition->native.native_id : description.identity->native.native_id))
        return false;
    for (uint32_t n=0; n<description.field_count; ++n) {
        XrXirFieldDescription field = {0};
        if (xr_xir_compile_description_field(context,&description,n,&field) != XR_XIR_OK || !field.resolved ||
            (!lower_error_field(c,field.type) && !lower_is_fieldless_nominal_enum(c,field.type))) return false;
    }
    return true;
}
static LowerErrorKind lower_error_enum_kind(const Lower *c,XrXirType type) {
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description={0};
    if (xr_xir_compile_type_description(context,c->source->types,type,&description)!=XR_XIR_OK ||
        description.nominal_kind!=XR_XIR_NOMINAL_ENUM || !description.instance ||
        description.instance->argument_count || !description.variant_count) return LOWER_ERROR_OTHER;
    LowerErrorKind kind=LOWER_ERROR_PLAIN;
    for (uint32_t n=0;n<description.field_count;++n) {
        XrXirFieldDescription field={0};
        if (xr_xir_compile_description_field(context,&description,n,&field)!=XR_XIR_OK ||
            !field.resolved || field.type==XR_XIR_UNIT) return LOWER_ERROR_OTHER;
        if (lower_error_field(c,field.type)) continue;
        if (!lower_is_fieldless_nominal_enum(c,field.type) && !lower_error_class(c,field.type))
            return LOWER_ERROR_FIELD;
        kind=LOWER_ERROR_STRUCTURED;
    }
    return kind;
}

static bool lower_is_plain_error_enum(const Lower *c,XrXirType type) {
    return lower_error_enum_kind(c,type)==LOWER_ERROR_PLAIN;
}
static bool lower_is_reportable_error_enum(const Lower *c,XrXirType type) {
    LowerErrorKind kind=lower_error_enum_kind(c,type);
    return kind==LOWER_ERROR_PLAIN || kind==LOWER_ERROR_STRUCTURED;
}

static bool lower_is_fieldless_nominal_enum(const Lower *c,XrXirType type) {
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description={0};
    return xr_xir_compile_type_description(context,c->source->types,type,&description)==XR_XIR_OK &&
        description.nominal_kind==XR_XIR_NOMINAL_ENUM && description.instance &&
        !description.instance->argument_count && description.variant_count && !description.field_count;
}

/* A plain error enum whose payload holds only scalars owns nothing, so it can
 * be built, merged, read and dropped inside an active cleanup scope. */
static bool lower_is_scalar_error_enum(const Lower *c,XrXirType type) {
    if (!lower_is_plain_error_enum(c,type)) return false;
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description={0};
    if (xr_xir_compile_type_description(context,c->source->types,type,&description)!=XR_XIR_OK) return false;
    for (uint32_t n=0;n<description.field_count;++n) {
        XrXirFieldDescription field={0};
        if (xr_xir_compile_description_field(context,&description,n,&field)!=XR_XIR_OK ||
            lir_pod_scalar(lower_type(c,field.type))>=XR_POD_SCALAR_COUNT) return false;
    }
    return true;
}

/* The Checked marker is erased. Its authenticated direct predecessor
 * provides the error bound; ordinary source throws already carry their type. */
static XrXirType lower_initializer_throw_type(const Lower *c,const XrXirFunction *f,uint32_t block,
    const XrXirInstruction *exit) {
    XrXirType type=lower_error_operand(c,f,exit->args[0]);
    if (type!=XR_XIR_ERROR) return type;
    uint32_t first=f->blocks[block].first;
    const XrXirInstruction *marker=&f->instructions[first];
    if (exit->args[0]!=f->parameter_count+first || marker->op!=XR_XIR_INVOKE_ERROR ||
        marker->immediate<0 || (uint64_t)marker->immediate>=f->instruction_count) return XR_XIR_ERROR;
    const XrXirInstruction *origin=&f->instructions[marker->immediate];
    XrXirType delivered=lower_origin_error(c,f,origin);
    return origin->targets[1]==block && delivered!=XR_XIR_UNIT && delivered!=XR_XIR_NEVER ? delivered : XR_XIR_ERROR;
}

static bool lower_record_error_bound(Lower *, XrXirType);

static bool lower_initializer_error_union(Lower *c, const XrXirType *escaping, uint32_t count, XrLirType *error) {
    if (!count) return true;
    XrXirErrorUnion types = {0};
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    XrXirStatus status = xr_xir_compile_error_union(context, c->source->types, escaping, count, &types);
    if (status != XR_XIR_OK) {
        if (status == XR_XIR_OUT_OF_MEMORY) {
            lower_error(c, XR_LIR_OUT_OF_MEMORY, "cannot allocate module initializer error union");
            return false;
        }
        return lower_unsupported(c, "module initializer error boundary");
    }
    if (!types.count) {
        XrXirType member = types.scalar;
        if (!lower_is_reportable_error_enum(c, member))
            return lower_unsupported(c, "module initializer error boundary");
        if (!lower_record_error_bound(c, member) || !lower_receive_type(c, member)) return false;
        *error = lower_type(c, member);
        return true;
    }

    XrLirType *members = lower_alloc(c, types.count, sizeof(*members));
    bool good = members != NULL;
    for (uint32_t n = 0; n < types.count && good; ++n) {
        XrXirType member = types.members[n].type;
        if (!lower_is_reportable_error_enum(c, member)) {
            good = lower_unsupported(c, "module initializer error boundary");
            break;
        }
        good = lower_record_error_bound(c, member) && lower_receive_type(c, member);
        if (good) members[n] = lower_type(c, member);
    }
    /* A propagated explicit error union can be narrower than this boundary.
     * Materialize its carrier so the existing widening rule compares exact members. */
    for (uint32_t n = 0; n < count && good; ++n) {
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, escaping[n]);
        if (node && node->kind == XR_XIR_TYPE_UNION)
            good = lower_record_error_bound(c, escaping[n]) && lower_receive_type(c, escaping[n]);
    }
    if (good) good = lower_build(c, xr_lir_error_union_type(c->module, members, types.count, error));
    xr_free(members);
    xr_compile_resources_free(types.members);
    return good;
}

static bool lower_initializer_bound(Lower *c, uint32_t function, XrLirType *error) {
    const XrXirFunction *f=&c->source->functions[function];
    /* Ordinary initializers need no worklist. Only actual THROW operations
     * can contribute an error to the effective startup ABI. */
    bool throws=false;
    for (uint32_t n=0;n<f->instruction_count && !throws;++n) throws=f->instructions[n].op==XR_XIR_THROW;
    if (!throws || !f->block_count) return true;
    c->function=function;
    if (!lower_timeout_error_types(c,f) || !lower_optional_errors(c,f) || !lower_catch_errors(c,f)) return false;

    uint8_t *seen = lower_alloc(c, f->block_count, 1);
    uint32_t *queue = lower_alloc(c, f->block_count, sizeof(*queue));
    XrXirType *escaping = lower_alloc(c, f->block_count, sizeof(*escaping));
    uint32_t count = 0;
    bool good = seen && queue && escaping;
    if (good) { seen[0]=1; queue[0]=0; }
    c->function=function;
    for (uint32_t read=0,write=1;good && read<write;++read) {
        uint32_t block=queue[read];
        c->block=block;
        c->instruction=UINT32_MAX;
        const XrXirInstruction *term=lower_term(c,f,block);
        if (!term) { good=false; break; }
        c->instruction=f->blocks[block].first + f->blocks[block].count - 1;
        /* An unsupported timeout has no executable continuation. Leave its
         * refusal to ordinary lowering after the earlier storage checks. */
        if (term->op == XR_XIR_TASK_TIMEOUT && !lower_timeout_task(c,f,term)) continue;
        if (term->op == XR_XIR_THROW) escaping[count++] = lower_initializer_throw_type(c, f, block, term);
        for (uint32_t n=0;good && n<lower_edge_count(c,f,term);++n) {
            uint32_t next=term->targets[n];
            if (next>=f->block_count) {
                lower_error(c,XR_LIR_VERIFY_ERROR,"invalid Checked initializer branch");
                good=false;
            } else if (!seen[next]) {
                seen[next]=1;
                queue[write++]=next;
            }
        }
    }
    if (good) good = lower_initializer_error_union(c, escaping, count, error);
    xr_free(escaping);
    xr_free(seen);
    xr_free(queue);
    return good;
}

static bool lower_initializer_errors(Lower *c) {
    const XrXirDeclarations *d=c->source->declarations;
    for (uint32_t n=0;n<c->initialization_count;++n) {
        uint32_t owner=c->module_order[n];
        XrLirType error = XR_LIR_TYPE_INVALID;
        if (!lower_initializer_bound(c, d->modules[owner].initializer, &error)) return false;
        if (!error) continue;
        if (!c->initializer_errors)
            c->initializer_errors=lower_alloc(c,d->module_count,sizeof(*c->initializer_errors));
        if (!c->initializer_errors) return false;
        c->initializer_errors[owner]=error;
    }
    return true;
}

static LowerErrorKind lower_error_kind_record(Lower *c,XrXirType type) {
    uint32_t index=type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (!c->error_types[index]) c->error_types[index]=(uint8_t)lower_error_enum_kind(c,type);
    return (LowerErrorKind)c->error_types[index];
}
static bool lower_record_error_bound(Lower *c,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(c->source->types,type);
    if (!node || (node->kind != XR_XIR_TYPE_NOMINAL && node->kind != XR_XIR_TYPE_UNION)) return true;
    if (!c->error_types) c->error_types=lower_alloc(c,c->source->types->count,1);
    if (!c->error_types) return false;
    uint32_t index=type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (node->kind == XR_XIR_TYPE_NOMINAL) { lower_error_kind_record(c,type); return true; }
    if (c->error_types[index]) return true;
    /* Each member is an error enum in its own right, so it keeps the
     * named identity that reports print. */
    LowerErrorKind kind=node->parameter_count >= 2 && node->parameters ? LOWER_ERROR_UNION : LOWER_ERROR_OTHER;
    for (uint32_t p=0; p<node->parameter_count && kind!=LOWER_ERROR_OTHER; ++p) {
        XrXirType member=node->parameters[p].type;
        const XrXirTypeNode *shape=xr_xir_type_node(c->source->types,member);
        LowerErrorKind part=shape && shape->kind==XR_XIR_TYPE_NOMINAL ? lower_error_kind_record(c,member) :
            LOWER_ERROR_OTHER;
        if (part!=LOWER_ERROR_PLAIN && part!=LOWER_ERROR_STRUCTURED)
            kind=part==LOWER_ERROR_FIELD ? LOWER_ERROR_FIELD : LOWER_ERROR_OTHER;
    }
    c->error_types[index]=(uint8_t)kind;
    return true;
}

static bool lower_timeout_error_types(Lower *c,const XrXirFunction *function) {
    for (uint32_t n=0;n<function->instruction_count;++n) {
        const XrXirInstruction *term = &function->instructions[n];
        if (term->op == XR_XIR_TASK_TIMEOUT && lower_timeout_task(c,function,term) && lower_timeout_typed(c,function,term) &&
            !lower_record_error_bound(c,term->type)) return false;
    }
    return true;
}

static bool lower_error_types(Lower *c) {
    for (uint32_t f=0;f<c->source->function_count;++f) {
        const XrXirFunction *body = &c->source->functions[f];
        if (c->initializer_owner[f] == UINT32_MAX &&
            !lower_record_error_bound(c, body->error_type)) return false;
        /* A dynamic catch can test a type that no callee declares. Record
         * it before any other use interns the same enum as a structural sum. */
        bool dynamic = false;
        for (uint32_t n = 0; !dynamic && n < body->instruction_count; ++n)
            dynamic = body->instructions[n].op == XR_XIR_NULLABLE_UNWRAP && body->instructions[n].type == XR_XIR_ERROR;
        if (!dynamic) continue;
        for (uint32_t n = 0; n < body->instruction_count; ++n) {
            const XrXirInstruction *test = &body->instructions[n];
            if (test->op == XR_XIR_ERROR_IS && !lower_record_error_bound(c, (XrXirType)test->immediate)) return false;
        }
    }
    return true;
}

typedef enum LowerRootKind {
    LOWER_ROOT_PROGRAM,
    LOWER_ROOT_LOCAL,
    LOWER_ROOT_TEST,
    LOWER_ROOT_TEST_PLAN,
    LOWER_ROOT_STDLIB_EXPORT
} LowerRootKind;

static bool lower_test_role(Lower *c, uint32_t function, XrXirTestRole role, bool session, bool automatic_deadline) {
    const XrXirDeclarations *d = c->source->declarations;
    if (function >= c->source->function_count || !d->functions ||
        role < XR_XIR_TEST_ROLE_TEST || role > XR_XIR_TEST_ROLE_AFTER_EACH ||
        d->functions[function].module != d->root_module ||
        d->functions[function].test_role != (uint32_t)role) {
        lower_error(c, XR_LIR_INVALID_ARGUMENT, "expected a root-module @test declaration");
        return false;
    }
    if (role == XR_XIR_TEST_ROLE_SKIP) return true;
    c->function = function;
    const XrXirFunction *test = &c->source->functions[function];
    if (d->functions[function].test_timeout_milliseconds && !automatic_deadline)
        return lower_unsupported(c, "test-role startup with a deadline");
    if (automatic_deadline) {
        XrXirEffect suspend;
        if (!session || role != XR_XIR_TEST_ROLE_TEST ||
            !d->functions[function].test_timeout_milliseconds ||
            xr_xir_compile_specialization_suspend(c->request->closed, function, &suspend) != XR_XIR_OK ||
            suspend != XR_XIR_EFFECT_NONE || !lower_empty_error(test->error_type))
            return lower_unsupported(c, "test deadline outside a synchronous non-throwing action");
    }
    if (test->parameter_count || test->result != XR_XIR_UNIT || !test->block_count ||
        (!lower_empty_error(test->error_type) && (!session || !lower_is_reportable_error_enum(c, test->error_type))))
        return lower_unsupported(c, "test-role startup signature or typed errors");
    return true;
}

static XrLirStatus lower_checked(const XrLirLowerRequest *request, uint32_t selected, LowerRootKind root_kind,
                               XrLirTestBinding *roles, uint32_t role_count, uint32_t math_lerp,
                               XrLirLowered *output, XrLirLowerFailure *failure) {
    if (!request || !request->closed || !request->snapshot || !output || output->module ||
        output->entry.module || output->entry.id || (failure && failure->owned_path))
        return XR_LIR_INVALID_ARGUMENT;
    if (failure)
        *failure = (XrLirLowerFailure) {0};
    Lower c = {.request = request,
               .source = xr_xir_compile_artifact_module(request->closed),
               .failure = failure,
               .math_lerp_source = math_lerp,
               .instruction = UINT32_MAX};
    const XrXirModule *source = c.source;
    if (!source || source->stage != XR_XIR_CHECKED || source->linkage_kind != XR_XIR_PROGRAM ||
        !source->declarations)
        return lower_error(&c, XR_LIR_INVALID_ARGUMENT,
                           "source-backed Closed Checked program required");
    if (math_lerp > source->function_count)
        return lower_error(&c, XR_LIR_INVALID_ARGUMENT, "invalid Closed Math archive binding");
    bool local = root_kind == LOWER_ROOT_LOCAL;
    bool exporting = root_kind == LOWER_ROOT_STDLIB_EXPORT;
    /* Process roots start outside recovery and enter it through panic
     * handlers. Tests, local evaluations, library exports and embedded
     * programs inherit a recovery boundary from their host. */
    c.fast = root_kind == LOWER_ROOT_PROGRAM && request->process_root;
    c.allow_class_calls = !local && !exporting && xir_effect_evidence_is_instance(source);
    const XrXirDeclarations *d = source->declarations;
    c.function = d->modules && d->module_count ? d->modules[0].initializer : d->entry_function;
    if (request->overflow_checks)
        return lower_unsupported(&c, "overflow-checks"), c.status;
    if (!d->module_count || !d->modules || d->root_module >= d->module_count ||
        (local && (d->module_count != 1 || d->root_module != 0 || d->slot_count ||
                   d->modules[0].dependency_count)))
        return lower_unsupported(&c, "module imports, slots or receiving storage"), c.status;
    if (d->entry_function >= source->function_count ||
        d->modules[0].initializer >= source->function_count)
        return lower_error(&c, XR_LIR_VERIFY_ERROR, "invalid Checked program entry");
    uint32_t program_entry = d->entry_function;
    if (root_kind == LOWER_ROOT_TEST) {
        if (!lower_test_role(&c, selected, XR_XIR_TEST_ROLE_TEST, false, false)) return c.status;
        program_entry = selected;
    } else if (root_kind == LOWER_ROOT_TEST_PLAN) {
        if (role_count > source->function_count || (role_count && !roles))
            return lower_error(&c, XR_LIR_INVALID_ARGUMENT, "invalid test role inventory");
        for (uint32_t i = 0; i < role_count; ++i)
            if (!lower_test_role(&c, roles[i].function, roles[i].role, true, roles[i].automatic_deadline)) return c.status;
        c.deadline_roles = roles;
        c.deadline_role_count = role_count;
        c.function = d->modules[0].initializer;
        program_entry = UINT32_MAX;
    }
    if (exporting && (selected >= source->function_count ||
            d->functions[selected].module != d->root_module ||
            !d->functions[selected].exported || d->functions[selected].method_kind != XR_XIR_NON_MEMBER ||
            d->functions[selected].native_callable || d->functions[selected].cleanup_owner ||
            d->functions[selected].capture_owner ||
            (source->generics && source->generics[selected].parameter_count)))
        return lower_unsupported(&c, "standard library export root"), c.status;
    if (!lower_build(&c, xr_lir_module_create(NULL, &c.module))) return c.status;
    /* The export uses the same import authority as a program. There is no
     * module instance to construct or to receive slot references. */
    if (!lower_map_literals(&c) || !lower_modules(&c) ||
        (!exporting && !lower_initializer_errors(&c)) ||
        (local && c.initializer_errors && !lower_unsupported(&c,"typed module startup in local evaluation")) ||
        !lower_error_types(&c) ||
        (!exporting && (!lower_state_layout(&c) || !lower_state_constructors(&c)))) {
        lower_free_error_plans(&c);
        lower_modules_free(&c);
        xr_lir_module_destroy(c.module);
        return c.status;
    }
    c.functions = lower_alloc(&c, source->function_count, sizeof(*c.functions));
    c.active = lower_alloc(&c, source->function_count, 1);
    c.queue = lower_alloc(&c, source->function_count, sizeof(*c.queue));
    bool good = c.functions && c.active && c.queue;
    if (exporting) {
        good = good && lower_mark(&c, selected);
    } else {
        for (uint32_t m = 0; m < c.initialization_count && good; ++m)
            good = lower_mark(&c, d->modules[c.module_order[m]].initializer);
        if (good && program_entry != UINT32_MAX) good = lower_mark(&c, program_entry);
        for (uint32_t i = 0; i < role_count && good; ++i)
            if (roles[i].role != XR_XIR_TEST_ROLE_SKIP)
                good = lower_mark(&c, roles[i].function);
    }
    if (good) good = lower_recovery_plan(&c, c.queue, c.queued);
    for (uint32_t at = 0; at < c.queued && good; ++at)
        good = lower_admit_function(&c, c.queue[at]);
    if (good) good = lower_owned_bindings(&c);
    if (good) good = lower_consumed_inventory(&c);
    if (good && local)
        good = lower_local_pure(&c, selected);
    for (uint32_t s = 0; s < c.state_layout.slot_count; ++s) {
        c.arrays |= c.state_layout.slots[s].payload == XR_LIR_ARRAY;
        c.maps |= c.state_layout.slots[s].payload == XR_LIR_MAP_STRING_I64;
    }
    /* A selected aggregate can receive an inline Array field even when no
     * instruction in the program performs an Array operation. */
    c.arrays |= c.module->inline_array_count != 0;
    if (good && c.views) {
        uint32_t flags = (c.displays ? XR_LIR_SLICE_LIBRARY_DISPLAY : 0) |
            (c.string_appends ? XR_LIR_SLICE_LIBRARY_STRING : 0) |
            (c.ranges ? XR_LIR_SLICE_LIBRARY_RANGE : 0) | (c.maps ? XR_LIR_SLICE_LIBRARY_MAP : 0) |
            (c.strict_utf8 ? XR_LIR_SLICE_LIBRARY_STRICT_UTF8 : 0) |
            (c.lossy_utf8 ? XR_LIR_SLICE_LIBRARY_LOSSY_UTF8 : 0);
        good = lower_build(&c, xr_lir_slice_library_catalog_install(c.module, flags));
    } else if (good && c.maps)
        good = lower_build(&c, xr_lir_map_catalog_install(c.module, c.views, c.arrays, c.displays, c.string_appends, c.ranges));
    else if (good && c.ranges)
        good = lower_build(&c, xr_lir_range_catalog_install(c.module, c.views, c.arrays, c.displays, c.string_appends));
    else if (good && c.string_appends)
        good = lower_build(&c, xr_lir_string_catalog_install(c.module, c.views, c.arrays, c.displays));
    else if (good && c.displays)
        good = lower_build(&c, xr_lir_display_catalog_install(c.module, c.views, c.arrays));
    else if (good && c.arrays)
        good = lower_build(&c, xr_lir_array_catalog_install(c.module));
    if (good && c.state_layout.slot_count)
        good = lower_build(&c, xr_lir_set_state_layout(c.module, &c.state_layout));
    static const char *clock_names[] = {"xrt_clock_realtime_nanos",
        "xrt_clock_process_cpu_nanos", "xrt_clock_monotonic_nanos", "xrt_clock_utc_offset_at"};
    for (uint32_t kind=0; kind<4 && good; ++kind) if (c.clock_kinds & (1u << kind)) {
        const XrLirType seconds = XR_LIR_I64;
        XrLirFunctionSpec spec = {.name=clock_names[kind], .name_length=strlen(clock_names[kind]),
            .parameters=kind == 3 ? &seconds : NULL, .parameter_count=kind == 3 ? 1u : 0u,
            .result=XR_LIR_I64, .kind=XR_LIR_FUNCTION_EXTERNAL,
            .extern_kind=(XrLirExternKind)(XR_LIR_EXTERN_CLOCK_REALTIME + kind)};
        good = lower_build(&c, xr_lir_declare_function(c.module, &spec, &c.clocks[kind]));
    }
    if (good && math_lerp && c.active[math_lerp - 1]) {
        static const char symbol[] = "xray_stdlib_math_lerp";
        static const XrLirType parameters[] = {XR_LIR_F64, XR_LIR_F64, XR_LIR_F64};
        const XrLirFunctionSpec spec = {.name=symbol, .name_length=sizeof(symbol) - 1,
            .parameters=parameters, .parameter_count=3, .result=XR_LIR_F64,
            .kind=XR_LIR_FUNCTION_EXTERNAL, .extern_kind=XR_LIR_EXTERN_STDLIB_MATH_LERP};
        good = lower_build(&c, xr_lir_declare_function(c.module, &spec, &c.math_lerp));
    }
    for (uint32_t f = 0; f < source->function_count && good; ++f)
        if (c.active[f])
            good = lower_declare(&c, f);
    for (uint32_t f = 0; f < source->function_count && good; ++f)
        good = lower_declare_consuming(&c, f);
    if (good && c.fast && c.recovery) {
        uint32_t *roots = lower_alloc(&c, (size_t)c.initialization_count + 1, sizeof(*roots));
        uint32_t root_count = 0;
        good = roots != NULL;
        for (uint32_t m = 0; good && m < c.initialization_count; ++m)
            roots[root_count++] = d->modules[c.module_order[m]].initializer;
        if (good && program_entry != UINT32_MAX) roots[root_count++] = program_entry;
        if (good) good = lower_recovery_twins(&c, roots, root_count);
        xr_free(roots);
    }
    XrLirFunction entry = {0};
    XrLirFunction *test_actions = NULL;
    if (good && role_count) {
        test_actions = lower_alloc(&c, role_count, sizeof(*test_actions));
        good = test_actions != NULL;
        for (uint32_t i = 0; i < role_count && good; ++i)
            if (roles[i].role != XR_XIR_TEST_ROLE_SKIP)
                good = lower_test_action(&c, roles[i].function, &test_actions[i]);
    }
    /* Slice contracts refer to the final function directory. Declare the
     * ordinary entry before receiving them; no source body is executed here. */
    if (good && c.views && !local && !exporting) good = lower_wrapper(&c, program_entry, &entry);
    bool needs_abs = false;
    for (uint32_t f = 0; good && f < source->function_count; ++f) {
        if (!c.active[f]) continue;
        const XrXirFunction *function = &source->functions[f];
        LowerFunction context = {.owner=&c, .source=function};
        uint32_t native_math = lower_math_native_id(&c, f);
        if (native_math == XR_NATIVE_CALLABLE_MATH_ABS) c.math_abs = c.functions[f];
        XrLirExternKind math_kind = lower_math_external_kind(native_math);
        if (math_kind != XR_LIR_EXTERN_NONE) good = lower_math_declare_external(&c, math_kind);
        for (uint32_t i = 0; good && i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (op->op == XR_XIR_CALL_INTRINSIC) {
                uint32_t math = xr_xir_intrinsic_math_id(xr_xir_intrinsic(op->immediate));
                if (math == XR_NATIVE_CALLABLE_MATH_ABS) needs_abs = true;
                else if (math) good = lower_math_declare_external(&c, lower_math_external_kind(math));
            }
            if (!good) break;
            XrXirType optional = lower_nullable_equality_type(&context, op);
            if (optional != XR_XIR_UNIT) good = lower_define_nullable_equality(&c, optional);
        }
    }
    /* Reuse the verified math.abs body when present. A method-only program
     * gets one copy of the same pure body before slice facts are published. */
    if (good && needs_abs && !c.math_abs.id) {
        const XrLirType input = XR_LIR_F64;
        const char name[] = "xrt_intrinsic_f64_abs";
        const XrLirFunctionSpec spec = {.name=name, .name_length=sizeof(name) - 1,
            .parameters=&input, .parameter_count=1, .result=XR_LIR_F64};
        good = lower_build(&c, xr_lir_declare_function(c.module, &spec, &c.math_abs)) &&
            lower_math_abs_body(&c, c.math_abs);
    }
    for (XrXirJsonArm arm = 0; good && arm < XR_XIR_JSON_ARM_COUNT; ++arm)
        if (c.json_scalar_array_element[arm])
            good = lower_define_json_scalar_array(&c, c.json_scalar_array_element[arm], arm);
    for (XrXirJsonArm arm = 0; good && arm < XR_XIR_JSON_ARM_COUNT; ++arm)
        if (c.json_scalar_map_type[arm])
            good = lower_define_json_scalar_map(&c, c.json_scalar_map_type[arm], arm);
    if (good && c.json_branch_encoders) good = lower_define_json_branch_encoders(&c);
    if (good && c.views && c.class_calls) good = lower_prepare_class_dispatch(&c);
    if (good) good = lower_slice_effects(&c);
    for (uint32_t f = 0; f < source->function_count && good; ++f)
        if (c.active[f] && !lower_core_assertion(&c, f))
            good = lower_function(&c, f);
    for (uint32_t f = 0; c.checked_append_targets && good && f < source->function_count; ++f)
        if (c.checked_append_targets[f].id)
            good = lower_function_body(&c, f, false, c.checked_append_targets[f]);
    for (uint32_t f = 0; c.fast_twins && good && f < source->function_count; ++f)
        if (c.fast_twins[f].id) {
            c.fast_twin_body = f + 1;
            good = lower_function_body(&c, f, false, (XrLirFunction){0});
            c.fast_twin_body = 0;
        }
    if (good && (local || exporting))
        entry = c.functions[selected];
    else if (good && !entry.id)
        good = lower_wrapper(&c, program_entry, &entry);
    for (uint32_t id = 0; good && c.fast && id < c.module->function_count; ++id)
        c.module->functions[id].fast = c.module->functions[id].kind == XR_LIR_FUNCTION_DEFINITION &&
            !c.module->functions[id].recovered; /* Includes synthetic class dispatch bodies. */
    if (good) good = lower_recovery_mark(&c);
    if (good)
        good = lower_build(&c, xr_lir_module_finish(c.module, NULL));
    /* A callee's own copies count as failure points until elision removes
     * them, so pruning its callers' edges waits for the next round. A
     * remaining edge only costs a status test. */
    bool pruned = false;
    if (good)
        good = lower_fail_prune(&c, &entry, &pruned);
    bool consumable = good && lower_has_consumable_values(c.module);
    if (consumable)
        good = lower_elide(&c, &entry);
    for (uint32_t round = 0; good && consumable && round < LOWER_PRUNE_ROUNDS; ++round) {
        good = lower_fail_prune(&c, &entry, &pruned);
        if (!good || !pruned) break;
        good = lower_elide(&c, &entry);
    }
    if (good && consumable)
        good = lower_hold(&c, &entry);
    if (good && request->inline_calls)
        good = lower_inline(&c, &entry);
    if (good)
        good = lower_number(&c, &entry);
    XR_DCHECK(!good || c.status == XR_LIR_OK, "only a complete successful module is published");
    if (good && c.status != XR_LIR_OK) good = false;
    if (good) {
        /* String elision retains function ordinals in the new module. */
        for (uint32_t i = 0; i < role_count; ++i)
            roles[i].function = roles[i].role == XR_XIR_TEST_ROLE_SKIP ? UINT32_MAX :
                test_actions[i].id - 1;
        *output = (XrLirLowered) {c.module, entry};
        c.module = NULL;
    }
    xr_free(test_actions);
    xir_compile_view_root_resolver_free(c.pointer_roots);
    xr_lir_module_destroy(c.module);
    xr_free(c.functions);
    xr_free(c.nullable_equal);
    xr_free(c.json_branch_encoders);
    xr_free(c.checked_append_targets);
    if (c.consumed) {
        for (uint32_t f = 0; f < source->function_count; ++f) xr_free(c.consumed[f]);
        xr_free(c.consumed);
    }
    xr_free(c.consuming);
    xr_free(c.closure_types);
    if (c.byte_lengths) {
        for (uint32_t f = 0; f < source->function_count; ++f) xr_free(c.byte_lengths[f]);
        xr_free(c.byte_lengths);
    }
    lower_free_error_plans(&c);
    xr_free(c.cleanup_leaves);
    if (c.owned_bindings) {
        for (uint32_t f = 0; f < source->function_count; ++f) xr_free(c.owned_bindings[f]);
        xr_free(c.owned_bindings);
    }
    xr_free(c.active);
    xr_free(c.recovered);
    xr_free(c.rooted);
    xr_free(c.cleanup_landed);
    xr_free(c.fast_twins);
    xr_free(c.queue);
    lower_modules_free(&c);
    return good ? XR_LIR_OK : (c.status == XR_LIR_OK ? XR_LIR_VERIFY_ERROR : c.status);
}

XR_FUNC XrLirStatus xr_lir_lower_program_checked(const XrLirLowerRequest *request,
                                                 XrLirLowered *output, XrLirLowerFailure *failure) {
    return xr_lir_lower_program_with_archive(request, 0, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_program_with_archive(const XrLirLowerRequest *request,
    uint32_t math_lerp, XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, 0, LOWER_ROOT_PROGRAM, NULL, 0, math_lerp, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_test_checked(const XrLirLowerRequest *request, uint32_t selected,
                                              XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, selected, LOWER_ROOT_TEST, NULL, 0, 0, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_test_plan_checked(const XrLirLowerRequest *request,
    XrLirTestBinding *roles, uint32_t count, XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, 0, LOWER_ROOT_TEST_PLAN, roles, count, 0, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_local_checked(const XrLirLowerRequest *request, uint32_t selected,
                                               XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, selected, LOWER_ROOT_LOCAL, NULL, 0, 0, output, failure);
}

XR_FUNC XrLirStatus xr_lir_lower_stdlib_export_checked(const XrLirLowerRequest *request,
    uint32_t selected, XrLirLowered *output, XrLirLowerFailure *failure) {
    return lower_checked(request, selected, LOWER_ROOT_STDLIB_EXPORT, NULL, 0, 0, output, failure);
}
