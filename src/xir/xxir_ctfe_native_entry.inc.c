/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_native_entry.inc.c - Pure native operations in the current owned compiler child
 *
 * KEY CONCEPT:
 *   Only entries declared for compile time reach here; host state never enters CTFE.
 */
#include "xxir_math_eval_internal.h"
#include "xxir_unicode_internal.h"
static XrXirCtfeStatus ctfe_native_entry_step(CtfeCallExecution *execution,
    XirScalarCoreAction *action,const XrNativeEntry *entry) {
    CtfeCallFrame *frame=execution->top;
    XrXirCtfeStatus status=ctfe_control_poll(execution->owned.control);
    if(status!=XR_XIR_CTFE_OK)return status;
    uint32_t count=frame->run.function->parameter_count;
    if(count>2)return XR_XIR_CTFE_BAD_ARTIFACT;
    XrXirValue arguments[2]={{0}},result={0};
    for(uint32_t p=0;p<count;++p)arguments[p]=ctfe_nominal_operand(&frame->run,p);
    bool evaluated;
    if(!strcmp(entry->symbol,"xrt_unicode_property_id"))
        evaluated=xir_unicode_property_id(&arguments[0],&result)==XR_XIR_VALUE_OK;
    else if(!strcmp(entry->symbol,"xrt_unicode_has_property"))
        evaluated=xir_unicode_has_property(&arguments[0],&arguments[1],&result)==XR_XIR_VALUE_OK;
    else evaluated=xir_math_native_evaluate(entry,count?arguments:NULL,count,&result)==XR_XIR_RUN_OK;
    if(!evaluated)return XR_XIR_CTFE_BAD_ARTIFACT;
    status=ctfe_control_poll(execution->owned.control);
    if(status!=XR_XIR_CTFE_OK)return status;
    frame->returned=result;action->kind=XIR_SCALAR_RETURN;action->value=frame->returned;
    return XR_XIR_CTFE_OK;
}
