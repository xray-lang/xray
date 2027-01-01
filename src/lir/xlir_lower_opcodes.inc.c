/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_opcodes.inc.c - Operation and terminator selection
 *
 * KEY CONCEPT:
 *   Admission and emission share the supported instruction vocabulary.
 */
static XrLirOp lower_terminator_op(XrXirOp op) {
    switch (op) {
        case XR_XIR_RETURN: return XR_LIR_RET;
        case XR_XIR_JUMP:
        case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH: case XR_XIR_ITERATOR_CLOSE:
            return XR_LIR_BR;
        case XR_XIR_BRANCH: return XR_LIR_CONDBR;
        case XR_XIR_INVOKE: return XR_LIR_INVOKE;
        case XR_XIR_INVOKE_INDIRECT: return XR_LIR_INVOKE_INDIRECT;
        case XR_XIR_TASK_AWAIT: return XR_LIR_TASK_AWAIT;
        case XR_XIR_TASK_AWAIT_RESULT: return XR_LIR_TASK_WAIT_RESULT;
        case XR_XIR_SCOPE_JOIN: return XR_LIR_SCOPE_JOIN;
        case XR_XIR_THROW: return XR_LIR_RETURN_ERROR;
        case XR_XIR_PANIC_ERROR: case XR_XIR_MATCH_FAIL: return XR_LIR_PANIC_ERROR;
        case XR_XIR_UNWIND: return XR_LIR_FAIL_RETURN;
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

/* The three predicates share one operation, whose selector follows the runtime. */
static uint32_t lower_string_test_selector(int64_t operation) {
    switch (operation) {
    case XR_NATIVE_OPERATION_STRING_CONTAINS: return 0;
    case XR_NATIVE_OPERATION_STRING_STARTS_WITH: return 1;
    case XR_NATIVE_OPERATION_STRING_ENDS_WITH: return 2;
    default: return UINT32_MAX;
    }
}

static XrLirOp lower_intrinsic_operation(const XrXirInstruction *instruction) {
    if (instruction->immediate == XR_NATIVE_OPERATION_STRING_SLICE)
        return instruction->type == XR_XIR_STRING && instruction->args[1] == 3 ? XR_LIR_STRING_SLICE : XR_LIR_OP_INVALID;
    if (lower_string_test_selector(instruction->immediate) != UINT32_MAX)
        return instruction->type == XR_XIR_BOOL && instruction->args[1] == 2 ? XR_LIR_STRING_TEST : XR_LIR_OP_INVALID;
    return XR_LIR_OP_INVALID;
}

static bool lower_known(const XrXirInstruction *instruction) {
    switch (instruction->op) {
        case XR_XIR_CALL_INTRINSIC: return lower_intrinsic_operation(instruction) != XR_LIR_OP_INVALID;
        case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_DISCARD: case XR_XIR_INVOKE_ERROR:
        case XR_XIR_CLEANUP_ENTER: case XR_XIR_CLEANUP_ENTER_ERROR:
        case XR_XIR_CLEANUP_EXIT: case XR_XIR_CLEANUP_ABANDON: case XR_XIR_UNWIND: case XR_XIR_RELEASE:
            return true;
        case XR_XIR_STRUCT_NEW: case XR_XIR_STRUCT_GET:
        case XR_XIR_CLASS_NEW: case XR_XIR_CLASS_GET:
        case XR_XIR_OBJECT_PLACE: case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE:
        case XR_XIR_PLACE_BORROW:
        case XR_XIR_CLASS_SET: case XR_XIR_FUNCTION_REF: case XR_XIR_FUNCTION_WEAKEN: case XR_XIR_CALL_INDIRECT:
        case XR_XIR_RANGE_CHECK: case XR_XIR_INDEX_CHECK:
        case XR_XIR_ASSERT_CONDITION:
        case XR_XIR_TUPLE_NEW: case XR_XIR_TUPLE_FIELD:
        case XR_XIR_RANGE_BORROW: case XR_XIR_RANGE_COPY: case XR_XIR_BORROW_END:
        case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME:
        case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_NULLABLE_UNWRAP:
        case XR_XIR_JSON_NULL: case XR_XIR_JSON_VALUE_INJECT:
        case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN:
        case XR_XIR_FIXED_ARRAY_UPDATE:
        case XR_XIR_ARRAY_NEW: case XR_XIR_STRING_COPY_BYTES:
        case XR_XIR_BYTE_ARRAY_APPEND: case XR_XIR_BYTE_ARRAY_REPEAT: case XR_XIR_ARRAY_CUT:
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
        case XR_XIR_ARRAY_PUSH:
        case XR_XIR_SLOT_PLACE:
        case XR_XIR_PLACE_READ:
        case XR_XIR_PLACE_WRITE:
        case XR_XIR_PLACE_INIT:
        case XR_XIR_STRING_APPEND:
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
        case XR_XIR_ATOMIC_FETCH_SUB: case XR_XIR_ATOMIC_SWAP: case XR_XIR_ATOMIC_TO_STRING:
        case XR_XIR_CHANNEL_NEW: case XR_XIR_CHANNEL_TRY_SEND: case XR_XIR_CHANNEL_TRY_RECV:
        case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_RECV_TIMEOUT:
        case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_RECV: case XR_XIR_CHANNEL_RECV_OR: case XR_XIR_CHANNEL_SELECT:
        case XR_XIR_TASK_LOCAL_LOOKUP: case XR_XIR_TASK_LOCAL_PUSH: case XR_XIR_TASK_LOCAL_POP:
        case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD: case XR_XIR_WEAK_UPGRADE:
        case XR_XIR_TASK_POLL: case XR_XIR_TASK_CANCEL: case XR_XIR_TASK_QUERY: case XR_XIR_TASK_TIMEOUT:
        case XR_XIR_THREAD_JOIN: case XR_XIR_THREAD_DONE:
        case XR_XIR_TASK_YIELD:
        case XR_XIR_CHANNEL_CAPACITY: case XR_XIR_CHANNEL_IS_CLOSED: case XR_XIR_CHANNEL_CLOSE:
        case XR_XIR_CHANNEL_PRODUCE: case XR_XIR_CHANNEL_MERGE:
        case XR_XIR_PRINT:
        case XR_XIR_PHI:
        case XR_XIR_PLACE_TAKE: case XR_XIR_VALUE_TAKE:
        case XR_XIR_LOCAL_NEW:
        case XR_XIR_LOCAL_UNINIT:
        case XR_XIR_DATA_UNION_INJECT:
        case XR_XIR_DATA_UNION_IS: case XR_XIR_DATA_UNION_GET:
        case XR_XIR_ENUM_NEW: case XR_XIR_ENUM_TAG: case XR_XIR_ENUM_GET:
            return true;
        default:
            return lower_terminator_op(instruction->op) != XR_LIR_OP_INVALID;
    }
}
