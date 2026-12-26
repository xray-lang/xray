/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_typed_boolean.c - Concrete Bool operands for logical syntax and conditions
 */
#include "xxir_typed_boolean.h"
#include "../types/xcompile_memory.h"
#include "../base/xchecks.h"

static XrXirStatus boolean_failure(const char **reason,XrXirStatus status,const char *message) {
    if (reason)
        *reason = message;
    return status;
}
XR_FUNC XrXirStatus xr_xir_typed_boolean_check(const XrXirTypes *types,const XrXirTypedBooleanInput *input,
    XrCompileRequestControl *control,XrXirTypedBoolean *output,const char **reason) {
    if(reason)*reason=NULL;
    if(!types || !input || !output)
        return boolean_failure(reason,XR_XIR_BAD_STRUCTURE,"boolean operator input is missing");
    if(control) {
        XrXirStatus status=xir_compile_resource_status(xr_compile_request_control_poll(control));
        if(status!=XR_XIR_OK)return boolean_failure(reason,status,"source request interrupted");
    }
    const char *message;
    switch(input->operation) {
    case XR_XIR_TYPED_BOOLEAN_NOT:case XR_XIR_TYPED_BOOLEAN_AND:case XR_XIR_TYPED_BOOLEAN_OR:message="`!`, `&&` and `||` only take bool values";break;
    case XR_XIR_TYPED_BOOLEAN_CONDITIONAL:message="E0376: the condition of `?:` must be a bool";break;
    case XR_XIR_TYPED_BOOLEAN_IF:message="E0376: the condition of `if` must be a bool";break;
    case XR_XIR_TYPED_BOOLEAN_LOOP:message="E0376: the condition of a loop must be a bool";break;
    case XR_XIR_TYPED_BOOLEAN_GUARD:message="E0376: the guard of a match arm must be a bool";break;
    default:return boolean_failure(reason,XR_XIR_BAD_STRUCTURE,"unknown boolean operator");
    }
    if(input->operand!=XR_XIR_BOOL)return boolean_failure(reason,XR_XIR_BAD_TYPE,message);
    *output=(XrXirTypedBoolean){input->origin,input->operation,XR_XIR_BOOL};return XR_XIR_OK;
}
XR_FUNC XrXirType xr_xir_typed_boolean_result_type(XrXirTypedBooleanOperation operation) {
    XR_CHECK(operation==XR_XIR_TYPED_BOOLEAN_NOT || operation==XR_XIR_TYPED_BOOLEAN_AND || operation==XR_XIR_TYPED_BOOLEAN_OR,
        "only logical syntax has a declared Bool expression result");
    return XR_XIR_BOOL;
}
