/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_array_edit_verify.inc.c - Operands of the edits that work on many elements
 *
 * KEY CONCEPT:
 *   Each edits the Array in the place that its first operand names. Only the
 *   ones that write bytes ask for a byte Array.
 */
static XrXirStatus array_edit_uses(const Graph *graph,const XrXirFunction *function,
    VerifyContext *context,uint32_t instruction) {
    const XrXirInstruction *op=&function->instructions[instruction];
    const XrXirTypes *types=context->module->types;
    bool grouped=op->op!=XR_XIR_BYTE_ARRAY_APPEND;
    if (op->immediate || op->targets[0] || op->targets[1] || op->type_arguments[0] || op->type_arguments[1] ||
        (grouped && !xr_xir_operand_table_range_valid(function,op))) return XR_XIR_BAD_STRUCTURE;
    XrXirType array=xr_xir_place_type(types,function,grouped ? function->operands[op->args[0]] : op->args[0]);
    if (!xr_xir_type_is_array(types,array) ||
        (op->op!=XR_XIR_ARRAY_CUT && xr_xir_array_element(types,array)!=XR_XIR_U8) ||
        op->type!=XR_XIR_UNIT) return XR_XIR_BAD_TYPE;
    for (uint32_t p=0;p<(grouped?3u:2u);++p) {
        XrXirType expected=grouped && p?XR_XIR_I64:array;
        XrXirStatus status=role_operand(function,graph,context,instruction,p,expected);
        if (status!=XR_XIR_OK) return status;
    }
    return XR_XIR_OK;
}
