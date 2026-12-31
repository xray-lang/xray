/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_view_call_source.inc.c - What lends the view or pointer that a call gives
 *
 * KEY CONCEPT:
 *   A signature alone says which argument lends a view. A pointer needs the
 *   functions behind the call: every admitted override names the same parameter
 *   root or an independently proven origin, which a type cannot show.
 */
#include "xxir_class_method_internal.h"
typedef struct ViewPointerTargets {
    const XrXirModule *module;
    const uint32_t *candidates;
    bool present;
    uint32_t candidate;
} ViewPointerTargets;
static XrXirStatus view_pointer_target(void *owner,const XirClassMethodTarget *target) {
    ViewPointerTargets *query=owner;
    if(target->function>=query->module->function_count)return XR_XIR_BAD_STRUCTURE;
    uint32_t candidate=query->candidates[target->function];
    if(candidate<XR_XIR_VIEW_UNBOUND) {
        if(!candidate)return XR_XIR_UNRESOLVED;
        --candidate;
    }
    if(candidate==UINT32_MAX || (query->present && candidate!=query->candidate))return XR_XIR_UNRESOLVED;
    query->present=true;query->candidate=candidate;return XR_XIR_OK;
}
static XrXirStatus view_pointer_indirect(const XrXirCompileContext *context,const XrXirModule *module,
    XirClassMethodIndex *index,uint32_t function,
    uint32_t value,const uint32_t *candidates,XrCompileRequestControl *control,uint32_t *output) {
    *output=UINT32_MAX;const XrXirFunction *body=module->functions+function;uint32_t progress=0;
    for(uint32_t depth=0;value>=body->parameter_count && depth<body->instruction_count;++depth) {
        XrXirStatus status=xir_receive_step(control,&progress);if(status!=XR_XIR_OK)return status;
        uint32_t instruction=value-body->parameter_count;
        if(instruction>=body->instruction_count)return XR_XIR_BAD_STRUCTURE;
        const XrXirInstruction *producer=body->instructions+instruction;
        if(producer->op==XR_XIR_FUNCTION_REF) {
            if(producer->immediate<0 || (uint64_t)producer->immediate>=module->function_count)
                return XR_XIR_BAD_STRUCTURE;
            uint32_t candidate=candidates[producer->immediate];
            if(candidate==XR_XIR_VIEW_UNBOUND)*output=candidate;
            else if(candidate<XR_XIR_VIEW_UNBOUND && candidate>=producer->args[1])*output=candidate-producer->args[1];
            return XR_XIR_OK;
        }
        if(producer->op==XR_XIR_CLASS_METHOD_REF) {
            ViewPointerTargets query={module,candidates,false,UINT32_MAX};
            status=xir_compile_class_method_index_prepare(context,module,index,control);
            if(status==XR_XIR_OK)status=xir_compile_class_method_site_candidates(module,index,function,instruction,
                view_pointer_target,&query,control);
            if(status==XR_XIR_OK && query.present)*output=query.candidate;
            return status;
        }
        if(producer->op!=XR_XIR_COPY && producer->op!=XR_XIR_OWNED_RETAIN &&
            producer->op!=XR_XIR_FUNCTION_WEAKEN)return XR_XIR_OK;
        if(producer->args[0]>=value)return XR_XIR_BAD_STRUCTURE;
        value=producer->args[0];
    }
    return XR_XIR_OK;
}
/* CANDIDATES holds the source that the signature of each function says. */
typedef struct ViewCallSources {
    const XrXirCompileContext *context;
    const XrXirModule *module;
    XirClassMethodIndex *class_methods;
    const uint8_t *flags;
    const uint32_t *candidates;
    XrCompileRequestControl *control;
} ViewCallSources;
/* The value in FUNCTION that lends what CALL gives, XR_XIR_VIEW_UNBOUND, or
 * XR_XIR_VIEW_NO_SOURCE for a call that does not say. */
static XrXirStatus view_call_source(const ViewCallSources *c,uint32_t function,const XrXirInstruction *call,uint32_t *value) {
    const XrXirFunction *body=&c->module->functions[function];
    const bool indirect=call->op==XR_XIR_CALL_INDIRECT || call->op==XR_XIR_INVOKE_INDIRECT;
    uint32_t candidate=XR_XIR_VIEW_NO_SOURCE;
    *value=XR_XIR_VIEW_NO_SOURCE;
    if (call->args[0]>body->operand_count || call->args[1]>body->operand_count-call->args[0]) return XR_XIR_BAD_STRUCTURE;
    if (call->op==XR_XIR_CALL || call->op==XR_XIR_INVOKE) {
        if (call->immediate<0 || (uint64_t)call->immediate>=c->module->function_count) return XR_XIR_BAD_STRUCTURE;
        candidate=c->candidates[call->immediate];
        if (candidate==XR_XIR_VIEW_NO_SOURCE) return XR_XIR_BAD_TYPE;
    } else if (!indirect && !xr_xir_op_is_requirement(call->op)) return XR_XIR_OK;
    else if (indirect && (call->immediate<0 ||
        (uint64_t)call->immediate>=(uint64_t)body->parameter_count+body->instruction_count)) return XR_XIR_BAD_STRUCTURE;
    else if (indirect && view_pointer_result(c->module->types,call->type)) {
        XrXirStatus status=view_pointer_indirect(c->context,c->module,c->class_methods,function,
            (uint32_t)call->immediate,c->candidates,c->control,&candidate);
        if (status!=XR_XIR_OK) return status;
        if (candidate==XR_XIR_VIEW_NO_SOURCE) return XR_XIR_UNRESOLVED;
    } else return xir_view_lending_value(c->module,c->flags,body,call,value);
    *value=candidate;
    if (candidate==XR_XIR_VIEW_UNBOUND) return XR_XIR_OK;
    if (candidate>=call->args[1]) return XR_XIR_BAD_STRUCTURE;
    *value=body->operands[call->args[0]+candidate];return XR_XIR_OK;
}
