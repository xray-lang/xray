/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_fixed_array_verify.inc.c - Exact typed fixed array operations
 *
 * KEY CONCEPT:
 *   Length metadata and every element operand match the declared array type.
 */
static XrXirStatus fixed_array_uses(const Graph *graph,const XrXirFunction *function,
    VerifyContext *context,uint32_t instruction) {
    const XrXirInstruction *op=&function->instructions[instruction];
    bool construct=op->op==XR_XIR_FIXED_ARRAY_NEW;
    bool update=op->op==XR_XIR_FIXED_ARRAY_UPDATE;
    XrXirType type=construct||update?op->type:xr_xir_operand_type(function,op->args[0]);
    const XrXirTypes *types=context->module->types;
    uint32_t length=xr_xir_fixed_array_length(types,type);
    if(!length)return XR_XIR_BAD_TYPE;
    XrXirStatus status=type_use_context(context,context->location.function,type);
    if(status!=XR_XIR_OK)return status;
    XrXirType element=xr_xir_fixed_array_element(types,type);
    if(update) {
        if(op->args[1]!=3)return XR_XIR_BAD_STRUCTURE;
        status=role_operand(function,graph,context,instruction,0,type);
        if(status==XR_XIR_OK)status=role_operand(function,graph,context,instruction,1,XR_XIR_I64);
        if(status==XR_XIR_OK)status=role_operand(function,graph,context,instruction,2,element);
        return status;
    }
    if(construct) {
        if(op->args[1]!=length)return XR_XIR_BAD_STRUCTURE;
        for(uint32_t p=0;p<length;++p) {
            status=role_operand(function,graph,context,instruction,p,element);
            if(status!=XR_XIR_OK)return status;
        }
        return XR_XIR_OK;
    }
    if(op->type!=(op->op==XR_XIR_FIXED_ARRAY_LEN?XR_XIR_I64:element))return XR_XIR_BAD_TYPE;
    status=role_operand(function,graph,context,instruction,0,type);
    if(status==XR_XIR_OK && op->op==XR_XIR_FIXED_ARRAY_GET)
        status=role_operand(function,graph,context,instruction,1,XR_XIR_I64);
    return status;
}
