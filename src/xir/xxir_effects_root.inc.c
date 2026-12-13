/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effects_root.inc.c - Independent root facts on the shared execution graph
 *
 * KEY CONCEPT:
 *   State authority and missing execution proof never erase one another.
 *   Shortest owned causes do not borrow artifacts or depend on edge insertion.
 */
#include "xxir_metadata_domain_internal.h"

static bool effect_root_cause_before(const XrXirRootEffectWitness *a, const XrXirRootEffectWitness *b) {
    if (a->instruction != b->instruction) return a->instruction < b->instruction;
    if (a->callee != b->callee) return a->callee < b->callee;
    if (a->cause != b->cause) return a->cause < b->cause;
    return a->slot < b->slot;
}
static void effect_root_terminal(XrXirRootEffectWitness *witness,
    XrXirRootEffectCause cause, uint32_t instruction, uint32_t slot) {
    XrXirRootEffectWitness candidate = {cause,instruction,UINT32_MAX,slot,0};
    if (!witness->cause || effect_root_cause_before(&candidate,witness)) *witness = candidate;
}
static XrXirStatus effect_root_slot(const EffectRootSeedRecord *request,XrXirRootEffects *facts,
    XrXirRootEffectWitness *required,
    const XrXirCompileContext *work,XirReadScratch *memory) {
    const XrXirInstruction *op=request->instruction;
    const XrXirSlot *slot=&request->domain->declarations->slots[op->immediate];
    XrXirRootEffectCause cause=XR_XIR_ROOT_CAUSE_MUTABLE_SLOT;
    if (!slot->mutable) {
        XirMetadataProofContext proof={request->domain,{XR_XIR_CONTEXT_FUNCTION,request->function,0}};
        if(!memory) return XR_XIR_BAD_STRUCTURE;
        XrXirStatus status=xir_metadata_type_markers_read(work,&proof,slot->type,XR_XIR_CONSTRAINT_SENDABLE,memory);
        if (status==XR_XIR_OK) return XR_XIR_OK;
        if (status!=XR_XIR_BAD_TYPE) return status;
        cause=XR_XIR_ROOT_CAUSE_NON_SENDABLE_CONST;
    }
    (*facts).requires_root=true;
    effect_root_terminal(required,cause,request->ordinal,(uint32_t)op->immediate);
    return XR_XIR_OK;
}

struct XrXirRootCauseTrace {
    XrXirRootEffects facts;
    uint32_t counts[3];
};
_Static_assert(sizeof(XrXirRootCauseTrace) % _Alignof(XrXirRootCauseStep) == 0,
    "Trailing owned cause records must remain aligned");
static XrXirRootCauseStep *effect_root_trace_storage(XrXirRootCauseTrace *trace) {
    return (XrXirRootCauseStep *)(trace + 1);
}
XR_FUNC const XrXirRootEffects *xr_xir_root_cause_trace_facts(const XrXirRootCauseTrace *trace) {
    return trace ? &trace->facts : NULL;
}
XR_FUNC const XrXirRootCauseStep *xr_xir_root_cause_trace_steps(
    const XrXirRootCauseTrace *trace, XrXirRootChain chain, uint32_t *count) {
    if (!trace || !count || (uint32_t)chain > XR_XIR_ROOT_CHAIN_PINNED) return NULL;
    uint32_t before = 0;
    for (uint32_t c = 0; c < (uint32_t)chain; ++c) before += trace->counts[c];
    *count = trace->counts[chain];
    return *count ? (const XrXirRootCauseStep *)(trace + 1) + before : NULL;
}
XR_FUNC void xr_xir_compile_root_cause_trace_free(XrXirRootCauseTrace *trace) {
    xr_compile_resources_free(trace);
}
XR_FUNC XrXirStatus xr_xir_compile_root_cause_trace_copy(const XrXirCompileContext *context,
    const XrXirEffects *effects,uint32_t function,XrXirRootCauseTrace **output) {
    return effect_checked_trace_copy(context,effects,function,output);
}
static XrXirStatus effect_root_callable(const EffectRootSeedRecord *request,XrXirRootEffects *facts,
    XrXirRootEffectWitness *required,XrXirRootEffectWitness *unresolved,XrXirRootEffectWitness *pinned) {

    const XirMetadataDomain *module=request->domain;
    uint32_t i=request->ordinal;
    const XrXirInstruction *op=request->instruction;
    const XrXirTypeNode *signature = NULL;
    XrXirRootEffectCause cause = XR_XIR_ROOT_CAUSE_INDIRECT;
    if (op->op == XR_XIR_CALL_REQUIREMENT) {
        const XrXirInterfaceTable *table = module->types ? module->types->interfaces : NULL;
        if (!table || op->targets[0] >= table->count ||
            op->targets[1] >= table->declarations[op->targets[0]].method_count) return XR_XIR_BAD_STRUCTURE;
        signature = xr_xir_callable_signature(module->types,
            table->declarations[op->targets[0]].methods[op->targets[1]].signature);
        cause = XR_XIR_ROOT_CAUSE_REQUIREMENT;
    } else {
        signature = xr_xir_callable_signature(module->types,
            request->callable_type);
    }
    if (!signature || !xr_xir_callable_flags_valid(signature->flags)) return XR_XIR_BAD_TYPE;
    if (signature->flags & XR_XIR_CALLABLE_ROOT_REQUIRED) {
        (*facts).requires_root = true;
        effect_root_terminal(required, cause, i, UINT32_MAX);
    }
    if (signature->flags & XR_XIR_CALLABLE_ROOT_UNRESOLVED) {
        (*facts).unresolved = true;
        effect_root_terminal(unresolved, cause, i, UINT32_MAX);
    }
    if (signature->flags & XR_XIR_CALLABLE_ROOT_PINNED) {
        (*facts).requires_pinned = true;
        effect_root_terminal(pinned, cause, i, UINT32_MAX);
    }
    return XR_XIR_OK;
}
/* Only these exhaustive opcode rules have no field-dependent intrinsic
 * ROOT contribution. Unclassified opcodes retain the rejecting seed kernel;
 * a local result never stands in for complete invocation propagation. */
static bool effect_root_seed_local(XrXirOp opcode) {
    switch (opcode) {
    /* Admitted Cell/place and borrowed inputs retain their root authority. */
    case XR_XIR_VIEW_NEW: case XR_XIR_VIEW_REBORROW: case XR_XIR_VIEW_LEN:
    case XR_XIR_VIEW_GET: case XR_XIR_VIEW_SET: case XR_XIR_VIEW_COPY:
    case XR_XIR_VIEW_END: case XR_XIR_VIEW_CLEANUP: case XR_XIR_VIEW_MOVE:
    case XR_XIR_PTR_NULL: case XR_XIR_PTR_READONLY: case XR_XIR_PTR_OFFSET:
    case XR_XIR_PTR_LOAD: case XR_XIR_PTR_STORE: case XR_XIR_PTR_COPY: case XR_XIR_PTR_EQ:
    case XR_XIR_TASK_LOCAL_LOOKUP: case XR_XIR_TASK_LOCAL_PUSH: case XR_XIR_TASK_LOCAL_POP:
    case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD:
    case XR_XIR_TASK_CHECK_CANCELLED: case XR_XIR_TASK_IS_MAIN: case XR_XIR_TASK_CANCEL: case XR_XIR_TASK_POLL:
    case XR_XIR_THREAD_JOIN: case XR_XIR_THREAD_DONE:
    case XR_XIR_I64_TRY_PARSE: case XR_XIR_F64_TRY_PARSE: case XR_XIR_BOOL_TRY_PARSE: case XR_XIR_STRING_COPY_BYTES: case XR_XIR_STRING_REPLACE:
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_STRING:
    case XR_XIR_CHANNEL_TRY_SEND: case XR_XIR_CHANNEL_TRY_RECV:
    case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_RECV: case XR_XIR_CHANNEL_RECV_OR:
    case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_RECV_TIMEOUT: case XR_XIR_CHANNEL_SELECT:
    case XR_XIR_CHANNEL_NEW: case XR_XIR_CHANNEL_CAPACITY: case XR_XIR_CHANNEL_IS_CLOSED: case XR_XIR_CHANNEL_CLOSE:
    case XR_XIR_CHANNEL_PRODUCE: case XR_XIR_CHANNEL_MERGE:
    case XR_XIR_PROTECTED_SLOT_REF: case XR_XIR_PROTECTED_SLOT_READ: case XR_XIR_PROTECTED_SLOT_NEW: case XR_XIR_ATOMIC_NEW: case XR_XIR_ATOMIC_LOAD: case XR_XIR_ATOMIC_STORE:
    case XR_XIR_ATOMIC_ADD: case XR_XIR_ATOMIC_SUB: case XR_XIR_ATOMIC_FETCH_ADD:
    case XR_XIR_ATOMIC_FETCH_SUB: case XR_XIR_ATOMIC_SWAP: case XR_XIR_ATOMIC_COMPARE_EXCHANGE:
    case XR_XIR_ATOMIC_TOGGLE: case XR_XIR_ATOMIC_TO_STRING: case XR_XIR_COPY:
    case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_CONCAT_STRING:
    case XR_XIR_OUTPUT: case XR_XIR_WRITE_STREAM: case XR_XIR_PRINT:
    case XR_XIR_ADD_INT: case XR_XIR_EQ_INT: case XR_XIR_LT_INT:
    case XR_XIR_CALL: case XR_XIR_SUSPEND: case XR_XIR_TASK_YIELD: case XR_XIR_GENERATOR_YIELD: case XR_XIR_THROW:
    case XR_XIR_JUMP: case XR_XIR_BRANCH: case XR_XIR_RETURN:
    case XR_XIR_LOCAL_NEW: case XR_XIR_LOCAL_READ: case XR_XIR_LOCAL_WRITE:
    case XR_XIR_SCALAR_LOCAL_NEW: case XR_XIR_SCALAR_LOCAL_READ: case XR_XIR_SCALAR_LOCAL_WRITE:
    case XR_XIR_OWNED_LOCAL_NEW: case XR_XIR_OWNED_LOCAL_READ: case XR_XIR_OWNED_LOCAL_WRITE:
    case XR_XIR_SUB_INT: case XR_XIR_MUL_INT: case XR_XIR_DIV_INT:
    case XR_XIR_REM_INT: case XR_XIR_NE_INT: case XR_XIR_LE_INT:
    case XR_XIR_GT_INT: case XR_XIR_GE_INT: case XR_XIR_AND_INT:
    case XR_XIR_OR_INT: case XR_XIR_XOR_INT: case XR_XIR_SHL_INT:
    case XR_XIR_SHR_INT: case XR_XIR_PHI: case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF:
    case XR_XIR_CELL_TAKE: case XR_XIR_VALUE_TAKE: case XR_XIR_CELL_NEW_TAKE: case XR_XIR_CELL_WRITE_TAKE: case XR_XIR_CELL_NEW: case XR_XIR_CELL_READ: case XR_XIR_CELL_WRITE: case XR_XIR_CELL_STRING_APPEND:
    case XR_XIR_CELL_PROJECT:
    case XR_XIR_CONVERT_NUMBER: case XR_XIR_CONST_FLOAT: case XR_XIR_NEG_FLOAT:
    case XR_XIR_EQ_FLOAT: case XR_XIR_NE_FLOAT: case XR_XIR_LT_FLOAT:
    case XR_XIR_LE_FLOAT: case XR_XIR_GT_FLOAT: case XR_XIR_GE_FLOAT:
    case XR_XIR_CELL_PLACE: case XR_XIR_MAP_NEW: case XR_XIR_MAP_LITERAL: case XR_XIR_SET_NEW: case XR_XIR_MAP_GET: case XR_XIR_MAP_INDEX: case XR_XIR_HASH_KEYS: case XR_XIR_HASH_VALUES: case XR_XIR_MAP_ENTRIES: case XR_XIR_HASH_CONTAINS:
    case XR_XIR_HASH_KEY_AT: case XR_XIR_MAP_VALUE_AT:
    case XR_XIR_MAP_CONTAINS_VALUE:
    case XR_XIR_SET_UNION: case XR_XIR_SET_INTERSECTION: case XR_XIR_SET_DIFFERENCE:
    case XR_XIR_SET_SYMMETRIC_DIFFERENCE: case XR_XIR_SET_IS_SUBSET: case XR_XIR_SET_IS_SUPERSET:
    case XR_XIR_HASH_LEN: case XR_XIR_MAP_SET: case XR_XIR_SET_ADD: case XR_XIR_HASH_DELETE: case XR_XIR_HASH_CLEAR:
    case XR_XIR_ARRAY_NEW: case XR_XIR_ARRAY_GET:
    case XR_XIR_ARRAY_SET: case XR_XIR_CLASS_ARRAY_SHIFT: case XR_XIR_ARRAY_PUSH: case XR_XIR_ARRAY_LEN:
    case XR_XIR_ADD_FLOAT: case XR_XIR_SUB_FLOAT: case XR_XIR_MUL_FLOAT:
    case XR_XIR_DIV_FLOAT: case XR_XIR_STRUCT_NEW: case XR_XIR_STRUCT_GET:
    case XR_XIR_STRUCT_SET: case XR_XIR_LOCAL_UNINIT: case XR_XIR_STRING_LEN:
    case XR_XIR_EQ_STRING: case XR_XIR_NE_STRING: case XR_XIR_CALL_INTRINSIC:
    case XR_XIR_STRING_INDEX_OF:
    case XR_XIR_STRING_LAST_INDEX_OF: case XR_XIR_ENUM_NEW: case XR_XIR_ENUM_TAG:
    case XR_XIR_ENUM_GET: case XR_XIR_PANIC_ERROR: case XR_XIR_MATCH_FAIL: case XR_XIR_ERROR_ERASE:
    case XR_XIR_INVOKE: case XR_XIR_INVOKE_JSON_PARSE: case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_ERROR:
    case XR_XIR_ERROR_IS: case XR_XIR_ERROR_NARROW: case XR_XIR_PANIC_CATCH:
    case XR_XIR_PANIC_CODE: case XR_XIR_PANIC_MESSAGE: case XR_XIR_PANIC_REPLACED_ERROR: case XR_XIR_CLEANUP_REGISTER:
    case XR_XIR_CLEANUP_LEAVE: case XR_XIR_CLEANUP_ERROR: case XR_XIR_CELL_LOCAL_WRITE:
    case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_PLACE_READ:
    case XR_XIR_PLACE_WRITE: case XR_XIR_FUNCTION_WEAKEN: case XR_XIR_CLASS_NEW:
    case XR_XIR_CLASS_GET: case XR_XIR_CLASS_SET: case XR_XIR_CALL_DEFAULT:
    case XR_XIR_INVOKE_DEFAULT: case XR_XIR_ASSERT_CONDITION: case XR_XIR_INVOKE_DISCARD:
    case XR_XIR_EQUAL: case XR_XIR_JSON_NULL: case XR_XIR_JSON_VALUE_INJECT: case XR_XIR_JSON_DECODE_SCALAR:
    case XR_XIR_JSON_DECODE_OBJECT: case XR_XIR_JSON_DECODE_VALUE: case XR_XIR_JSON_PARSE_WITH_REST:
    case XR_XIR_DATA_UNION_INJECT: case XR_XIR_DATA_UNION_IS: case XR_XIR_DATA_UNION_GET:
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME:
    case XR_XIR_CLOCK_NANOS: case XR_XIR_UTC_OFFSET_AT: case XR_XIR_TIMER_AFTER_MS:
    case XR_XIR_TO_STRING: case XR_XIR_OBJECT_PLACE: case XR_XIR_ARRAY_REPEAT:
    case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_NULLABLE_UNWRAP: case XR_XIR_CONST_RUNE:
    case XR_XIR_RUNE_IS_LETTER:
    case XR_XIR_RUNE_IS_NUMBER:
    case XR_XIR_RUNE_IS_ALPHANUMERIC:
    case XR_XIR_RUNE_IS_WHITESPACE: case XR_XIR_RUNE_TO_INTEGER: case XR_XIR_INTEGER_TO_RUNE: case XR_XIR_LT_STRING:
    case XR_XIR_LE_STRING: case XR_XIR_GT_STRING: case XR_XIR_GE_STRING:
    case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN:
    case XR_XIR_FIXED_ARRAY_UPDATE: case XR_XIR_STRING_RUNES:
    case XR_XIR_SCOPE_BEGIN: case XR_XIR_SCOPE_JOIN: case XR_XIR_TUPLE_NEW: case XR_XIR_TUPLE_FIELD: case XR_XIR_GO: case XR_XIR_SCOPED_GO: case XR_XIR_GO_BACKGROUND: case XR_XIR_GENERATOR_NEW:
    /* Any task may start a pinned one; the runtime creates its thread. */
    case XR_XIR_GO_PINNED: case XR_XIR_SCOPED_GO_PINNED: case XR_XIR_GO_PINNED_BACKGROUND:
    case XR_XIR_TASK_TIMEOUT:
    case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH: case XR_XIR_ITERATOR_CLOSE: case XR_XIR_TASK_AWAIT: case XR_XIR_TASK_AWAIT_RESULT: case XR_XIR_RANGE_CHECK: case XR_XIR_INDEX_CHECK: case XR_XIR_ARRAY_CAPACITY:
    case XR_XIR_ARRAY_WITH_CAPACITY: case XR_XIR_BYTE_ARRAY_APPEND: case XR_XIR_BYTE_ARRAY_REPEAT: case XR_XIR_ARRAY_RESERVE:
        return true;
    default:return false;
    }
}

/* Explicit classification makes a newly executing opcode fail closed until its
 * authority rule is recorded, even when control effects already know it. */
static XrXirStatus effect_root_seed_output(const EffectRootSeedRecord *request,XrXirRootEffects *facts,
    XrXirRootEffectWitness *required,XrXirRootEffectWitness *unresolved,XrXirRootEffectWitness *pinned,
    const XrXirCompileContext *work,XirReadScratch *memory) {
    if (!request || !request->domain || !request->instruction || !facts || !required || !unresolved || !pinned ||
        request->function>=request->domain->function_count)
        return XR_XIR_BAD_STRUCTURE;
    uint32_t i=request->ordinal;
    const XrXirInstruction *op=request->instruction;
    if (effect_root_seed_local(op->op)) return XR_XIR_OK;
    switch (op->op) {
    case XR_XIR_GO_MAIN: case XR_XIR_SCOPED_GO_MAIN: case XR_XIR_GO_MAIN_BACKGROUND:
        facts->requires_root = true;
        effect_root_terminal(required,XR_XIR_ROOT_CAUSE_MAIN_SPAWN,i,UINT32_MAX);
        return XR_XIR_OK;
    case XR_XIR_SLOT_LOAD: case XR_XIR_SLOT_PLACE: case XR_XIR_SLOT_STORE:
        return effect_root_slot(request,facts,required,work,memory);
    case XR_XIR_SLOT_INIT: case XR_XIR_SLOT_GROUP_INIT: {
        uint32_t slot = op->op == XR_XIR_SLOT_GROUP_INIT ?
            (uint32_t)((uint64_t)op->immediate >> 32) : (uint32_t)op->immediate;
        (*facts).requires_root = true;
        effect_root_terminal(required,XR_XIR_ROOT_CAUSE_INITIALIZER,i,slot);
        return XR_XIR_OK;
    }
    case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT: case XR_XIR_CALL_REQUIREMENT:
        return effect_root_callable(request,facts,required,unresolved,pinned);
    default: return XR_XIR_BAD_STRUCTURE;
    }
}
/* Each node is queued once. Equal-distance parent choices can improve without
 * requeueing because descendants refer to the same node and fixed distance. */

/* Constant propagation follows only its authenticated constant forest. The
 * public choice still uses the original ordering across both domains. */
