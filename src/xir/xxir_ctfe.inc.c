/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe.inc.c - Bounded compiler execution through the shared scalar step
 *
 * KEY CONCEPT:
 *   Admission inspects actual operations, not promises of effect absence.
 *   The frame and temporary values use the artifact's retained memory owner.
 */
static XrXirCtfeStatus ctfe_compile_status(XrXirStatus status) {
    if (status == XR_XIR_OK) return XR_XIR_CTFE_OK;
    if (status == XR_XIR_BUDGET) return XR_XIR_CTFE_COMPLEXITY_LIMIT;
    if (status == XR_XIR_MEMORY_LIMIT) return XR_XIR_CTFE_MEMORY_LIMIT;
    if (status == XR_XIR_OVERFLOW) return XR_XIR_CTFE_OVERFLOW;
    if (status == XR_XIR_CANCELLED) return XR_XIR_CTFE_CANCELLED;
    if (status == XR_XIR_DEADLINE) return XR_XIR_CTFE_DEADLINE;
    if (status == XR_XIR_CLOCK_FAILURE) return XR_XIR_CTFE_CLOCK_FAILURE;
    if (status == XR_XIR_OUT_OF_MEMORY) return XR_XIR_CTFE_OUT_OF_MEMORY;
    return XR_XIR_CTFE_BAD_ARTIFACT;
}
static XrXirCtfeStatus ctfe_control_poll(XrCompileRequestControl *control) {
    if (!control) return XR_XIR_CTFE_OK;
    switch (xr_compile_request_control_poll(control)) {
    case XR_COMPILE_RESOURCE_OK:return XR_XIR_CTFE_OK;
    case XR_COMPILE_RESOURCE_CANCELLED:return XR_XIR_CTFE_CANCELLED;
    case XR_COMPILE_RESOURCE_DEADLINE:return XR_XIR_CTFE_DEADLINE;
    case XR_COMPILE_RESOURCE_CLOCK_FAILURE:return XR_XIR_CTFE_CLOCK_FAILURE;
    case XR_COMPILE_RESOURCE_OVERFLOW:return XR_XIR_CTFE_OVERFLOW;
    default:return XR_XIR_CTFE_BAD_ARGUMENT;
    }
}
static bool ctfe_scalar_type(XrXirType type) {
    return type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type);
}
static bool ctfe_parameter_type(XrXirType type) {
    return ctfe_scalar_type(type) || type == XR_XIR_STRING;
}
static bool ctfe_result_type(XrXirType type) {
    return type == XR_XIR_UNIT || ctfe_parameter_type(type);
}
/* Unit is a result with no scalar slot, never a value argument. */
static bool ctfe_result_value(const XrXirValue *value, XrXirType type, const XrXirTypeArena *arena) {
    return value && (type == XR_XIR_UNIT ?
        (!value->type && !value->reserved && !value->payload) :
        xr_xir_value_argument(value, arena, type));
}

#include "xxir_ctfe_types.inc.c"
#include "xxir_ctfe_owned.inc.c"
#include "xxir_ctfe_float.inc.c"

static bool ctfe_opcode_admitted(XrXirOp op) {
    switch (op) {
    case XR_XIR_ASSERT_CONDITION: case XR_XIR_PANIC_ERROR: case XR_XIR_MATCH_FAIL: return true;
    case XR_XIR_CONST_FLOAT: case XR_XIR_CONST_RUNE: case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: return true;
    case XR_XIR_THROW: case XR_XIR_ERROR_ERASE: case XR_XIR_ERROR_IS: case XR_XIR_ERROR_NARROW:
    case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_ERROR: case XR_XIR_INVOKE_DISCARD:
    case XR_XIR_FUNCTION_REF: case XR_XIR_FUNCTION_WEAKEN: return true;
    case XR_XIR_SCALAR_COPY: case XR_XIR_CONVERT_NUMBER:
    case XR_XIR_RUNE_IS_LETTER:
    case XR_XIR_RUNE_IS_NUMBER:
    case XR_XIR_RUNE_IS_ALPHANUMERIC:
    case XR_XIR_RUNE_IS_WHITESPACE: case XR_XIR_RUNE_TO_INTEGER: case XR_XIR_INTEGER_TO_RUNE:
    case XR_XIR_LOCAL_NEW: return true;
    case XR_XIR_RANGE_BORROW: case XR_XIR_BORROW_END: case XR_XIR_RELEASE: return true;
    case XR_XIR_PLACE_BORROW: case XR_XIR_STRING_APPEND: return true;
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME:
    case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_NULLABLE_UNWRAP:
    case XR_XIR_ARRAY_NEW: case XR_XIR_ARRAY_REPEAT: case XR_XIR_ARRAY_GET: case XR_XIR_ARRAY_LEN:
    case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN: case XR_XIR_FIXED_ARRAY_UPDATE:
    case XR_XIR_ARRAY_SET: case XR_XIR_ARRAY_PUSH: case XR_XIR_ARRAY_CUT: case XR_XIR_ARRAY_CAPACITY:
    case XR_XIR_ARRAY_WITH_CAPACITY: case XR_XIR_ARRAY_RESERVE: case XR_XIR_INDEX_PLACE: case XR_XIR_FIELD_PLACE:
    case XR_XIR_PLACE_READ: case XR_XIR_PLACE_WRITE:
    case XR_XIR_TUPLE_NEW: case XR_XIR_TUPLE_FIELD:
    case XR_XIR_CLASS_NEW: case XR_XIR_CLASS_GET: case XR_XIR_CLASS_SET: case XR_XIR_OBJECT_PLACE:
    case XR_XIR_STRUCT_NEW: case XR_XIR_STRUCT_GET: case XR_XIR_STRUCT_SET:
    case XR_XIR_ENUM_NEW: case XR_XIR_ENUM_TAG: case XR_XIR_ENUM_GET:
    case XR_XIR_JSON_NULL: case XR_XIR_JSON_VALUE_INJECT: return true;
    case XR_XIR_CONST_STRING: case XR_XIR_CONCAT_STRING: case XR_XIR_STRING_LEN: case XR_XIR_TO_STRING:
    case XR_XIR_I64_TRY_PARSE: case XR_XIR_F64_TRY_PARSE: case XR_XIR_BOOL_TRY_PARSE: case XR_XIR_STRING_COPY_BYTES: case XR_XIR_STRING_REPLACE:
    case XR_XIR_EQ_STRING: case XR_XIR_NE_STRING:
    case XR_XIR_LT_STRING: case XR_XIR_LE_STRING: case XR_XIR_GT_STRING: case XR_XIR_GE_STRING:
    case XR_XIR_CALL_INTRINSIC:
    case XR_XIR_STRING_INDEX_OF: case XR_XIR_STRING_LAST_INDEX_OF: return true;
    case XR_XIR_VALUE_TAKE: case XR_XIR_OWNED_RETAIN: return true;
    case XR_XIR_LOCAL_UNINIT: return true;
    case XR_XIR_NEG_FLOAT: return true;
    case XR_XIR_EQ_FLOAT: case XR_XIR_NE_FLOAT: case XR_XIR_LT_FLOAT: case XR_XIR_LE_FLOAT:
    case XR_XIR_GT_FLOAT: case XR_XIR_GE_FLOAT: case XR_XIR_ADD_FLOAT: case XR_XIR_SUB_FLOAT:
    case XR_XIR_MUL_FLOAT: case XR_XIR_DIV_FLOAT: return true;
    case XR_XIR_EQUAL: return true;
    case XR_XIR_RANGE_CHECK: case XR_XIR_INDEX_CHECK: return true;
    case XR_XIR_ADD_INT: case XR_XIR_SUB_INT: case XR_XIR_MUL_INT:
    case XR_XIR_DIV_INT: case XR_XIR_REM_INT: case XR_XIR_AND_INT:
    case XR_XIR_OR_INT: case XR_XIR_XOR_INT: case XR_XIR_SHL_INT:
    case XR_XIR_SHR_INT: case XR_XIR_EQ_INT: case XR_XIR_NE_INT:
    case XR_XIR_LT_INT: case XR_XIR_LE_INT: case XR_XIR_GT_INT:
    case XR_XIR_GE_INT: return true;
    case XR_XIR_JUMP: case XR_XIR_PHI: return true;
    case XR_XIR_BRANCH: case XR_XIR_RETURN: return true;
    case XR_XIR_CLEANUP_ENTER: case XR_XIR_CLEANUP_ENTER_ERROR: case XR_XIR_CLEANUP_EXIT:
    case XR_XIR_CLEANUP_ABANDON: case XR_XIR_UNWIND: return true;
    default: return false;
    }
}
/* Local writes produce Unit but keep ordinary fallthrough control flow. */
static bool ctfe_unit_result(XrXirOp op) {
    return op == XR_XIR_CLEANUP_EXIT || op == XR_XIR_CLEANUP_ABANDON || op == XR_XIR_UNWIND ||
        op == XR_XIR_BORROW_END || op == XR_XIR_RELEASE || op == XR_XIR_CLASS_SET || op == XR_XIR_ASSERT_CONDITION || op == XR_XIR_PANIC_ERROR || op == XR_XIR_MATCH_FAIL || op == XR_XIR_THROW || op == XR_XIR_INVOKE_DISCARD || op == XR_XIR_STRUCT_SET || op == XR_XIR_RANGE_CHECK || op == XR_XIR_INDEX_CHECK || op == XR_XIR_PLACE_WRITE || op == XR_XIR_ARRAY_SET || op == XR_XIR_ARRAY_PUSH ||
        op == XR_XIR_ARRAY_CUT || op == XR_XIR_JUMP || op == XR_XIR_BRANCH || op == XR_XIR_RETURN ||
        op == XR_XIR_STRING_APPEND;
}

#include "xxir_ctfe_calls.inc.c"
