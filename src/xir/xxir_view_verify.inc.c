/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_verify.inc.c - Exact operand shapes for borrowed storage operations
 *
 * KEY CONCEPT:
 *   Type checking precedes independent root, path and lifetime verification.
 */
static XrXirStatus borrow_end_uses(const XrXirFunction *function,VerifyContext *context,uint32_t instruction) {
    const XrXirInstruction *op=&function->instructions[instruction];
    if (op->immediate) return XR_XIR_BAD_STRUCTURE;
    uint8_t *flags=NULL;XrXirStatus status=xir_compile_view_flags_new(&context->remaining,context->module->types,&flags);
    for (uint32_t p=0;status==XR_XIR_OK && p<op->args[1];++p) {

        uint32_t value=function->operands[op->args[0]+p];
        if (value>=(uint64_t)function->parameter_count+function->instruction_count ||
            (p && value<=function->operands[op->args[0]+p-1])) {status=XR_XIR_BAD_STRUCTURE;break;}
        XrXirOp producer=value<function->parameter_count?XR_XIR_INVALID:function->instructions[value-function->parameter_count].op;
        XrXirType type=xr_xir_operand_type(function,value);
        if (xr_xir_op_is_call_invoke(producer) ||
            !xr_xir_type_node(context->module->types,type) || !flags ||
            !(flags[(uint32_t)type-XR_XIR_CONSTRUCTED_TYPE_BASE]&3u)) status=XR_XIR_BAD_TYPE;
    }
    xr_compile_resources_free(flags);return status;
}
/* The place that a range is taken from, whose elements the result names. Each
 * step of a path to it passed its own check. */
static bool range_lends(const XrXirTypes *types,const XrXirFunction *function,uint32_t source,
    const XrXirTypeNode *output) {
    if (!xr_xir_is_root(types,function,source) &&
        !xr_xir_place_is_projection(xr_xir_place_kind(function,source))) return false;
    XrXirType owner=xr_xir_place_type(types,function,source);
    if (owner==XR_XIR_STRING) return output->kind==XR_XIR_TYPE_SLICE && output->element==XR_XIR_U8;
    const XrXirTypeNode *array=xr_xir_type_node(types,owner);
    if (array && array->kind == XR_XIR_TYPE_FIXED_ARRAY)
        return xr_xir_is_root(types, function, source) && output->kind == XR_XIR_TYPE_SLICE &&
            output->element == array->element && xr_xir_fixed_array_value_element(types, array->element);
    return array && array->kind==XR_XIR_TYPE_ARRAY && array->element==output->element;
}
static XrXirStatus range_uses(const Graph *graph,const XrXirFunction *function,
    VerifyContext *context,uint32_t instruction) {
    const XrXirInstruction *op=&function->instructions[instruction];
    const XrXirTypes *types=context->module->types;
    if (op->args[1]!=3) return XR_XIR_BAD_STRUCTURE;
    if (op->immediate) {
        uint32_t end=function->operands[op->args[0]+2];
        if (end<function->parameter_count || end-function->parameter_count>=function->instruction_count)
            return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *zero=&function->instructions[end-function->parameter_count];
        if (zero->op!=XR_XIR_CONST_INT || zero->type!=XR_XIR_I64 || zero->immediate) return XR_XIR_BAD_STRUCTURE;
    }
    uint32_t source=function->operands[op->args[0]];
    XrXirType type=xr_xir_operand_type(function,source);
    if (!xr_xir_type_is_view(types,op->type)) return XR_XIR_BAD_TYPE;
    const XrXirTypeNode *output=xr_xir_type_node(types,op->type);
    if (xr_xir_range_of_view(types,function,op) && xr_xir_place_kind(function,source)==XR_XIR_PLACE_NONE) {
        const XrXirTypeNode *input=xr_xir_type_node(types,type);
        if (output->element!=input->element ||
            (output->kind==XR_XIR_TYPE_MUT_SLICE && input->kind!=XR_XIR_TYPE_MUT_SLICE)) return XR_XIR_BAD_TYPE;
    } else {
        if (!range_lends(types,function,source,output)) return XR_XIR_BAD_TYPE;
        type=xr_xir_place_type(types,function,source);
        if (op->immediate && xr_xir_type_is_fixed_array(types, type)) return XR_XIR_BAD_STRUCTURE;
    }
    XrXirStatus status=role_operand(function,graph,context,instruction,0,type);
    for (uint32_t i=1;i<3 && status==XR_XIR_OK;++i) status=role_operand(function,graph,context,instruction,i,XR_XIR_I64);
    return status;
}
static XrXirStatus view_uses(const Graph *graph,const XrXirFunction *function,
    VerifyContext *context,uint32_t instruction) {
    const XrXirInstruction *op=&function->instructions[instruction];
    if (op->op==XR_XIR_BORROW_END) return borrow_end_uses(function,context,instruction);
    if (op->op==XR_XIR_RANGE_BORROW) return range_uses(graph,function,context,instruction);
    const XrXirTypes *types=context->module->types;
    XrXirType source=xr_xir_operand_type(function,op->args[0]);
    if (!xr_xir_type_is_view(types,source) || !xr_xir_type_is_array(types,op->type) ||
        xr_xir_array_element(types,op->type)!=xr_xir_type_node(types,source)->element) return XR_XIR_BAD_TYPE;
    return role_operand(function,graph,context,instruction,0,source);
}
