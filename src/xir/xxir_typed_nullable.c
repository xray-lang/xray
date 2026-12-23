/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_nullable.c - Nullable expression qualification before Built emission
 */
#include "xxir_typed_nullable.h"
#include "../types/xty_pool.h"
#include "../types/xcompile_memory.h"
#include "../base/xchecks.h"

static XrXirStatus nullable_failure(const char **reason,XrXirStatus status,const char *message) {
    if (reason)
        *reason = message;
    return status;
}
static XrXirStatus nullable_poll(XrCompileRequestControl *control,const char **reason) {
    XrXirStatus status=control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
    return status==XR_XIR_OK?status:nullable_failure(reason,status,"source request interrupted");
}
XR_FUNC XrXirStatus xr_xir_typed_nullable_null_hint(const XrXirTypedNullableContext *context,XrXirType base,
    XrXirType *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!context || !context->types || !output)
        return nullable_failure(reason,XR_XIR_BAD_STRUCTURE,"nullable expression input is missing");
    if(xr_xir_type_is_nullable(context->types,base)) {*output=base;return XR_XIR_OK;}
    if(xr_xir_type_is_cell(context->types,base))
        return nullable_failure(reason,XR_XIR_BAD_TYPE,"nullable element must be an ordinary value type");
    if(!context->intern)return nullable_failure(reason,XR_XIR_BAD_STRUCTURE,"nullable type interner is missing");
    XrXirTypeNode node={.kind=XR_XIR_TYPE_NULLABLE,.element=base};
    XrXirType type;
    XrXirStatus status=context->intern(context->intern_owner,&node,&type);
    if(status!=XR_XIR_OK)return nullable_failure(reason,status,"nullable default type could not be interned");
    *output=type;return XR_XIR_OK;
}
static XrXirStatus nullable_default(const XrXirTypedNullableContext *context,const XrXirTypedNullableInput *input,
    XrXirTypedNullablePlan *plan,const char **reason) {
    XrXirType base=input->role==XR_XIR_TYPED_NULLABLE_DEAD_DEFAULT?input->default_base:input->source;
    plan->kind=XR_XIR_TYPED_NULLABLE_IDENTITY;plan->has_default=true;plan->default_type=base;
    if(!input->null_default)return XR_XIR_OK;
    return xr_xir_typed_nullable_null_hint(context,base,&plan->default_type,reason);
}
XR_FUNC XrXirStatus xr_xir_typed_nullable_prepare(const XrXirTypedNullableContext *context,const XrXirTypedNullableInput *input,
    XrXirTypedNullablePlan *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!context || !context->types || !input || !output)
        return nullable_failure(reason,XR_XIR_BAD_STRUCTURE,"nullable expression input is missing");
    XrXirStatus status=nullable_poll(context->control,reason);if(status!=XR_XIR_OK)return status;
    XrXirTypedNullablePlan plan={.origin=input->origin,.role=input->role,.source=input->source,.result=input->source};
    switch(input->role) {
    case XR_XIR_TYPED_NULLABLE_NULL:
        if(!input->has_expected || !xr_xir_type_is_nullable(context->types,input->expected))
            return nullable_failure(reason,XR_XIR_BAD_TYPE,"null requires an exact nullable context");
        plan.kind=XR_XIR_TYPED_NULLABLE_NONE;plan.result=input->expected;break;
    case XR_XIR_TYPED_NULLABLE_EQUAL_NULL:case XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL:
        if(!xr_xir_type_is_nullable(context->types,input->source))
            return nullable_failure(reason,XR_XIR_BAD_TYPE,"comparison with null requires a nullable operand");
        plan.kind=XR_XIR_TYPED_NULLABLE_PRESENCE;plan.result=XR_XIR_BOOL;
        plan.immediate=input->role==XR_XIR_TYPED_NULLABLE_EQUAL_NULL;break;
    case XR_XIR_TYPED_NULLABLE_FORCE:
        if(!xr_xir_type_is_nullable(context->types,input->source)) {plan.kind=XR_XIR_TYPED_NULLABLE_IDENTITY;break;}
        /* A nullable force operation has the same outer-layer result as unwrap. */
        plan.kind=XR_XIR_TYPED_NULLABLE_ELEMENT;plan.result=xr_xir_nullable_element(context->types,input->source);break;
    case XR_XIR_TYPED_NULLABLE_UNWRAP:
        if(!xr_xir_type_is_nullable(context->types,input->source))
            return nullable_failure(reason,XR_XIR_BAD_TYPE,"unwrap requires a nullable operand");
        plan.kind=XR_XIR_TYPED_NULLABLE_ELEMENT;plan.result=xr_xir_nullable_element(context->types,input->source);break;
    case XR_XIR_TYPED_NULLABLE_COALESCE:
        if(xr_xir_type_is_nullable(context->types,input->source)) {
            XrXirType element=xr_xir_nullable_element(context->types,input->source);
            plan.kind=XR_XIR_TYPED_NULLABLE_BRANCH;plan.has_default=true;plan.result=element;
            if((input->has_expected && input->expected==input->source) ||
                (input->null_default && !xr_xir_type_is_nullable(context->types,element)))plan.result=input->source;
            plan.default_type=plan.result;plan.unwrap_present=plan.result==element;break;
        }
        status=nullable_default(context,input,&plan,reason);break;
    case XR_XIR_TYPED_NULLABLE_DEAD_DEFAULT:status=nullable_default(context,input,&plan,reason);break;
    default:return nullable_failure(reason,XR_XIR_BAD_STRUCTURE,"unknown nullable expression role");
    }
    if(status!=XR_XIR_OK)return status;
    status=nullable_poll(context->control,reason);if(status==XR_XIR_OK)*output=plan;return status;
}
XR_FUNC XrXirStatus xr_xir_typed_nullable_check(const XrXirTypedNullablePlan *plan,XrXirType actual_default,
    XrCompileRequestControl *control,XrXirTypedNullable *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!plan || !output)return nullable_failure(reason,XR_XIR_BAD_STRUCTURE,"nullable expression plan is missing");
    XrXirStatus status=nullable_poll(control,reason);if(status!=XR_XIR_OK)return status;
    if(plan->has_default && actual_default!=plan->default_type)
        return nullable_failure(reason,XR_XIR_BAD_TYPE,"?? default must match the unwrapped element or its nullable context");
    *output=(XrXirTypedNullable){plan->origin,plan->kind,plan->source,plan->result,plan->default_type,
        plan->unwrap_present,plan->immediate};return XR_XIR_OK;
}
XR_FUNC XrXirInstruction xr_xir_typed_nullable_instruction(const XrXirTypedNullable *node,uint32_t operand) {
    XR_CHECK(node && (node->kind==XR_XIR_TYPED_NULLABLE_NONE || node->kind==XR_XIR_TYPED_NULLABLE_PRESENCE ||
        node->kind==XR_XIR_TYPED_NULLABLE_ELEMENT),"only checked nullable value operations have a Built instruction");
    XrXirOp operation=node->kind==XR_XIR_TYPED_NULLABLE_NONE?XR_XIR_NULLABLE_NONE:
        node->kind==XR_XIR_TYPED_NULLABLE_PRESENCE?XR_XIR_NULLABLE_IS_SOME:XR_XIR_NULLABLE_UNWRAP;
    return (XrXirInstruction){operation,node->result,{node->kind==XR_XIR_TYPED_NULLABLE_NONE?0:operand,0},{0},node->immediate,{0}};
}
XR_FUNC XrXirType xr_xir_typed_nullable_force_hint(const XrXirTypes *types,XrXirType source) {
    return xr_xir_type_is_nullable(types,source)?xr_xir_nullable_element(types,source):source;
}
