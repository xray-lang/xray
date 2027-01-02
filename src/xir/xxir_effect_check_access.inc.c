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
    case XR_XIR_CONTEXT_CAPTURE: case XR_XIR_CONTEXT_SPREAD: case XR_XIR_WEAK_UPGRADE:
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
    case XR_XIR_CALL: case XR_XIR_INVOKE:
    case XR_XIR_CALL_DEFAULT: case XR_XIR_INVOKE_DEFAULT:
    case XR_XIR_INVOKE_RESULT: case XR_XIR_INVOKE_ERROR: case XR_XIR_INVOKE_DISCARD:
    case XR_XIR_JUMP: case XR_XIR_BRANCH: case XR_XIR_RETURN: case XR_XIR_THROW:
    case XR_XIR_LOCAL_NEW: case XR_XIR_LOCAL_UNINIT:
    case XR_XIR_PHI: case XR_XIR_FUNCTION_REF: case XR_XIR_CLASS_METHOD_REF: case XR_XIR_FUNCTION_WEAKEN:
    case XR_XIR_PLACE_TAKE: case XR_XIR_VALUE_TAKE:
    case XR_XIR_PLACE_BORROW: case XR_XIR_OBJECT_PLACE:
    case XR_XIR_FIELD_PLACE: case XR_XIR_INDEX_PLACE: case XR_XIR_UNWRAP_PLACE: case XR_XIR_PLACE_READ: case XR_XIR_PLACE_WRITE:
    case XR_XIR_PLACE_LOAN: case XR_XIR_LOAN_PLACE: case XR_XIR_LOAN_OWNER:
    case XR_XIR_ARRAY_NEW: case XR_XIR_ARRAY_GET: case XR_XIR_ARRAY_SET: case XR_XIR_ARRAY_PUSH:
    case XR_XIR_ARRAY_LEN: case XR_XIR_ARRAY_REPEAT: case XR_XIR_ARRAY_CAPACITY:
    case XR_XIR_ARRAY_WITH_CAPACITY: case XR_XIR_BYTE_ARRAY_APPEND: case XR_XIR_BYTE_ARRAY_REPEAT: case XR_XIR_ARRAY_CUT: case XR_XIR_ARRAY_RESERVE: case XR_XIR_STRING_APPEND:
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
    case XR_XIR_RANGE_BORROW: case XR_XIR_RANGE_COPY: case XR_XIR_BORROW_END: case XR_XIR_RELEASE:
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

/* An immutable slot of inline values has no shared storage that a
 * default argument could reach. Visit only complete record layouts.
 * A repeated field can double the work at every level, so bound both
 * depth and total visits and keep the unknown seed on exhaustion. */
static bool effect_default_inline_value(const XrXirTypes *types, XrXirType type,
    uint32_t depth, uint32_t *visits) {
    if (!*visits) return false;
    --*visits;
    if (xir_type_plain(type)) return true;
    if (!depth || !xr_xir_type_is_struct(types, type)) return false;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    const XrXirNominalType *record = &node->nominal;
    const XrXirNominalTable *table = types->nominals;
    uint32_t index = record->declaration;
    const XrXirNominalDeclaration *d = table->declarations ? &table->declarations[index] : NULL;
    const XrXirNominalIdentity *id = d ? NULL : &table->identities[index];
    if (node->parameter_span || (d ? d->native.native_id : id->native.native_id) ||
        ((d ? d->flags : id->flags) & XR_XIR_NOMINAL_MOVE_ONLY) ||
        record->field_count != (d ? d->field_count : id->field_count) ||
        (record->field_count && !record->fields)) return false;
    for (uint32_t f = 0; f < record->field_count; ++f)
        if (!effect_default_inline_value(types, record->fields[f], depth - 1, visits)) return false;
    return true;
}

/* Mutable slots have precise ACCESS and WRITE terms. Keep any other reason
 * that a body cannot be treated as local, even when it also touches a slot. */
enum { EFFECT_ACCESS_SLOT = 1u, EFFECT_ACCESS_UNKNOWN = 2u };
static uint8_t effect_default_hidden_access(const XrXirModule *module, uint32_t function,
    const XrXirInstruction *op) {
    const XrXirDeclarations *d = module->declarations;
    if (op->op != XR_XIR_SLOT_PLACE || !d || !d->functions || !d->slots ||
        function >= module->function_count || op->immediate < 0 || (uint64_t)op->immediate >= d->slot_count)
        return EFFECT_ACCESS_UNKNOWN;
    const XrXirSlot *slot = &d->slots[op->immediate];
    uint32_t from = d->functions[function].module;
    if (!d->modules || from >= d->module_count || slot->module >= d->module_count ||
        !xr_xir_module_imports(d, from, slot->module)) return EFFECT_ACCESS_UNKNOWN;
    if (slot->mutable) return EFFECT_ACCESS_SLOT;
    uint32_t visits = 65536;
    return op->type == slot->type && effect_default_inline_value(module->types, slot->type, 128, &visits)
        ? 0 : EFFECT_ACCESS_UNKNOWN;
}
