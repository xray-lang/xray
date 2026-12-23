/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_check_access.inc.c - Hidden storage access seeds on numeric equations
 */
/* Only explicit value/local/Cell operations have no hidden module source.
 * Native, child execution and any new opcode need their own access facts. */
static bool effect_default_access_local(const XrXirFunction *function,
    const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_EQUAL: {
        XrXirType type=xr_xir_operand_type(function,op->args[0]);
        /* Concrete primitive equality cannot invoke code or inspect a referent.
         * Constructed and parameter types retain their conservative access seed. */
        return (type==XR_XIR_BOOL || type==XR_XIR_RUNE || xr_xir_type_is_number(type)) &&
            xr_xir_operand_type(function,op->args[1])==type && op->type==XR_XIR_BOOL &&
            (op->immediate==0 || op->immediate==1);
    }
    case XR_XIR_CLEANUP_ENTER: case XR_XIR_CLEANUP_ENTER_ERROR: case XR_XIR_CLEANUP_EXIT: case XR_XIR_CLEANUP_ABANDON: case XR_XIR_UNWIND:
    case XR_XIR_TASK_LOCAL_LOOKUP: case XR_XIR_TASK_LOCAL_PUSH: case XR_XIR_TASK_LOCAL_POP:
    case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD:
    case XR_XIR_TASK_QUERY: case XR_XIR_TASK_CANCEL: case XR_XIR_TASK_POLL:
    case XR_XIR_THREAD_JOIN: case XR_XIR_THREAD_DONE:
    case XR_XIR_CONST_BOOL: case XR_XIR_CONST_INT: case XR_XIR_CONST_FLOAT:
    case XR_XIR_CONST_STRING: case XR_XIR_CONST_RUNE: case XR_XIR_COPY:
    case XR_XIR_SCALAR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_CONCAT_STRING:
    case XR_XIR_ADD_INT: case XR_XIR_SUB_INT: case XR_XIR_MUL_INT: case XR_XIR_DIV_INT:
    case XR_XIR_REM_INT: case XR_XIR_EQ_INT: case XR_XIR_NE_INT: case XR_XIR_LT_INT:
    case XR_XIR_LE_INT: case XR_XIR_GT_INT: case XR_XIR_GE_INT: case XR_XIR_AND_INT:
    case XR_XIR_OR_INT: case XR_XIR_XOR_INT: case XR_XIR_SHL_INT: case XR_XIR_SHR_INT:
    case XR_XIR_ADD_FLOAT: case XR_XIR_SUB_FLOAT: case XR_XIR_MUL_FLOAT: case XR_XIR_DIV_FLOAT:
    case XR_XIR_NEG_FLOAT: case XR_XIR_EQ_FLOAT: case XR_XIR_NE_FLOAT: case XR_XIR_LT_FLOAT:
    case XR_XIR_LE_FLOAT: case XR_XIR_GT_FLOAT: case XR_XIR_GE_FLOAT: case XR_XIR_CONVERT_NUMBER:
    case XR_XIR_CALL: case XR_XIR_INVOKE: case XR_XIR_INVOKE_JSON_PARSE: case XR_XIR_JSON_DECODE_SCALAR:
    case XR_XIR_JSON_DECODE_OBJECT: case XR_XIR_JSON_DECODE_VALUE: case XR_XIR_JSON_PARSE_WITH_REST:
    case XR_XIR_CALL_DEFAULT: case XR_XIR_INVOKE_DEFAULT:
    case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_ERROR: case XR_XIR_INVOKE_DISCARD:
    case XR_XIR_JUMP: case XR_XIR_BRANCH: case XR_XIR_RETURN: case XR_XIR_THROW:
    case XR_XIR_LOCAL_NEW: case XR_XIR_LOCAL_READ: case XR_XIR_LOCAL_WRITE: case XR_XIR_LOCAL_UNINIT:
    case XR_XIR_SCALAR_LOCAL_NEW: case XR_XIR_SCALAR_LOCAL_READ: case XR_XIR_SCALAR_LOCAL_WRITE:
    case XR_XIR_OWNED_LOCAL_NEW: case XR_XIR_OWNED_LOCAL_READ: case XR_XIR_OWNED_LOCAL_WRITE:
    case XR_XIR_PHI: case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF: case XR_XIR_FUNCTION_WEAKEN:
    case XR_XIR_CELL_TAKE: case XR_XIR_VALUE_TAKE: case XR_XIR_CELL_NEW_TAKE: case XR_XIR_CELL_WRITE_TAKE: case XR_XIR_CELL_NEW: case XR_XIR_CELL_READ: case XR_XIR_CELL_WRITE: case XR_XIR_CELL_LOCAL_WRITE:
    case XR_XIR_CELL_PLACE: case XR_XIR_CELL_PROJECT: case XR_XIR_OBJECT_PLACE:
    case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_PLACE_READ: case XR_XIR_PLACE_WRITE:
    case XR_XIR_ARRAY_NEW: case XR_XIR_ARRAY_GET: case XR_XIR_ARRAY_SET: case XR_XIR_CLASS_ARRAY_SHIFT: case XR_XIR_ARRAY_PUSH:
    case XR_XIR_ARRAY_LEN: case XR_XIR_ARRAY_REPEAT: case XR_XIR_ARRAY_CAPACITY:
    case XR_XIR_ARRAY_WITH_CAPACITY: case XR_XIR_BYTE_ARRAY_APPEND: case XR_XIR_BYTE_ARRAY_REPEAT: case XR_XIR_ARRAY_RESERVE: case XR_XIR_CELL_STRING_APPEND:
    case XR_XIR_STRING_LEN: case XR_XIR_EQ_STRING: case XR_XIR_NE_STRING: case XR_XIR_LT_STRING:
    case XR_XIR_LE_STRING: case XR_XIR_GT_STRING: case XR_XIR_GE_STRING:
    case XR_XIR_RUNE_IS_LETTER:
    case XR_XIR_RUNE_IS_NUMBER:
    case XR_XIR_RUNE_IS_ALPHANUMERIC:
    case XR_XIR_RUNE_IS_WHITESPACE: case XR_XIR_RUNE_TO_INTEGER: case XR_XIR_INTEGER_TO_RUNE:
    case XR_XIR_STRUCT_NEW: case XR_XIR_STRUCT_GET: case XR_XIR_STRUCT_SET:
    case XR_XIR_ENUM_NEW: case XR_XIR_ENUM_TAG: case XR_XIR_ENUM_GET:
    case XR_XIR_CLASS_NEW: case XR_XIR_CLASS_GET: case XR_XIR_CLASS_SET:
    case XR_XIR_NULLABLE_NONE: case XR_XIR_NULLABLE_SOME: case XR_XIR_NULLABLE_UNWRAP:
    case XR_XIR_DATA_UNION_IS: case XR_XIR_DATA_UNION_GET:
    case XR_XIR_FIXED_ARRAY_NEW: case XR_XIR_FIXED_ARRAY_GET: case XR_XIR_FIXED_ARRAY_LEN:
    case XR_XIR_FIXED_ARRAY_UPDATE:
    case XR_XIR_NULLABLE_IS_SOME: case XR_XIR_TUPLE_NEW: case XR_XIR_TUPLE_FIELD:
    case XR_XIR_VIEW_NEW: case XR_XIR_VIEW_REBORROW: case XR_XIR_VIEW_LEN: case XR_XIR_VIEW_GET:
    case XR_XIR_VIEW_SET: case XR_XIR_VIEW_COPY: case XR_XIR_VIEW_END: case XR_XIR_VIEW_CLEANUP: case XR_XIR_VIEW_MOVE: case XR_XIR_RELEASE:
    case XR_XIR_ERROR_ERASE: case XR_XIR_ERROR_IS: case XR_XIR_ERROR_NARROW:
    case XR_XIR_PANIC_ERROR: case XR_XIR_MATCH_FAIL: case XR_XIR_ASSERT_CONDITION:
        return true;
    default: return false;
    }
}
/* Operations on immutable values. Strings, numbers and enums without a
 * payload own no storage that a loan can name, so reading, comparing or
 * printing them cannot reach one. */
static bool effect_default_access_value(const XrXirTypes *types, const XrXirFunction *function,
    const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_CALL_INTRINSIC: case XR_XIR_STRING_INDEX_OF: case XR_XIR_STRING_LAST_INDEX_OF:
        return true;
    case XR_XIR_TO_STRING: case XR_XIR_EQUAL: {
        XrXirType type = xr_xir_operand_type(function, op->args[0]);
        if (type == XR_XIR_STRING || type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type))
            return true;
        if (op->op == XR_XIR_TO_STRING || !xr_xir_type_is_enum(types, type)) return false;
        return !xr_xir_type_node(types, type)->nominal.field_count;
    }
    default: return false;
    }
}
static bool effect_default_access_scalar_slot(const XrXirModule *module,uint32_t function,
    const XrXirInstruction *op) {
    const XrXirDeclarations *d=module->declarations;
    if(op->op!=XR_XIR_SLOT_LOAD || !d || !d->functions || !d->slots ||
        function>=module->function_count || op->immediate<0 || (uint64_t)op->immediate>=d->slot_count)
        return false;
    const XrXirSlot *slot=&d->slots[op->immediate];
    bool scalar=slot->type==XR_XIR_BOOL || slot->type==XR_XIR_RUNE || slot->type==XR_XIR_STRING ||
        xr_xir_type_is_number(slot->type);
    /* Loading an immutable scalar has no referent that can overlap a loan.
     * Declaration, import, initialization and ordinary ROOT checks still apply. */
    return scalar && !slot->mutable && op->type==slot->type &&
        xr_xir_module_imports(d,d->functions[function].module,slot->module);
}
