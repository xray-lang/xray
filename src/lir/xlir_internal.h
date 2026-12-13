/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_internal.h - Module-owned construction storage
 *
 * KEY CONCEPT:
 *   Local indices survive vector growth. Pointers to vector elements are
 *   temporary implementation details and never construction handles.
 */
#ifndef XLIR_INTERNAL_H
#define XLIR_INTERNAL_H
#include "xlir_builder.h"
#include "xlir_state.h"
#include "xlir_array.h"
#include "xlir_types.h"
#include "xlir_view.h"
#include "xlir_display.h"
#include "xlir_callable.h"
#include "xlir_cell.h"
#include "xlir_string.h"
#include "xlir_range.h"
#include "xlir_map.h"
#include "xlir_ownership.h"
#include "xlir_callable_facts.h"
#include "xlir_slice_facts.h"

enum { XR_LIR_ARRAY_VALUE_FAMILIES = 5, XR_LIR_ARRAY_TASK_FAMILIES = 3,
    XR_LIR_ARRAY_FAMILY_COUNT = XR_LIR_ARRAY_VALUE_FAMILIES + XR_LIR_ARRAY_TASK_FAMILIES + 3 };
/* One row per family for NEW..REPEAT, SET/PUSH, DISPLAY, CAPACITY/RESERVE and
 * WITH_CAPACITY, plus the U8 COPY_STRING_BYTES, RANDOM_BYTES, APPEND_BYTES and REPEAT_BYTES rows. */
enum { XR_LIR_ARRAY_CATALOG_COUNT = XR_LIR_ARRAY_VALUE_FAMILIES * (XR_LIR_ARRAY_OP_RESERVE + 3) + 4 };

static inline bool xr_lir_writable_class_array_element_supported(XrLirType element) {
    return element == XR_LIR_I64 || element == XR_LIR_U8 || element == XR_LIR_F64 || element == XR_LIR_STRING;
}

static inline bool xr_lir_readonly_class_array_element(XrLirType element) {
    return element == XR_LIR_I1;
}

static inline bool xr_lir_class_array_field_supported(XrLirType element, bool writable) {
    return xr_lir_writable_class_array_element_supported(element) ||
        (!writable && xr_lir_readonly_class_array_element(element));
}

typedef struct XrLirValueData {
    XrLirType type;
    uint32_t block, instruction;
    bool parameter;
    XrLirStateReference state_reference;
    XrLirType array_element;
    bool held; /* An Array on a held chain: a hold result or a held block parameter. */
} XrLirValueData;
typedef struct XrLirInstructionData {
    XrLirInstructionView view;
} XrLirInstructionData;
typedef struct XrLirCleanupBlock {
    uint32_t frontier, registration;
    uint32_t *captures, capture_count;
} XrLirCleanupBlock;
typedef struct XrLirBlockData {
    uint32_t *parameters;
    uint32_t parameter_count;
    XrLirInstructionData *instructions;
    uint32_t instruction_count, instruction_capacity;
    bool terminated;
    XrLirCleanupBlock *cleanup;
} XrLirBlockData;

static inline bool xr_lir_function_exit(XrLirOp op) {
    return op == XR_LIR_RET || op == XR_LIR_RETURN_ERROR;
}

/* The release that retires an owner of this type on a failure landing, or
 * XR_LIR_OP_INVALID when no single release does. Lowering and inlining build
 * landings from the same set. */
static inline XrLirOp xr_lir_internal_failure_release(const XrLirModule *m, XrLirType type) {
    if (type == XR_LIR_STRING) return XR_LIR_STRING_DROP;
    if (type == XR_LIR_SET_I64) return XR_LIR_SET_DROP;
    if (xr_lir_map_element(type)) return XR_LIR_MAP_DROP;
    if (xr_lir_channel_endpoint(type) || xr_lir_iterator_handle(type) || xr_lir_channel_pair(m, type) ||
        xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type))
        return XR_LIR_VALUE_DROP;
    /* A constructed value retires through its value image like any drop. */
    if (type >= XR_LIR_TYPE_COUNT && xr_lir_block_owner_type(m, type)) return XR_LIR_VALUE_DROP;
    return XR_LIR_OP_INVALID;
}

/* sink_first aliases the aligned tail of the one may_repeat allocation and
 * exists only for functions with physical cleanup candidates. */
typedef struct XrLirBlockConstructionFacts {
    uint8_t *may_repeat;
    uint32_t *sink_first;
    uint32_t count;
} XrLirBlockConstructionFacts;
typedef struct XrLirFunctionData {
    char *name;
    size_t name_length;
    XrLirType *parameter_types;
    XrLirType *task_parameter_errors;
    uint32_t *parameters;
    uint32_t parameter_count;
    XrLirType result;
    XrLirType array_result;
    XrLirType error;
    uint32_t initializer_module;
    uint32_t cleanup_owner, cleanup_registration;
    bool has_cleanups, strict_utf8, test_error_boundary, test_deadline_guarded, field_ref_target;
    XrLirClosureTarget closure;
    XrLirFunctionCallableParameter *callable_parameters;
    uint32_t callable_parameter_count;
    uint32_t *consumed_parameters;
    uint32_t consumed_parameter_count;
    XrLirFunctionKind kind;
    XrLirExternKind extern_kind;
    bool defined, package_main_only, package_pinned, package_blocks;
    bool cannot_fail; /* Declared summary. */
    bool may_fail; /* Verified fact, published with the finished module. */
    bool fast; /* Runs only outside every recovery boundary. */
    bool recovered; /* A panic handler of this module can be active while it runs. */
    bool rooted; /* Recovered, and entered only outside every recovery boundary. */
    XrLirType generator;
    uint32_t entry;
    XrLirBlockData *blocks;
    uint32_t block_count, block_capacity;
    XrLirValueData *values;
    uint32_t value_count, value_capacity;
    uint32_t scope_count;
    uint8_t *block_multiplicity; /* Owned only after complete immutable admission. */
    uint32_t *block_cleanup_rank; /* Borrowed aligned tail of block_multiplicity. */
    uint32_t block_multiplicity_count;
    /* Span of the source worker name within the owned symbol. */
    uint32_t task_name_offset, task_name_length;
} XrLirFunctionData;
typedef struct XrLirLiteralData {
    uint8_t *bytes;
    size_t length;
} XrLirLiteralData;
XrLirStatus xr_lir_error_literal(XrLirModule *, XrLirType, XrLirLiteral *);
bool xr_lir_error_literal_matches(const XrLirModule *, XrLirType, uint32_t literal);
typedef struct XrLirTypeData {
    XrLirTypeView shape;
    uint32_t inline_array_ordinal;
    XrLirTypeLayout layout;
    XrLirCallableType callable;
    XrLirType cell_element; /* Array element for a shaped Cell or Nullable payload. */
    XrLirType class_parent;
    const XrLirRecordField *fields;
    const XrLirSumVariant *variants;
    uint32_t variant_count;
    bool needs_inline_capacity; /* Install the exact reader only for a queried row. */
    XrLirRecordIdentity record;
    uint32_t *record_names, record_name_capacity;
    uint32_t inline_array_operations[XR_LIR_ARRAY_OP_PUSH + 1];
    bool inline_display;
    bool error_sendable; /* Checked proved Sendable for every variant. */
    bool class_payload_only; /* A row with fields admitted only in class payloads. */
    bool local_channel; /* An owned path reaches a channel with local-only endpoints. */
    bool callback_arm; /* At least one variant stores a persistent closure. */
} XrLirTypeData;
/* The inline catalog stores NEW through PUSH and a single capacity reader.
 * Repeat and display have no slot in this compact index. */
static inline uint32_t xr_lir_inline_array_slot(XrLirArrayOperation operation) {
    return operation == XR_LIR_ARRAY_OP_CAPACITY ? XR_LIR_ARRAY_OP_PUSH : (uint32_t)operation - 1;
}
struct XrLirModule {
    XrLirTypeData *types;
    uint32_t type_count, type_capacity;
    uint32_t *type_index, type_index_capacity;
    XrLirLiteralData *literals;
    uint32_t literal_count, literal_capacity;
    XrLirMapLiteral *map_literals;
    uint32_t map_literal_count,map_literal_capacity;
    XrLirFunctionData *functions;
    uint32_t function_count, function_capacity;
    XrLirIntrinsic *intrinsics;
    uint32_t intrinsic_count;
    XrLirArrayIntrinsic *array_intrinsics;
    uint32_t inline_array_count;
    uint32_t array_operations[XR_LIR_ARRAY_FAMILY_COUNT][XR_LIR_ARRAY_OP_TASK_ALL_I64];
    uint32_t array_ref_operations[XR_LIR_ARRAY_FAMILY_COUNT][2];
    uint32_t array_ref_random_bytes, array_u8_timing_equal, array_u8_append_bytes, array_u8_repeat_bytes;
    bool needs_array_timing_equal;
    bool needs_bool_array, needs_rune_array, needs_u32_array;
    bool task_array_families[XR_LIR_ARRAY_TASK_FAMILIES];
    XrLirStatus failure;
    XrLirDiagnostic failure_diagnostic;
    char *failure_path;
    bool finished;
    XrLirStateLayout state_layout;
    uint32_t state_entry;
    uint32_t startup_entry, startup_module_count;
    bool state_layout_set;
    XrLirCallableFacts *callable_facts;
    XrLirSliceFacts *slice_facts;
};

/* These body operations report failure to the task group and immediately
 * transfer to its join. No endpoint result exists on the abrupt path. */
static inline bool xr_lir_scope_channel_point(const XrLirInstructionView *v) {
    return v->op == XR_LIR_CHANNEL_SEND || (v->op == XR_LIR_STATE_READ && xr_lir_channel_endpoint(v->type));
}

/* The task group block B of FUNCTION runs inside, or 0. A verified
 * frontier's registering branch identifies its private capability; the
 * normal cleanup successor shares the role, but has already consumed it. */
static inline uint32_t xr_lir_internal_block_group(const XrLirModule *m, uint32_t function, uint32_t b) {
    const XrLirFunctionData *f = &m->functions[function - 1];
    const XrLirBlockData *block = &f->blocks[b];
    if (!block->cleanup || !block->cleanup->frontier) return 0;
    const XrLirInstructionView *first = &block->instructions[0].view;
    if (first->op == XR_LIR_CALL && first->callee == block->cleanup->frontier) return 0;
    if (first->op == XR_LIR_SCOPE_OPEN_STATUS || first->op == XR_LIR_SCOPE_DRAIN_SLEEP ||
        first->op == XR_LIR_SCOPE_DRAIN_SUBMIT || first->op == XR_LIR_SCOPE_DRAIN_PENDING ||
        first->op == XR_LIR_SCOPE_CAPTURE_DRAINED || first->op == XR_LIR_SCOPE_FINISH_OK) return 0;
    const XrLirFunctionData *helper = &m->functions[block->cleanup->frontier - 1];
    if (helper->cleanup_owner != function || !helper->cleanup_registration) return 0;
    const XrLirBlockData *origin = &f->blocks[helper->cleanup_registration - 1];
    const XrLirInstructionView *branch = &origin->instructions[origin->instruction_count - 1].view;
    if (branch->op != XR_LIR_BR) return 0;
    const XrLirInstructionView *begin = &f->blocks[branch->edges[0].target - 1].instructions[0].view;
    return begin->op == XR_LIR_SCOPE_BEGIN ? begin->result : 0;
}

/* Only the source Lower or a verified rebuild supplies this static role and
 * the actual SSA captures from its registration point. */
XR_FUNC bool xr_lir_internal_pipe_closer(const XrLirFunctionData *);
XR_FUNC XrLirStatus xr_lir_internal_cleanup_block(XrLirModule *, XrLirBlock, uint32_t frontier,
    uint32_t registration, const XrLirValue *captures, uint32_t count);

/* Only Lower receives these numeric contracts from the exact completed Source
 * artifact. Rebuilding copies them with actual function relocation; neither
 * backend supplies summaries or treats absent terms as an empty WRITE set. */
XR_FUNC XrLirStatus xr_lir_internal_slice_effects_set(XrLirModule *, XrLirSliceFactsView);
XR_FUNC XrLirStatus xr_lir_internal_slice_effects_copy(XrLirModule *, const XrLirModule *,
    const XrLirFunction *functions, uint32_t count);
XR_FUNC XrLirStatus xr_lir_internal_slice_function_fact(const XrLirModule *, uint32_t,
    XrLirSliceFunctionFact *);

XR_FUNC bool xr_lir_internal_slice_intrinsic_valid(const XrLirModule *, const XrLirIntrinsic *);
/* The receiving catalog exists before function construction. This borrowed
 * entry stays with its module; copy the needed signature fields before emit. */
XR_FUNC const XrLirIntrinsic *xr_lir_internal_slice_intrinsic(const XrLirModule *, uint32_t);
/* Insert a fully resolved non-reading cleanup after ordinary SSA construction.
 * The standard emitter owns its source and validates its target; this helper
 * preserves all existing definitions while restoring the intended position. */
XR_FUNC XrLirStatus xr_lir_internal_slice_cleanup_insert(XrLirModule *, XrLirBlock,
    uint32_t ordinal, XrLirValue target, const XrLirSource *);
typedef struct XrLirSliceCleanupInsertion {
    XrLirBlock block;
    uint32_t ordinal;
    XrLirValue target;
    XrLirSource source;
    /* Zero retains the local keeper cleanup. Formal cleanup is a distinct
     * resource effect with no physical keeper or ordinary operand read. */
    bool formal;
} XrLirSliceCleanupInsertion;
/* Input positions refer to the unchanged body and are ordered within each
 * block. Each block is merged once after the normal emitter owns its effects. */
XR_FUNC XrLirStatus xr_lir_internal_slice_cleanup_batch(XrLirModule *, XrLirFunction,
    const XrLirSliceCleanupInsertion *, size_t count);
XR_FUNC bool xr_lir_internal_slice_type(const XrLirModule *, XrLirType);

/* Operand validation may reach a later block before its shape is checked. */
XR_FUNC bool xr_lir_fieldless_error(const XrLirModule *, XrLirType, uint32_t *variants);
XR_FUNC XrLirStatus xr_lir_internal_task_result_type(XrLirModule *, XrLirType error,
    const XrLirRecordField *, uint32_t field_count, const XrLirSumVariant *, XrLirType *);
XR_FUNC XrLirType xr_lir_internal_task_result_error(const XrLirModule *, XrLirType);
XR_FUNC XrLirType xr_lir_internal_task_error_projection(const XrLirModule *, const XrLirFunctionData *, uint32_t);
XR_FUNC bool xr_lir_prelude_timeout(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_timeout_union(const XrLirModule *, XrLirType, uint32_t *business_arm);
XR_FUNC bool xr_lir_typed_timeout_shape(const XrLirModule *, const XrLirFunctionData *,
    const XrLirInstructionView *, uint32_t *business_arm);

/* An operation that can park the current physical activation by itself. */
static inline bool xr_lir_internal_suspend_point(XrLirOp op) {
    return op == XR_LIR_TASK_YIELD || op == XR_LIR_SCOPE_JOIN || op == XR_LIR_NET_RESOLVE || op == XR_LIR_NET_CONNECT ||
        op == XR_LIR_NET_ACCEPT || op == XR_LIR_NET_TLS_HANDSHAKE || op == XR_LIR_NET_TLS_READ_OWNED ||
        op == XR_LIR_NET_TCP_READ_OWNED || op == XR_LIR_NET_STREAM_READ_OWNED || op == XR_LIR_NET_WRITE || op == XR_LIR_NET_UDP_SEND ||
        op == XR_LIR_NET_READ_INTO ||
        op == XR_LIR_HOST_PIPE_READ || op == XR_LIR_HOST_PIPE_WRITE || op == XR_LIR_CHECKED_PIPE_READ ||
        op == XR_LIR_CHECKED_PROCESS_WAIT ||
        op == XR_LIR_HOST_ONCE_ACQUIRE || op == XR_LIR_GENERATOR_YIELD || xr_lir_channel_wait_guard(op) || op == XR_LIR_CHANNEL_SEND ||
        op == XR_LIR_CHANNEL_RECV || op == XR_LIR_CHECKED_STRING_RECV ||
        op == XR_LIR_CHANNEL_RECV_OR || op == XR_LIR_CHANNEL_SEND_TIMEOUT ||
        op == XR_LIR_CHANNEL_RECV_TIMEOUT || op == XR_LIR_SLEEP_GUARD || op == XR_LIR_SLEEP ||
        op == XR_LIR_CHANNEL_SELECT || op == XR_LIR_TASK_AWAIT || op == XR_LIR_TASK_WAIT_RESULT ||
        op == XR_LIR_TASK_AWAIT_DISCARD_GUARD || xr_lir_task_timeout(op) || op == XR_LIR_SCOPE_DRAIN_SLEEP ||
        op == XR_LIR_SCOPE_JOIN_CHECK || op == XR_LIR_SCOPE_DRAIN_SUBMIT || op == XR_LIR_SCOPE_AWAIT_UNIT ||
        op == XR_LIR_SCOPE_AWAIT_RESULT || op == XR_LIR_SCOPE_DRAIN_PENDING;
}

static inline const XrLirInstructionView *xr_lir_internal_value_definition(
    const XrLirFunctionData *f, uint32_t id) {
    if (!f || !id || id > f->value_count || f->value_count > f->value_capacity ||
        !f->values || !f->blocks || f->block_count > f->block_capacity)
        return NULL;
    const XrLirValueData *value = &f->values[id - 1];
    if (value->parameter || !value->block || value->block > f->block_count)
        return NULL;
    const XrLirBlockData *block = &f->blocks[value->block - 1];
    if (!block->instructions || block->instruction_count > block->instruction_capacity ||
        value->instruction >= block->instruction_count)
        return NULL;
    const XrLirInstructionView *definition = &block->instructions[value->instruction].view;
    return definition->result == id ? definition : NULL;
}
/* Zero means the spawn uses the ordinary untracked handle representation.
 * The adjacent effect authenticates the numbered local owner slot. */
static inline uint32_t xr_lir_internal_task_owner_slot(const XrLirFunctionData *f, uint32_t id) {
    const XrLirInstructionView *spawn = xr_lir_internal_value_definition(f, id);
    if (!spawn || spawn->op != XR_LIR_GO) return 0;
    const XrLirValueData *value = &f->values[id - 1];
    const XrLirBlockData *block = &f->blocks[value->block - 1];
    if (value->instruction + 1 >= block->instruction_count) return 0;
    const XrLirInstructionView *track = &block->instructions[value->instruction + 1].view;
    return track->op == XR_LIR_TASK_TRACK && track->operand_count == 1 && track->operands &&
        track->operands[0] == id && track->bits < XR_LIR_TASK_OWNER_MAX ? (uint32_t)track->bits + 1 : 0;
}
/* Late String bindings and recovered entry bindings use selected-path
 * retirement. An entry binding without recovery has frame lifetime. */
static inline bool xr_lir_late_string_cell(const XrLirFunctionData *f, const XrLirValueData *value) {
    return value->type == XR_LIR_STRING_CELL && value->block && (f->recovered || value->block != f->entry);
}
/* A task parameter borrows its caller's owner, or the spawn arguments that
 * retain the handle for a worker, for the whole activation. */
static inline bool xr_lir_internal_task_borrowed(const XrLirValueData *value) {
    return value->parameter && !value->block && xr_lir_task_handle(value->type);
}
static inline XrLirType xr_lir_internal_task_parameter_error(const XrLirFunctionData *f, uint32_t p) {
    return f->task_parameter_errors ? f->task_parameter_errors[p] : XR_LIR_TYPE_INVALID;
}
static inline bool xr_lir_internal_task_parameters_valid(const XrLirModule *m,
    const XrLirType *types, const XrLirType *errors, uint32_t count, bool direct) {
    if (!errors) return true;
    if (!direct) return false;
    bool typed = false;
    for (uint32_t p = 0; p < count; ++p) {
        if (!errors[p]) continue;
        if (types[p] != XR_LIR_TASK_I64 || !xr_lir_fieldless_error(m, errors[p], NULL)) return false;
        typed = true;
    }
    return typed;
}
/* A local go names its worker. A borrowed formal carries the exact error
 * checked at every direct call to its function. */
static inline XrLirType xr_lir_internal_task_error(const XrLirModule *m,
    const XrLirFunctionData *f, uint32_t handle) {
    if (handle && handle <= f->value_count && xr_lir_internal_task_borrowed(&f->values[handle - 1]))
        return xr_lir_internal_task_parameter_error(f, f->values[handle - 1].instruction);
    const XrLirInstructionView *spawn = xr_lir_internal_value_definition(f, handle);
    if (!m || !spawn || (spawn->op != XR_LIR_GO && spawn->op != XR_LIR_SCOPED_GO) ||
        !spawn->callee || spawn->callee > m->function_count) return XR_LIR_TYPE_INVALID;
    return m->functions[spawn->callee - 1].error;
}
/* The business error members of a lexical group may return: zero when none
 * may throw, UINT32_MAX when members disagree. The join reports it. */
static inline XrLirType xr_lir_internal_scope_error(const XrLirModule *m,
    const XrLirFunctionData *f, uint32_t group) {
    XrLirType error = XR_LIR_TYPE_INVALID;
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            if (v->op != XR_LIR_SCOPED_GO || !v->operand_count || v->operands[0] != group) continue;
            if (!v->callee || v->callee > m->function_count) return UINT32_MAX;
            XrLirType member = m->functions[v->callee - 1].error;
            if (!member) continue;
            if (error && error != member) return UINT32_MAX;
            error = member;
        }
    return error;
}
/* Constant branches have one executable edge. Return UINT32_MAX for
 * terminators whose successor is not known from the verified instruction. */
static inline uint32_t xr_lir_internal_known_edge(const XrLirFunctionData *f,
    const XrLirInstructionView *term) {
    if (term->op == XR_LIR_BR) return 0;
    if (term->op != XR_LIR_CONDBR) return UINT32_MAX;
    const XrLirInstructionView *test = xr_lir_internal_value_definition(f, term->operands[0]);
    if (!test || test->op != XR_LIR_CONST || test->type != XR_LIR_I1 || test->bits > 1) return UINT32_MAX;
    return test->bits ? 0 : 1;
}

/* A forwarding block may define scalar constants, but does no work whose
 * result or observable behavior can change between iterations. The caller
 * must separately prove the behavior of every argument on its selected edge. */
static inline uint32_t xr_lir_internal_forward_edge(const XrLirFunctionData *f, const XrLirBlockData *block) {
    const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
    uint32_t selected = xr_lir_internal_known_edge(f, term);
    if (selected == UINT32_MAX) return selected;
    for (uint32_t n = 0; n + 1 < block->instruction_count; ++n) {
        const XrLirInstructionView *op = &block->instructions[n].view;
        if (op->op != XR_LIR_CONST || (op->type != XR_LIR_I64 && op->type != XR_LIR_I1)) return UINT32_MAX;
    }
    return selected;
}

/* Return the signed strict order implied by a selected conditional edge.
 * This describes operand identities only. It does not prove a recurrence or
 * grant permission to skip any of the original control flow. */
static inline const XrLirInstructionView *xr_lir_internal_branch_i64_lt(
    const XrLirFunctionData *f, const XrLirInstructionView *branch, uint32_t edge, uint32_t order[2]) {
    if (branch->op != XR_LIR_CONDBR || branch->operand_count != 1 || branch->edge_count != 2 || edge >= 2)
        return NULL;
    const XrLirInstructionView *compare;
    uint32_t condition = branch->operands[0], left, right, block = 0;
    for (;;) {
        compare = xr_lir_internal_value_definition(f, condition);
        if (!compare || compare->op != XR_LIR_ICMP || compare->type != XR_LIR_I1 || compare->operand_count != 2)
            return NULL;
        uint32_t current_block = f->values[condition - 1].block;
        if (block && block != current_block) return NULL;
        block = current_block;
        left = compare->operands[0]; right = compare->operands[1];
        if (!left || left > f->value_count || !right || right > f->value_count) return NULL;
        XrLirType type = f->values[left - 1].type;
        if (type != f->values[right - 1].type) return NULL;
        if (type == XR_LIR_I64) break;
        /* An equality of a boolean and a known bit only changes the polarity
         * of its SSA operand. Admission already proves acyclic definitions. */
        if (type != XR_LIR_I1 || (compare->predicate != XR_LIR_EQ && compare->predicate != XR_LIR_NE)) return NULL;
        const XrLirInstructionView *bit = xr_lir_internal_value_definition(f, right);
        condition = left;
        if (!bit || bit->op != XR_LIR_CONST) {
            bit = xr_lir_internal_value_definition(f, left);
            condition = right;
        }
        if (!bit || bit->op != XR_LIR_CONST || bit->type != XR_LIR_I1 || bit->bits > 1) return NULL;
        edge ^= (compare->predicate == XR_LIR_EQ) != (bit->bits != 0);
    }
    if (compare->predicate == (edge ? XR_LIR_GE : XR_LIR_LT)) {
        order[0] = left;
        order[1] = right;
    } else if (compare->predicate == (edge ? XR_LIR_LE : XR_LIR_GT)) {
        order[0] = right;
        order[1] = left;
    } else return NULL;
    return compare;
}
static inline const XrLirTypeData *xr_lir_internal_constructed_data(const XrLirModule *m, XrLirType type) {
    if (!m || type < XR_LIR_TYPE_COUNT || !m->types || m->type_count > m->type_capacity ||
        type - XR_LIR_TYPE_COUNT >= m->type_count) return NULL;
    return &m->types[type - XR_LIR_TYPE_COUNT];
}
static inline bool xr_lir_internal_local_channel_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data ? data->local_channel : xr_lir_channel_byte_array_endpoint(type);
}
XR_FUNC bool xr_lir_internal_state_byte_sender_array(const XrLirModule *, XrLirType element, bool mutable);
XR_FUNC bool xr_lir_internal_type_valid(const XrLirModule *, XrLirType type, bool unit);
XR_FUNC bool xr_lir_internal_types_valid(const XrLirModule *);
static inline bool xr_lir_internal_optional_i64_field(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    return xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
}
static inline bool xr_lir_internal_state_group_leaf(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_I64 || type == XR_LIR_I1 || type == XR_LIR_F64 ||
        xr_lir_internal_optional_i64_field(m, type);
}
XR_FUNC XrLirStatus xr_lir_internal_recursive_array_sum(XrLirModule *, const XrLirRecordIdentity *,
    XrLirRecordField *, uint32_t field_count, const XrLirSumVariant *, uint32_t variant_count, XrLirType *);
XR_FUNC bool xr_lir_recursive_array_sum_type(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_state_owned_sum(const XrLirModule *, XrLirType);
XR_FUNC uint32_t xr_lir_internal_enum_tag_count(const XrLirModule *, XrLirType);
XR_FUNC XrLirStatus xr_lir_internal_payloadless_enum_type(XrLirModule *, const XrLirRecordIdentity *,
    const XrLirSumVariant *, uint32_t variant_count, XrLirType *);
XR_FUNC XrLirStatus xr_lir_internal_json_scalar_type(XrLirModule *, XrLirType *);
XR_FUNC bool xr_lir_class_enum_payload(const XrLirModule *, XrLirType);
static inline bool xr_lir_class_optional_enum(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && data->shape.kind == XR_LIR_TYPE_NULLABLE && xr_lir_class_enum_payload(m, data->shape.element);
}
static inline bool xr_lir_internal_class_only_field(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return xr_lir_internal_optional_i64_field(m, type) || xr_lir_json_scalar_type(m, type) ||
        xr_lir_class_optional_enum(m, type) ||
        (data && data->shape.kind == XR_LIR_TYPE_SUM && data->record.name &&
            !data->record.argument_count && !data->fields);
}
static inline bool xr_lir_class_scalar_field_supported(const XrLirModule *m, XrLirType type) {
    return type == XR_LIR_I1 || type == XR_LIR_I64 || type == XR_LIR_F64 ||
        xr_lir_internal_class_only_field(m, type);
}
static inline bool xr_lir_class_string_field_supported(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    return type == XR_LIR_STRING ||
        (xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
            shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_STRING);
}
XR_FUNC bool xr_lir_internal_map_literals_valid(const XrLirModule *);
XR_FUNC bool xr_lir_internal_throwing_callable_abi(const XrLirModule *, const XrLirCallableType *);
XR_FUNC bool xr_lir_internal_closure_target_valid(const XrLirModule *, const XrLirFunctionData *);
XR_FUNC bool xr_lir_internal_callable_parameters_valid(const XrLirModule *, const XrLirType *, uint32_t,
    const XrLirFunctionCallableParameter *, uint32_t, bool);
XR_FUNC bool xr_lir_internal_callable_instruction(const XrLirModule *,
    const XrLirFunctionData *, const XrLirInstructionView *);
XR_FUNC bool xr_lir_internal_callable_persistent(const XrLirModule *, const XrLirFunctionData *, uint32_t);
/* The constructor receives facts from the same scope-verification pass. This
 * is not an alternate admission path or a caller-selectable trust flag. */
XR_FUNC XrLirStatus xr_lir_internal_finish_verify(XrLirModule *, XrLirDiagnostic *);
XR_FUNC bool xr_lir_internal_recovery_unlanded(const XrLirModule *, XrLirSource *, XrLirStatus *);
/* Current block ownership before adding a synthetic successor. The destination
 * has one zeroed entry per SSA value and receives one for each live owner. */
XR_FUNC void xr_lir_internal_block_live_owners(const XrLirModule *, const XrLirFunctionData *,
    const XrLirBlockData *, uint32_t *owners);
XR_FUNC void xr_lir_internal_block_multiplicity_free(uint8_t *);
XR_FUNC bool xr_lir_internal_array_element(const XrLirModule *, XrLirType);
XR_FUNC uint32_t xr_lir_array_layout_family(const XrLirModule *, XrLirType);
XR_FUNC XrLirType xr_lir_internal_array_element_at(uint32_t family);
XR_FUNC XrLirStatus xr_lir_require_inline_array_element(XrLirModule *, XrLirType);
XR_FUNC XrLirStatus xr_lir_intern_array_element(XrLirModule *, XrLirType inner, XrLirType *);
static inline bool xr_lir_scalar_map_type(XrLirType type) {
    return type == XR_LIR_MAP_STRING_BOOL || type == XR_LIR_MAP_STRING_F64 ||
        type == XR_LIR_MAP_STRING_I64 || type == XR_LIR_MAP_STRING_STRING;
}

/* An inline collection row keeps the exact shape of its single backing. */
static inline XrLirType xr_lir_array_collection_element(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && row->shape.kind == XR_LIR_TYPE_ARRAY_ELEMENT ? row->shape.element : XR_LIR_TYPE_INVALID;
}
static inline XrLirType xr_lir_array_inner_element(const XrLirModule *m, XrLirType type) {
    XrLirType element = xr_lir_array_collection_element(m, type);
    return xr_lir_scalar_map_type(element) ? XR_LIR_TYPE_INVALID : element;
}
static inline XrLirType xr_lir_array_item_type(const XrLirModule *m, XrLirType type) {
    XrLirType element = xr_lir_array_collection_element(m, type);
    if (!element) return type;
    return xr_lir_scalar_map_type(element) ? element : XR_LIR_ARRAY;
}
static inline bool xr_lir_array_collection_backing(const XrLirModule *m, XrLirType element) {
    return xr_lir_array_collection_element(m, element) && xr_lir_inline_array_ordinal(m, element);
}
static inline bool xr_lir_nullable_array_row(const XrLirModule *m, XrLirType element) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, element);
    if (!row || row->shape.kind != XR_LIR_TYPE_NULLABLE) return false;
    XrLirType payload = row->shape.element;
    return payload == XR_LIR_I1 || payload == XR_LIR_I64 ||
        payload == XR_LIR_F64 || payload == XR_LIR_STRING;
}
static inline bool xr_lir_class_string_matrix_element(const XrLirModule *m, XrLirType element) {
    return xr_lir_array_inner_element(m, element) == XR_LIR_STRING && xr_lir_inline_array_ordinal(m, element);
}
static inline bool xr_lir_class_reference_array_element(const XrLirModule *m, XrLirType element) {
    return xr_lir_inline_array_ordinal(m, element) && xr_lir_class_payload(m, element, NULL) &&
        !xr_lir_class_storage(m, element);
}
static inline bool xr_lir_class_reference_field_type(const XrLirModule *m, XrLirType type) {
    return xr_lir_class_payload(m, type, NULL) && !xr_lir_class_storage(m, type) &&
        !xr_lir_task_key_argument(m, type);
}
static inline bool xr_lir_optional_class_reference(const XrLirModule *m, XrLirType type) {
    XrLirTypeView optional;
    return xr_lir_type_view(m, type, &optional) == XR_LIR_OK && optional.kind == XR_LIR_TYPE_NULLABLE &&
        xr_lir_class_reference_field_type(m, optional.element);
}
/* Clearing creates no new ownership edge and requires a single nullable Class layer. */
static inline bool xr_lir_class_reference_clear_field(const XrLirModule *m, XrLirType receiver, uint64_t index) {
    XrLirType row;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_class_reference_field_type(m, receiver) && xr_lir_class_payload(m, receiver, &row) &&
        xr_lir_aggregate_fields(m, row, &fields, &count) == XR_LIR_OK && index < count &&
        (fields[index].flags & XR_LIR_RECORD_MUTABLE) &&
        xr_lir_optional_class_reference(m, fields[index].type);
}
static inline bool xr_lir_recursive_array_element(const XrLirModule *m, XrLirType element) {
    return xr_lir_recursive_array_sum_type(m, element) && xr_lir_inline_array_ordinal(m, element);
}
XR_FUNC bool xr_lir_class_record_array_element(const XrLirModule *, XrLirType);
static inline bool xr_lir_class_replaceable_inline_element(const XrLirModule *m, XrLirType element) {
    return xr_lir_class_reference_array_element(m, element) || xr_lir_class_record_array_element(m, element);
}
static inline bool xr_lir_class_inline_array_element(const XrLirModule *m, XrLirType element) {
    return xr_lir_class_string_matrix_element(m, element) || xr_lir_class_replaceable_inline_element(m, element) ||
        xr_lir_recursive_array_element(m, element);
}
static inline bool xr_lir_record_array_element_supported(const XrLirModule *module, XrLirType element) {
    return element == XR_LIR_I64 || element == XR_LIR_STRING || element == XR_LIR_I1 || element == XR_LIR_F64 ||
        xr_lir_json_scalar_type(module, element) ||
        xr_lir_array_collection_backing(module, element) ||
        (xr_lir_inline_array_ordinal(module, element) && xr_lir_nullable_array_row(module, element));
}
static inline bool xr_lir_inline_record_array_element(const XrLirModule *m, XrLirType element) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, element);
    return row && row->shape.kind == XR_LIR_TYPE_RECORD && xr_lir_inline_array_aggregate_element(m, element);
}
/* A record can keep a snapshot of the scheduler-leased Array. The common
 * value plan owns the backing; direct Task registers retain their own path. */
static inline bool xr_lir_record_array_field_supported(const XrLirModule *m, XrLirType element, bool writable) {
    return element == XR_LIR_U8 || xr_lir_record_array_element_supported(m, element) ||
        xr_lir_inline_record_array_element(m, element) ||
        (!writable && (element == XR_LIR_TASK_I64 || element == XR_LIR_TASK_UNIT || element == XR_LIR_TASK_STRING));
}
/* The caller consumes Checked's allocation-cycle result before admitting this shape. */
XR_FUNC bool xr_lir_scoped_class_ref_target(const XrLirModule *, const XrLirFunctionData *);
XR_FUNC XrLirStatus xr_lir_internal_class_type(XrLirModule *, XrLirType payload, XrLirType parent, XrLirType *);
XR_FUNC XrLirStatus xr_lir_internal_named_class_type(XrLirModule *, const XrLirRecordIdentity *,
    const XrLirRecordField *, uint32_t count, XrLirType parent, XrLirType *);
XR_FUNC uint32_t xr_lir_internal_array_family(XrLirType);
static inline bool xr_lir_internal_array_type(XrLirType type) {
    return type == XR_LIR_ARRAY || type == XR_LIR_ARRAY_CELL || type == XR_LIR_ARRAY_REF;
}
static inline bool xr_lir_internal_array_carrier(const XrLirModule *m, XrLirType type, XrLirType element) {
    if (!xr_lir_internal_array_element(m, element)) return false;
    if (type != XR_LIR_ARRAY_REF) return true;
    /* A compact reference needs its own verified mutator rows. A plain
     * scalar register or an unrelated byte array does not establish them. */
    if (element == XR_LIR_I1 || element == XR_LIR_RUNE) {
        uint32_t family = xr_lir_internal_array_family(element);
        return m && family < XR_LIR_ARRAY_FAMILY_COUNT &&
            m->array_ref_operations[family][0] && m->array_ref_operations[family][1];
    }
    return !xr_lir_array_collection_element(m, element) && !xr_lir_nullable_array_row(m, element);
}
static inline bool xr_lir_internal_fixed_array_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && data->shape.kind == XR_LIR_TYPE_FIXED_ARRAY;
}
XR_FUNC bool xr_lir_internal_array_intrinsic_valid(const XrLirModule *, const XrLirIntrinsic *,
    const XrLirArrayIntrinsic *);
XR_FUNC const XrLirArrayIntrinsic *xr_lir_internal_array_intrinsic(const XrLirModule *, uint32_t);
XR_FUNC uint32_t xr_lir_internal_module_array_slot(const XrLirModule *, uint32_t function,
    const XrLirInstructionView *);
XR_FUNC XrLirType xr_lir_internal_array_result(const XrLirModule *,
    const XrLirFunctionData *, const XrLirInstructionView *);
XR_FUNC bool xr_lir_internal_array_instruction(const XrLirModule *,
    const XrLirFunctionData *, const XrLirInstructionView *);
XR_FUNC bool xr_lir_internal_state_layout_valid(const XrLirModule *, const XrLirStateLayout *);
XR_FUNC bool xr_lir_internal_state_payload(const XrLirModule *, XrLirType, uint32_t *, uint32_t *);
XR_FUNC bool xr_lir_internal_terminal(XrLirOp op);
XR_FUNC bool xr_lir_internal_invoke_result_type(const XrLirModule *, XrLirType);
XR_FUNC bool xr_lir_invoke_owned_sum_type(const XrLirModule *, XrLirType);
static inline bool xr_lir_invoke_array_owner_element(const XrLirModule *m, XrLirType element) {
    return element == XR_LIR_I1 || element == XR_LIR_I64 || element == XR_LIR_U8 || element == XR_LIR_F64 ||
        element == XR_LIR_STRING || xr_lir_json_scalar_type(m, element) ||
        (xr_lir_inline_array_ordinal(m, element) &&
            (xr_lir_array_collection_element(m, element) || xr_lir_nullable_array_row(m, element))) ||
        xr_lir_inline_record_array_element(m, element);
}
static inline bool xr_lir_invoke_nominal_payload_type(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape = {0};
    return xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        ((shape.kind == XR_LIR_TYPE_RECORD && xr_lir_inline_aggregate_type(m, type)) ||
            (shape.kind == XR_LIR_TYPE_CLASS && !xr_lir_class_storage(m, type)));
}
static inline bool xr_lir_invoke_managed_nullable(const XrLirModule *m,
    XrLirType type, XrLirType element) {
    return element == XR_LIR_STRING || xr_lir_map_value_type(m, element) ||
        xr_lir_json_scalar_type(m, element) ||
        (element == XR_LIR_ARRAY && xr_lir_invoke_array_owner_element(m, xr_lir_nullable_array_element(m, type)));
}
static inline bool xr_lir_invoke_array_ref_element(XrLirType element) {
    return xr_lir_internal_array_family(element) < XR_LIR_ARRAY_VALUE_FAMILIES;
}
static inline bool xr_lir_byte_array_cell(const XrLirValueData *value) {
    return value->type == XR_LIR_ARRAY_CELL && value->array_element == XR_LIR_U8;
}
/* Whether a failure of OP reaches its caller as the execution context's
 * status, so lowering may end its block with a failure edge. The result is
 * undefined on that edge. */
/* A blocking channel send or receive with a status form. */
static inline bool xr_lir_channel_blocking_status(XrLirOp op) {
    return op == XR_LIR_CHANNEL_SEND || op == XR_LIR_CHANNEL_RECV || op == XR_LIR_CHANNEL_RECV_OR;
}
/* These external scalar queries report a host or cancellation failure in
 * the execution context. They have no Xray body to supply a status entry. */
static inline bool xr_lir_external_query_status(XrLirExternKind kind) {
    return (kind >= XR_LIR_EXTERN_CLOCK_REALTIME && kind <= XR_LIR_EXTERN_UTC_OFFSET_AT) ||
        kind == XR_LIR_EXTERN_OS_TOTAL_MEMORY || kind == XR_LIR_EXTERN_OS_FREE_MEMORY ||
        kind == XR_LIR_EXTERN_OS_PPID || kind == XR_LIR_EXTERN_OS_UPTIME ||
        kind == XR_LIR_EXTERN_RUNTIME_LIVE_BYTES || kind == XR_LIR_EXTERN_RUNTIME_LIVE_OBJECTS;
}
static inline bool xr_lir_internal_class_edit_status(XrLirOp op) {
    return op == XR_LIR_CLASS_SCALAR_WRITE || op == XR_LIR_CLASS_REFERENCE_CLEAR ||
        op == XR_LIR_CLASS_STRING_WRITE || op == XR_LIR_CLASS_ARRAY_WRITE ||
        op == XR_LIR_CLASS_ARRAY_SHIFT_I64 || op == XR_LIR_CLASS_ARRAY_PUSH || op == XR_LIR_CLASS_ARRAY_SET ||
        op == XR_LIR_CLASS_ARRAY_REPEAT_BYTES || op == XR_LIR_CLASS_ATOMIC_I64_RMW;
}
static inline bool xr_lir_internal_status_point(XrLirOp op) {
    if (xr_lir_internal_class_edit_status(op)) return true;
    switch (op) {
    case XR_LIR_BUFFER_ALLOC: case XR_LIR_BUFFER_LENGTH: case XR_LIR_BUFFER_BORROW_PTR:
    case XR_LIR_BUFFER_RESIZE: case XR_LIR_BUFFER_PTR_OFFSET: case XR_LIR_BUFFER_PTR_READONLY:
    case XR_LIR_BUFFER_PTR_LOAD: case XR_LIR_BUFFER_PTR_STORE:
    case XR_LIR_BUFFER_PTR_COPY: case XR_LIR_BUFFER_PTR_MOVE:
        return true;
    case XR_LIR_STRING_CONCAT: case XR_LIR_STRING_REPLACE: case XR_LIR_STRING_SLICE:
    case XR_LIR_STRING_I64: case XR_LIR_STRING_RUNE: case XR_LIR_STRING_F64:
    case XR_LIR_STRING_INDEX_OF: case XR_LIR_STRING_ORDER: case XR_LIR_STRING_LAST_INDEX_OF:
    case XR_LIR_STRING_TEST:
    case XR_LIR_RUNE_FROM_I64: case XR_LIR_RUNE_IS_LETTER: case XR_LIR_RUNE_IS_WHITESPACE:
    case XR_LIR_RUNE_IS_NUMBER: case XR_LIR_RUNE_IS_ALPHANUMERIC: case XR_LIR_STRING_RUNES:
    case XR_LIR_FTOI: case XR_LIR_FIXED_ARRAY_GET: case XR_LIR_FIXED_ARRAY_UPDATE:
    case XR_LIR_HOST_OPTIONAL_STRING_QUERY: case XR_LIR_CLASS_ADOPT:
    case XR_LIR_NET_SOCKET_FD: case XR_LIR_NET_CONN_CLOSE: case XR_LIR_NET_LISTENER_CLOSE:
    case XR_LIR_NET_UDP_PEER_HOST: case XR_LIR_NET_UDP_PEER_PORT:
    case XR_LIR_NET_UDP_BIND: case XR_LIR_NET_UDP_MULTICAST_BIND:
    case XR_LIR_NET_TLS_SERVER_CONTEXT: case XR_LIR_NET_TLS_PROTOCOL:
    case XR_LIR_NET_TCP_READ_OWNED: case XR_LIR_NET_STREAM_READ_OWNED: case XR_LIR_NET_TLS_READ_OWNED:
    case XR_LIR_NET_RESOLVE: case XR_LIR_NET_READ_INTO: case XR_LIR_NET_UDP_SEND:
    case XR_LIR_NET_CONNECT: case XR_LIR_NET_ACCEPT: case XR_LIR_NET_LISTEN: case XR_LIR_NET_WRITE:
    case XR_LIR_NET_CONN_CODE: case XR_LIR_NET_LISTENER_CODE: case XR_LIR_NET_SOCKET_ERRNO:
    case XR_LIR_NET_LISTENER_PORT: case XR_LIR_NET_CONN_SHUTDOWN: case XR_LIR_NET_CONN_IS_TLS:
    case XR_LIR_NET_ACCEPT_DEADLINE: case XR_LIR_NET_CONN_SET_DEADLINE:
    case XR_LIR_GO: case XR_LIR_TASK_POLL: case XR_LIR_TASK_YIELD:
    case XR_LIR_THREAD_JOIN: case XR_LIR_THREAD_DONE:
    case XR_LIR_TASK_TIMEOUT_I64: case XR_LIR_TASK_TIMEOUT_ERROR: case XR_LIR_TASK_TIMEOUT_UNIT:
    case XR_LIR_TASK_LOCAL_LOOKUP: case XR_LIR_TASK_LOCAL_PUSH: case XR_LIR_CONTEXT_SPREAD:
    case XR_LIR_CHANNEL_SEND: case XR_LIR_CHANNEL_RECV: case XR_LIR_CHANNEL_RECV_OR:
    case XR_LIR_CHANNEL_SEND_TIMEOUT: case XR_LIR_CHANNEL_RECV_TIMEOUT:
    case XR_LIR_CHANNEL_PRODUCE:
    case XR_LIR_CHANNEL_NEW: case XR_LIR_CHANNEL_TRY_SEND: case XR_LIR_CHANNEL_TRY_RECV:
    case XR_LIR_ASSERT_CONDITION: case XR_LIR_PARALLEL_RANGE: case XR_LIR_PARALLEL_MAP:
    case XR_LIR_PARALLEL_MAP_INTO: case XR_LIR_PARALLEL_REDUCE: case XR_LIR_PARALLEL_PLAN_LIMIT:
    case XR_LIR_PARALLEL_PLAN_RANGE: case XR_LIR_PARALLEL_PLAN_REDUCE:
    case XR_LIR_PARALLEL_PLAN_MAP: case XR_LIR_PARALLEL_PLAN_MAP_INTO:
    case XR_LIR_STATE_READ: case XR_LIR_STATE_WRITE: case XR_LIR_STATE_INITIALIZE: case XR_LIR_STATE_CONSTRUCT:
    case XR_LIR_STATE_PUBLISH: case XR_LIR_STATE_GROUP_INITIALIZE: case XR_LIR_SLEEP:
    case XR_LIR_CLASS_I64_REF_CALL: case XR_LIR_CLASS_REF_STATE:
    case XR_LIR_PROTECTED_SLOT_NEW: case XR_LIR_PROTECTED_SLOT_READ: case XR_LIR_PROTECTED_I64_CALL:
    case XR_LIR_GUARDED_CLASS_SLOT_READ: case XR_LIR_GUARDED_CLASS_SLOT_WRITE:
    case XR_LIR_GUARDED_UNIT_CALL: case XR_LIR_GUARDED_I64_CALL:
    case XR_LIR_HOST_FILE_OPEN_WRITE: case XR_LIR_HOST_PATH_CLASS: case XR_LIR_HOST_FILE_READ:
    case XR_LIR_HOST_FILE_WRITE: case XR_LIR_HOST_FILE_CLOSE:
    case XR_LIR_HOST_FILE_STANDARD: case XR_LIR_HOST_FILE_FLUSH:
    case XR_LIR_HOST_PATH_BOOL: case XR_LIR_HOST_CHDIR: case XR_LIR_HOST_CHMOD:
    case XR_LIR_HOST_ENVIRONMENT_EDIT: case XR_LIR_HOST_ENVIRONMENT_SNAPSHOT: case XR_LIR_HOST_STRING_QUERY:
    case XR_LIR_HOST_TEXT_RESULT: case XR_LIR_HOST_DIRECTORY:
    case XR_LIR_HOST_DIRECTORY_CLEANUP_CLOSE: case XR_LIR_HOST_DIRECTORY_CLEANUP_POLL:
    case XR_LIR_HOST_PROCESS_SPAWN: case XR_LIR_HOST_EXEC_SHELL_SPAWN: case XR_LIR_HOST_PROCESS_TRY_WAIT:
    case XR_LIR_HOST_PIPE_OPEN: case XR_LIR_HOST_PIPE_CLOSE:
    case XR_LIR_HOST_PIPE_READ: case XR_LIR_HOST_PIPE_WRITE:
    case XR_LIR_HOST_PROCESS_EXIT: case XR_LIR_HOST_PROCESS_SIGNAL:
    case XR_LIR_HOST_IDENTITY_QUERY: case XR_LIR_HOST_LOAD_AVERAGE:
    case XR_LIR_HOST_ONCE_GATE: case XR_LIR_HOST_ONCE_ACQUIRE: case XR_LIR_TASK_CHECK_CANCELLED:
    case XR_LIR_GENERATOR_YIELD: case XR_LIR_ITERATOR_HAS_NEXT: case XR_LIR_ITERATOR_NEXT: case XR_LIR_ITERATOR_NTH:
    case XR_LIR_CHANNEL_SELECT:
        return true;
    default:
        return false;
    }
}
/* Whether an Array intrinsic or copy has a status form: one that records
 * its failure on the execution instead of leaving. */
static inline bool xr_lir_internal_array_status(const XrLirModule *m, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_ARRAY_HELD_GET || v->op == XR_LIR_ARRAY_HELD_PUSH || v->op == XR_LIR_ARRAY_HELD_SET)
        return true;
    if (v->op == XR_LIR_ARRAY_RETAIN || v->op == XR_LIR_ARRAY_REF_READ || v->op == XR_LIR_ARRAY_REF_WRITE) return true;
    const XrLirArrayIntrinsic *shape =
        v->op == XR_LIR_CALL_INTRINSIC ? xr_lir_internal_array_intrinsic(m, v->intrinsic) : NULL;
    if (!shape || !shape->id) return false;
    XrLirType element = xr_lir_array_intrinsic_element(shape);
    if (xr_lir_inline_array_ordinal(m, element))
        return shape->operation == XR_LIR_ARRAY_OP_NEW || shape->operation == XR_LIR_ARRAY_OP_GET ||
            shape->operation == XR_LIR_ARRAY_OP_SET || shape->operation == XR_LIR_ARRAY_OP_PUSH;
    if (xr_lir_task_handle(element)) {
        switch (shape->operation) {
        case XR_LIR_ARRAY_OP_NEW: case XR_LIR_ARRAY_OP_GET: case XR_LIR_ARRAY_OP_PUSH:
        case XR_LIR_ARRAY_OP_TASK_FIRST: case XR_LIR_ARRAY_OP_TASK_ALL_I64:
            return true;
        default:
            return false;
        }
    }
    switch (shape->operation) {
    case XR_LIR_ARRAY_OP_NEW: case XR_LIR_ARRAY_OP_GET: case XR_LIR_ARRAY_OP_SET: case XR_LIR_ARRAY_OP_PUSH:
    case XR_LIR_ARRAY_OP_WITH_CAPACITY: case XR_LIR_ARRAY_OP_REPEAT: case XR_LIR_ARRAY_OP_RESERVE:
    case XR_LIR_ARRAY_OP_APPEND_BYTES: case XR_LIR_ARRAY_OP_REPEAT_BYTES:
    case XR_LIR_ARRAY_OP_COPY_STRING_BYTES: case XR_LIR_ARRAY_OP_DISPLAY:
    case XR_LIR_ARRAY_OP_RANDOM_BYTES: case XR_LIR_ARRAY_OP_TIMING_EQUAL:
        return true;
    default:
        return false;
    }
}
/* Copying to or from a physical Array Cell may fail to retain the
 * backing. The constructor publishes its Cell only on success. */
static inline bool xr_lir_internal_array_cell_status(const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CELL_NEW) return v->type == XR_LIR_ARRAY_CELL;
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) && v->operand_count &&
        v->operands[0] && v->operands[0] <= f->value_count && f->values[v->operands[0] - 1].type == XR_LIR_ARRAY_CELL;
}
/* An escaping lexical Cell is an identity with a managed payload, distinct
 * from a local physical binding and from a caller's reference. */
static inline bool xr_lir_internal_identity_status(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    if (v->op == XR_LIR_FUNCTION_BIND) {
        /* A formal callable, including a weakened alias, stays borrowed.
         * An owned binding can fail while acquiring its reference. */
        if (v->operand_count != 2 || xr_lir_cell_value_type(m, v->type, NULL)) return true;
        uint32_t value = v->operands[1];
        for (uint32_t i = 0; value && value <= f->value_count && i < f->value_count; ++i) {
            if (f->values[value - 1].parameter && !f->values[value - 1].block) return false;
            const XrLirInstructionView *def = xr_lir_internal_value_definition(f, value);
            if (!def || def->op != XR_LIR_FUNCTION_WEAKEN || def->operand_count != 1) break;
            value = def->operands[0];
        }
        return true;
    }
    if (v->op == XR_LIR_CELL_NEW || v->op == XR_LIR_VALUE_RETAIN)
        return xr_lir_cell_value_type(m, v->type, NULL);
    return (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) && v->operand_count &&
        v->operands[0] && v->operands[0] <= f->value_count &&
        xr_lir_cell_value_type(m, f->values[v->operands[0] - 1].type, NULL);
}
/* A Map borrow denotes a location. Its first actual access checks the
 * binding. Local Cells are distinct from captured Cells with a payload. */
XR_FUNC uint32_t xr_lir_internal_map_role(const XrLirModule *, const XrLirInstructionView *);
static inline bool xr_lir_internal_map_status(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    /* Nominal JSON and record Maps are copied through their value home.
     * A refused retain has the same physical failure as a built-in Map. */
    if (v->op == XR_LIR_VALUE_RETAIN) return xr_lir_map_value_type(m, v->type) != 0;
    if (v->op == XR_LIR_CELL_NEW) return xr_lir_map_local_cell(m, v->type);
    if (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE)
        return v->operand_count && v->operands[0] && v->operands[0] <= f->value_count &&
            xr_lir_map_local_cell(m, f->values[v->operands[0] - 1].type);
    if (v->op == XR_LIR_MAP_LITERAL_NEW || v->op == XR_LIR_MAP_RETAIN ||
        v->op == XR_LIR_MAP_REF_READ || v->op == XR_LIR_MAP_REF_WRITE) return true;
    uint32_t role = xr_lir_internal_map_role(m, v);
    return role && role != XR_LIR_MAP_OP_LEN;
}
static inline bool xr_lir_internal_set_status(const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_CELL_NEW) return v->type == XR_LIR_SET_I64_CELL;
    if (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE)
        return v->operand_count && v->operands[0] && v->operands[0] <= f->value_count &&
            f->values[v->operands[0] - 1].type == XR_LIR_SET_I64_CELL;
    return (v->op >= XR_LIR_SET_NEW && v->op <= XR_LIR_SET_RETAIN && v->op != XR_LIR_SET_LEN) ||
        v->op == XR_LIR_SET_REF_READ || v->op == XR_LIR_SET_REF_WRITE;
}
/* A String edit or reference access reports the status of its actual
 * binding. Forming a reference only borrows the binding metadata. */
static inline bool xr_lir_internal_string_status(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    if (v->op == XR_LIR_STRING_HELD_APPEND) return true;
    if (v->op == XR_LIR_CELL_NEW) return v->type == XR_LIR_STRING_CELL;
    if (v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE)
        return v->operand_count && v->operands[0] && v->operands[0] <= f->value_count &&
            f->values[v->operands[0] - 1].type == XR_LIR_STRING_CELL;
    switch (xr_lir_string_role(m, v)) {
    case XR_LIR_STRING_OP_APPEND_OWNED: case XR_LIR_STRING_OP_APPEND_STATE:
    case XR_LIR_STRING_OP_APPEND_CELL: case XR_LIR_STRING_OP_APPEND_REF:
    case XR_LIR_STRING_OP_READ_REF: case XR_LIR_STRING_OP_WRITE_REF:
        return true;
    default:
        return false;
    }
}
/* The same for one instruction: a PanicInfo copy also leaves its failure
 * to retain the info in the status, and so do the Array intrinsics above and
 * an unwrap of a Nullable that is not proved present. */
static inline bool xr_lir_internal_status_instruction(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    if (v->op == XR_LIR_SUM_NEW && v->operands) {
        for (uint32_t a = 0; a < v->operand_count; ++a) {
            uint32_t id = v->operands[a];
            if (id && id <= f->value_count && f->values[id - 1].type == XR_LIR_RUNE) return true;
        }
    }
    return xr_lir_internal_status_point(v->op) || (v->op == XR_LIR_VALUE_RETAIN && v->type == XR_LIR_PANIC_INFO) ||
        (v->op == XR_LIR_NULLABLE_UNWRAP && v->bits != XR_LIR_UNWRAP_PRESENT) ||
        (v->op == XR_LIR_CELL_NEW && xr_lir_class_ref_payload(m, v->type)) ||
        ((v->op == XR_LIR_CELL_READ || v->op == XR_LIR_CELL_WRITE) && v->operand_count &&
            v->operands[0] && v->operands[0] <= f->value_count &&
            (f->values[v->operands[0] - 1].type == XR_LIR_I64_REF ||
             xr_lir_class_ref_payload(m, f->values[v->operands[0] - 1].type))) ||
        xr_lir_display_point(m, v) || xr_lir_range_point(m, v) ||
        xr_lir_internal_identity_status(m, f, v) || xr_lir_internal_array_cell_status(f, v) ||
        xr_lir_internal_map_status(m, f, v) || xr_lir_internal_set_status(f, v) ||
        xr_lir_internal_array_status(m, v) || xr_lir_internal_string_status(m, f, v) ||
        (v->op == XR_LIR_CALL_INTRINSIC && xr_lir_internal_slice_intrinsic(m, v->intrinsic));
}
/* Whether one-based BLOCK only reads the status an INVOKE's error edge
 * delivers and forwards its formals to the handler on a business error. */
static inline bool xr_lir_invoke_dispatch(const XrLirFunctionData *f, uint32_t block) {
    const XrLirBlockData *data = &f->blocks[block - 1];
    return data->instruction_count == 2 && data->instructions[0].view.op == XR_LIR_FAIL_STATUS &&
        data->instructions[1].view.op == XR_LIR_FAIL_BR;
}
/* The handler an INVOKE's error edge reaches through its dispatch block, if
 * any. Both are one-based. */
static inline uint32_t xr_lir_invoke_handler(const XrLirFunctionData *f, uint32_t block) {
    return xr_lir_invoke_dispatch(f, block) ? f->blocks[block - 1].instructions[1].view.edges[0].target : block;
}
static inline bool xr_lir_invoke_landing_cell(const XrLirModule *m, const XrLirValueData *value) {
    return value->type == XR_LIR_MAP_JSON_CELL || xr_lir_local_map_binding_payload(m, value->type) ||
        (value->type == XR_LIR_ARRAY_CELL && (xr_lir_json_scalar_type(m, value->array_element) ||
            xr_lir_inline_array_aggregate_element(m, value->array_element) ||
            (xr_lir_inline_array_ordinal(m, value->array_element) &&
                (xr_lir_array_collection_element(m, value->array_element) ||
                    xr_lir_nullable_array_row(m, value->array_element)))));
}

/* Only anonymous single-payload ordinals can use the checked union ABI. */
static inline uint32_t xr_lir_invoke_union_fields(const XrLirModule *m, XrLirType type,
    const XrLirRecordField **fields) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    if (!row || row->shape.kind != XR_LIR_TYPE_SUM || row->record.name || row->record.name_length ||
        row->record.flags || !row->fields || !row->variants || row->variant_count != row->shape.count ||
        row->variant_count < 2 || row->variant_count > 5) return 0;
    const XrLirSumVariant *variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    if (!xr_lir_sum_variants(m, type, fields, &field_count, &variants, &variant_count) ||
        field_count != variant_count) return 0;
    for (uint32_t i = 0; i < variant_count; ++i) {
        const XrLirSumVariant *variant = &variants[i];
        const XrLirRecordField *field = &(*fields)[i];
        if (variant->field_begin != i || variant->field_count != 1 || variant->name || variant->name_length ||
            field->name || field->name_length || field->flags) return 0;
    }
    return variant_count;
}

/* A tagged scalar union has one distinct exact payload per ordinal. */
static inline bool xr_lir_invoke_scalar_union(const XrLirModule *m, XrLirType type) {
    const XrLirRecordField *fields = NULL;
    uint32_t count = xr_lir_invoke_union_fields(m, type, &fields);
    if (!count) return false;
    unsigned seen = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const XrLirRecordField *field = &fields[i];
        if (field->array_element) return false;
        unsigned member;
        switch (field->type) {
        case XR_LIR_I1: member = 1; break;
        case XR_LIR_I64: member = 2; break;
        case XR_LIR_F64: member = 4; break;
        case XR_LIR_STRING: member = 8; break;
        case XR_LIR_RUNE: member = 16; break;
        default: return false;
        }
        if (seen & member) return false;
        seen |= member;
    }
    return true;
}

static inline bool xr_lir_invoke_collection_union(const XrLirModule *m, XrLirType type) {
    const XrLirRecordField *fields = NULL;
    if (xr_lir_invoke_union_fields(m, type, &fields) != 2 || fields[0].array_element) return false;
    if (fields[0].type == XR_LIR_I64)
        return fields[1].type == XR_LIR_ARRAY && fields[1].array_element == XR_LIR_F64;
    if (fields[0].type != XR_LIR_STRING) return false;
    if (xr_lir_scalar_map_type(fields[1].type) || xr_lir_record_map_element(m, fields[1].type) ||
        xr_lir_json_scalar_type(m, xr_lir_json_map_element(m, fields[1].type)))
        return !fields[1].array_element;
    return fields[1].type == XR_LIR_ARRAY &&
        !xr_lir_scalar_map_type(xr_lir_array_collection_element(m, fields[1].array_element)) &&
        xr_lir_record_array_element_supported(m, fields[1].array_element);
}

/* The checked call borrows the tagged value. Each ordinal has its own exact
 * scalar, array or nominal record payload layout. */
static inline bool xr_lir_invoke_record_union(const XrLirModule *m, XrLirType type) {
    const XrLirRecordField *fields = NULL;
    uint32_t count = xr_lir_invoke_union_fields(m, type, &fields);
    bool scalar = false, record = false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrLirRecordField *field = &fields[i];
        if (field->type == XR_LIR_ARRAY) {
            XrLirType element = field->array_element;
            if (element != XR_LIR_I1 && element != XR_LIR_I64 && element != XR_LIR_F64 && element != XR_LIR_STRING)
                return false;
            continue;
        }
        if (field->array_element) return false;
        switch (field->type) {
        case XR_LIR_I1: case XR_LIR_I64: case XR_LIR_F64: case XR_LIR_STRING: case XR_LIR_RUNE:
            scalar = true;
            continue;
        default: break;
        }
        XrLirRecordIdentity identity;
        if (!xr_lir_inline_aggregate_type(m, field->type) ||
            xr_lir_record_identity(m, field->type, &identity) != XR_LIR_OK || !identity.name_length) return false;
        record = true;
    }
    return scalar && record;
}

/* Ordinary tagged value with one Array<String> owner and fieldless alternatives. */
static inline bool xr_lir_invoke_text_enum(const XrLirModule *m, XrLirType type, bool array) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    if (!row || row->record.name || row->record.flags || !row->layout.size || !row->layout.managed)
        return false;
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    return xr_lir_sum_variants(m, type, &fields, &field_count, &variants, &variant_count) &&
        variant_count > 1 && field_count == 1 &&
        (array ? fields[0].type == XR_LIR_ARRAY && fields[0].array_element == XR_LIR_STRING :
            fields[0].type == XR_LIR_STRING);
}
static inline bool xr_lir_invoke_string_array_enum(const XrLirModule *m, XrLirType type) {
    return xr_lir_invoke_text_enum(m, type, true);
}

/* A callback arm owns one persistent environment. Its enclosing record
 * receives the extent and active owners from the tagged value plan. */
static inline bool xr_lir_record_callback_enum(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && row->callback_arm && !row->record.name && !row->record.flags;
}

/* A fixed record field can carry a single Rune payload and fieldless alternatives. */
static inline bool xr_lir_record_rune_enum(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    if (!row || row->record.name || row->record.flags || !row->layout.size || row->layout.managed)
        return false;
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t field_count = 0, variant_count = 0;
    return xr_lir_sum_variants(m, type, &fields, &field_count, &variants, &variant_count) &&
        variant_count > 1 && field_count == 1 && fields[0].type == XR_LIR_RUNE;
}

static inline bool xr_lir_invoke_edge_owner_type(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape = {0};
    if (type == XR_LIR_STRING || type == XR_LIR_ARRAY || type == XR_LIR_ATOMIC_I64 ||
        xr_lir_json_scalar_type(m, type) || xr_lir_map_value_type(m, type) ||
        (xr_lir_class_payload(m, type, NULL) && !xr_lir_class_storage(m, type)) ||
        xr_lir_invoke_string_array_enum(m, type) ||
        (xr_lir_boxed_type(m, type) &&
            (xr_lir_invoke_scalar_union(m, type) || xr_lir_invoke_collection_union(m, type) ||
                xr_lir_invoke_record_union(m, type)))) return true;
    if (type < XR_LIR_TYPE_COUNT || xr_lir_type_view(m, type, &shape) != XR_LIR_OK ||
        !xr_lir_inline_aggregate_type(m, type)) return false;
    if (shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_TUPLE) return true;
    if (shape.kind != XR_LIR_TYPE_NULLABLE || shape.element >= type) return false;
    XrLirTypeLayout layout = {0};
    if (xr_lir_type_layout(m, type, &layout) != XR_LIR_OK || !layout.managed) return false;
    XrLirType element = shape.element;
    XrLirType wrapper = type;
    XrLirTypeView payload = {0};
    while (xr_lir_type_view(m, element, &payload) == XR_LIR_OK && payload.kind == XR_LIR_TYPE_NULLABLE) {
        if (payload.element >= element) return false;
        wrapper = element;
        element = payload.element;
    }
    if (element == XR_LIR_ARRAY) {
        XrLirType row = xr_lir_nullable_array_element(m, wrapper);
        /* An existing inline class backing can cross a synchronous edge
         * in this activation under its exact element plan. */
        return xr_lir_invoke_array_owner_element(m, row) ||
            (wrapper == type && xr_lir_inline_array_ordinal(m, row) && xr_lir_class_payload(m, row, NULL) &&
                !xr_lir_class_storage(m, row));
    }
    return element == XR_LIR_STRING || xr_lir_map_value_type(m, element) ||
        xr_lir_json_scalar_type(m, element) ||
        xr_lir_invoke_nominal_payload_type(m, element);
}
/* Direct continuations can also move a local endpoint, immutable
 * Rune cursor or single-text enum. This does not widen the call ABI. */
static inline bool xr_lir_invoke_forward_owner_type(const XrLirModule *m, XrLirOp invoke, XrLirType type) {
    return xr_lir_invoke_edge_owner_type(m, type) || (invoke == XR_LIR_INVOKE &&
        (type == XR_LIR_ITERATOR_RUNE || xr_lir_channel_endpoint(type) || xr_lir_invoke_text_enum(m, type, false)));
}
/* Cold backend collection immediately follows successful verification of this
 * exact unchanged finished module. Public plan_create still revalidates all IR.
 * This internal entry copies events only; it grants no admission or trust flag.
 * The supplied constructed facts still come from the common value producer.
 * Pass the same verified function IDs used to produce those physical layouts,
 * or NULL when every function in the module has been included. */
XR_FUNC XrLirStatus xr_lir_internal_ownership_collect(const XrLirOwnershipRequest *,
    const uint32_t *functions, uint32_t function_count, XrLirOwnershipPlan **empty, XrLirDiagnostic *);
XR_FUNC XrLirStatus xr_lir_internal_instruction_check(const XrLirModule *, uint32_t function,
                                                      const XrLirInstructionView *,
                                                      XrLirDiagnostic *);
XR_FUNC XrLirStatus xr_lir_internal_error(XrLirDiagnostic *, const char *message, uint32_t function,
                                          uint32_t block, uint32_t instruction,
                                          const XrLirSource *);

#endif  // XLIR_INTERNAL_H
