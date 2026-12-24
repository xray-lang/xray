/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_unary.c - Numeric unary checking before mechanical Built emission
 */
#include "xxir_typed_unary.h"
#include "../types/xty_pool.h"
#include "../types/xcompile_memory.h"
#include "../base/xchecks.h"

static XrXirStatus unary_failure(const char **reason,XrXirStatus status,const char *message) {
    if (reason)
        *reason = message;
    return status;
}
XR_FUNC XrXirStatus xr_xir_typed_unary_check(const XrXirTypes *types,const XrXirTypedUnaryInput *input,
    XrCompileRequestControl *control,XrXirTypedUnary *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!types || !input || !output)
        return unary_failure(reason,XR_XIR_BAD_STRUCTURE,"unary operator input is missing");
    if(control) {
        XrXirStatus status=xir_compile_resource_status(xr_compile_request_control_poll(control));
        if(status!=XR_XIR_OK)return unary_failure(reason,status,"source request interrupted");
    }
    if(input->operation!=XR_XIR_TYPED_UNARY_NEGATE && input->operation!=XR_XIR_TYPED_UNARY_COMPLEMENT)
        return unary_failure(reason,XR_XIR_BAD_STRUCTURE,"unknown unary arithmetic operator");
    XrXirTypedUnary node={.origin=input->origin,.type=input->operand};
    if(input->operation==XR_XIR_TYPED_UNARY_NEGATE && xr_xir_float_bits(input->operand)) {
        node.operation=XR_XIR_NEG_FLOAT;
    } else {
        if(!xr_xir_type_is_integer(input->operand))
            return unary_failure(reason,XR_XIR_BAD_TYPE,xr_xir_type_is_nullable(types,input->operand) ? XR_XIR_MAY_BE_NULL :
                "E0324: this operator does not take a value of this type");
        node.has_seed=true;
        node.operation=input->operation==XR_XIR_TYPED_UNARY_NEGATE?XR_XIR_SUB_INT:XR_XIR_XOR_INT;
        if(input->operation==XR_XIR_TYPED_UNARY_COMPLEMENT) {
            unsigned width=xr_xir_integer_bits(input->operand);
            node.seed=xr_xir_integer_signed(input->operand) || width==64 ?
                -1 : (int64_t)((UINT64_C(1)<<width)-1);
        }
    }
    *output=node;return XR_XIR_OK;
}
XR_FUNC XrXirInstruction xr_xir_typed_unary_seed_instruction(const XrXirTypedUnary *node) {
    XR_CHECK(node && node->has_seed,"integer unary HIR must own its seed");
    return (XrXirInstruction){XR_XIR_CONST_INT,node->type,{0},{0},node->seed,{0}};
}
XR_FUNC XrXirInstruction xr_xir_typed_unary_instruction(const XrXirTypedUnary *node,uint32_t operand,uint32_t seed) {
    XR_CHECK(node && node->operation!=XR_XIR_INVALID,"unary HIR must be fully typed before lowering");
    return (XrXirInstruction){node->operation,node->type,
        {node->has_seed?seed:operand,node->has_seed?operand:0},{0},
        node->operation==XR_XIR_SUB_INT?XR_XIR_WRITTEN_NEGATION:XR_XIR_WRITTEN_NONE,{0}};
}
