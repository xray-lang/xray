/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_cast.c - Concrete numeric and scalar text conversion qualification
 */
#include "xxir_typed_cast.h"
#include "../types/xty_pool.h"
#include "../types/xcompile_memory.h"
#include "../base/xchecks.h"
static XrXirStatus cast_failure(const char **reason,XrXirStatus status,const char *message) {
    if (reason)
        *reason = message;
    return status;
}
static XrXirStatus cast_poll(XrCompileRequestControl *control,const char **reason) {
    XrXirStatus status=control?xir_compile_resource_status(xr_compile_request_control_poll(control)):XR_XIR_OK;
    return status==XR_XIR_OK?status:cast_failure(reason,status,"source request interrupted");
}
static bool numeric_cast_target(const XrXirTypedCastTarget *target) {
    return target->kind==XR_XIR_TYPED_CAST_NUMBER && target->role==XR_XIR_TYPED_CAST_EXPLICIT && xr_xir_type_is_number(target->type);
}
static bool json_scalar_target(const XrXirTypes *types,XrXirType type) {
    XrXirType member=xr_xir_nullable_element(types,type);
    return member==XR_XIR_BOOL || member==XR_XIR_STRING || xr_xir_type_is_number(member);
}
static bool cast_target_valid(const XrXirTypes *types,const XrXirTypedCastTarget *target) {
    if (target->kind==XR_XIR_TYPED_CAST_JSON_SCALAR_OPTION)
        return target->role==XR_XIR_TYPED_CAST_EXPLICIT && json_scalar_target(types,target->type);
    return numeric_cast_target(target) || (target->kind==XR_XIR_TYPED_CAST_TO_TEXT && target->type==XR_XIR_STRING &&
        target->role>=XR_XIR_TYPED_CAST_EXPLICIT && target->role<=XR_XIR_TYPED_CAST_INTERPOLATION);
}
XR_FUNC XrXirStatus xr_xir_typed_cast_target_check(const XrXirTypes *types,const XrXirTypedCastTargetInput *input,
    XrCompileRequestControl *control,XrXirTypedCastTarget *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!types || !input || !output)return cast_failure(reason,XR_XIR_BAD_STRUCTURE,"cast target input is missing");
    XrXirStatus status=cast_poll(control,reason);if(status!=XR_XIR_OK)return status;
    if(input->role<XR_XIR_TYPED_CAST_EXPLICIT || input->role>XR_XIR_TYPED_CAST_INTERPOLATION)
        return cast_failure(reason,XR_XIR_BAD_STRUCTURE,"unknown scalar conversion role");
    if(input->role==XR_XIR_TYPED_CAST_EXPLICIT && input->safe && json_scalar_target(types,input->target)) {
        *output=(XrXirTypedCastTarget){input->origin,input->role,XR_XIR_TYPED_CAST_JSON_SCALAR_OPTION,input->target};
        return XR_XIR_OK;
    }
    if(input->role==XR_XIR_TYPED_CAST_EXPLICIT) {
        if(input->safe || (input->target!=XR_XIR_STRING && !xr_xir_type_is_number(input->target)))
            return cast_failure(reason,XR_XIR_BAD_TYPE,"E0352: `as` converts only to a number type that is not nullable, or to string");
    } else if(input->safe || input->target!=XR_XIR_STRING)
        return cast_failure(reason,XR_XIR_BAD_STRUCTURE,"text conversion target must be string");
    *output=(XrXirTypedCastTarget){input->origin,input->role,input->target==XR_XIR_STRING?XR_XIR_TYPED_CAST_TO_TEXT:XR_XIR_TYPED_CAST_NUMBER,input->target};
    return XR_XIR_OK;
}
XR_FUNC XrXirStatus xr_xir_typed_cast_check(const XrXirTypes *types,const XrXirTypedCastTarget *target,XrXirType operand,
    XrCompileRequestControl *control,XrXirTypedCast *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!types || !target || !output)return cast_failure(reason,XR_XIR_BAD_STRUCTURE,"cast operand input is missing");
    XrXirStatus status=cast_poll(control,reason);if(status!=XR_XIR_OK)return status;
    if(!cast_target_valid(types,target))return cast_failure(reason,XR_XIR_BAD_STRUCTURE,"cast target qualification is invalid");
    XrXirTypedCast node={target->origin,target->kind,operand,target->type};
    if(target->kind==XR_XIR_TYPED_CAST_JSON_SCALAR_OPTION) {
        if(operand!=XR_XIR_JSON_VALUE)
            return cast_failure(reason,XR_XIR_BAD_TYPE,"only a JSON.Value can be read as this type");
    } else if(target->kind==XR_XIR_TYPED_CAST_NUMBER) {
        if(!xr_xir_type_is_number(operand))
            return cast_failure(reason,XR_XIR_BAD_TYPE,"E0352: only a number can be converted to a number type");
    } else if(operand==XR_XIR_STRING)node.kind=XR_XIR_TYPED_CAST_IDENTITY;
    else if(operand!=XR_XIR_BOOL && operand!=XR_XIR_RUNE && !xr_xir_type_is_number(operand))
        return cast_failure(reason,XR_XIR_BAD_TYPE,target->role==XR_XIR_TYPED_CAST_INTERPOLATION?
            "a value of this type cannot be put into a template string":"E0352: a value of this type cannot be converted to string");
    *output=node;return XR_XIR_OK;
}
XR_FUNC XrXirTypedCastLiteralContext xr_xir_typed_cast_literal_context(const XrXirTypedCastTarget *target,bool present,bool negative,uint64_t magnitude) {
    XR_CHECK(target && numeric_cast_target(target),"numeric cast target must be qualified before literal context");
    return (XrXirTypedCastLiteralContext){present && !negative && magnitude>INT64_MAX,XR_XIR_U64};
}
XR_FUNC XrXirInstruction xr_xir_typed_cast_instruction(const XrXirTypedCast *node,uint32_t operand) {
    XR_CHECK(node && (node->kind==XR_XIR_TYPED_CAST_NUMBER || node->kind==XR_XIR_TYPED_CAST_TO_TEXT),"only numeric and text casts produce an instruction");
    bool number=node->kind==XR_XIR_TYPED_CAST_NUMBER;
    return (XrXirInstruction){number?XR_XIR_CONVERT_NUMBER:XR_XIR_TO_STRING,node->target,{operand,0},{0},
        number?XR_XIR_WRITTEN_OPERATOR:XR_XIR_WRITTEN_NONE,{0}};
}
