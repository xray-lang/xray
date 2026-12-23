/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_instance.c - Definition-preserving closed compiler result ownership
 *
 * KEY CONCEPT:
 *   Admitted immutable inputs receive independent ownership before evaluation.
 *   Each execution uses its original memory owner and validates new arguments.
 */
#include "xxir_ctfe_instance_internal.h"
#include "xxir_ctfe_batch_internal.h"
#include "xxir_internal.h"
#include "xxir_checked.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_receive_control.h"
#include <string.h>

struct XirCtfeInstanceResult {
    XrXirCompileContext context;
    XrXirArtifact *checked,*lowered;
    XirCtfeFrameScope scope;
    XrXirValue value;
    uint32_t function;
};

static XrXirCtfeStatus instance_compile_status(XrXirStatus status) {
    return status==XR_XIR_OK?XR_XIR_CTFE_OK:status==XR_XIR_OUT_OF_MEMORY?XR_XIR_CTFE_OUT_OF_MEMORY:
        status==XR_XIR_BUDGET?XR_XIR_CTFE_COMPLEXITY_LIMIT:
        status==XR_XIR_MEMORY_LIMIT?XR_XIR_CTFE_MEMORY_LIMIT:status==XR_XIR_OVERFLOW?XR_XIR_CTFE_OVERFLOW:
        status==XR_XIR_CANCELLED?XR_XIR_CTFE_CANCELLED:status==XR_XIR_DEADLINE?XR_XIR_CTFE_DEADLINE:
        status==XR_XIR_CLOCK_FAILURE?XR_XIR_CTFE_CLOCK_FAILURE:status==XR_XIR_BAD_LAYOUT?XR_XIR_CTFE_PROFILE:XR_XIR_CTFE_BAD_ARTIFACT;
}
static XrXirCtfeStatus instance_control_poll(XrCompileRequestControl *control) {
    return control?instance_compile_status(xir_compile_resource_status(xr_compile_request_control_poll(control))):XR_XIR_CTFE_OK;
}
static bool instance_limits_valid(const XirCtfeInstanceRequest *request) {
    return request->limits.steps<=XR_XIR_CTFE_MAX_STEPS &&
        request->limits.frame_bytes<=XR_XIR_CTFE_MAX_FRAME_BYTES &&
        request->limits.output_bytes<=XR_XIR_CTFE_MAX_OUTPUT_BYTES &&
        request->call_depth<=XR_XIR_CTFE_MAX_CALL_DEPTH;
}
static XrXirStatus instance_packet_write(const XrXirArtifact *artifact,XrXirCheckedPacket *packet,
    XrCompileRequestControl *control) {
    return artifact->evaluation_only?xir_evaluation_write(artifact,packet,NULL,control):
        xir_checked_write(artifact,packet,NULL,control);
}
static XrXirStatus instance_packet_read(const XrXirCompileContext *context,const XrXirArtifact *input,
    const XrXirCheckedPacket *packet,XrXirArtifact **output,XrCompileRequestControl *control) {
    return input->evaluation_only?xir_evaluation_read(context,packet->bytes,packet->length,output,NULL,control):
        xir_checked_read(context,packet->bytes,packet->length,output,NULL,control);
}
static XrXirStatus instance_checked_receive(const XrXirArtifact *input,
    XrXirArtifact **output,XrCompileRequestControl *control) {
    if(!XR_XIR_PARANOID)return xir_artifact_clone_checked(input,output,NULL,control);
    XrXirCheckedPacket packet={0};
    XrXirStatus status=instance_packet_write(input,&packet,control);
    if(status==XR_XIR_OK)status=instance_packet_read(&input->context,input,&packet,output,control);
    xr_xir_compile_checked_packet_free(&packet);
    return status;
}
/* Full artifact admission precedes this physical correspondence observation.
 * Concrete equality never repairs missing symbolic constraints or witnesses. */
static XrXirCtfeStatus instance_definition(const XrXirArtifact *artifact,uint32_t function,
    const XrXirArtifact **definition,uint32_t *declaration) {

    const XrXirModule *module=&artifact->module;const XrXirProvenance *proof=module->provenance;
    if (artifact->evaluation_only && (!proof || function!=proof->evaluation.callee)) return XR_XIR_CTFE_NOT_SUPPORTED;
    if (module->stage!=XR_XIR_CHECKED || module->generics || !module->declarations ||
        function>=module->function_count ||
        !proof || !xir_effect_kind_is_closed(proof->kind) || !proof->source ||
        !proof->origins || proof->count!=module->function_count) return XR_XIR_CTFE_BAD_ARTIFACT;
    const XrXirOrigin *origin=&proof->origins[function];const XrXirModule *source=&proof->source->module;
    if (module->functions[function].parameter_count || !origin->argument_count || !origin->arguments || !source->generics ||
        origin->function>=source->function_count ||
        source->generics[origin->function].parameter_count!=origin->argument_count ||
        source->functions[origin->function].parameter_count) return XR_XIR_CTFE_NOT_SUPPORTED;
    *definition=proof->source;*declaration=origin->function;return XR_XIR_CTFE_OK;
}
static XrXirStatus instance_inputs_match(const XrXirCompileContext *context,
    const XrXirArtifact *checked,const XrXirArtifact *lowered,const XirCtfeFrameScope *scope,
    XrCompileRequestControl *control) {
    if (checked->context.resources!=context->resources ||
        lowered->context.resources!=context->resources || !scope->reachable) return XR_XIR_BAD_STRUCTURE;
    if (!XR_XIR_PARANOID) return xir_receive_poll(control);
    XrXirCheckedPacket current={0};XrXirStatus status=instance_packet_write(checked,&current,control);
    if (status==XR_XIR_OK) status=xir_artifact_verify_ctfe(lowered,scope,control);
    if (status==XR_XIR_OK) {
        const XrXirCheckedPacket *original=&lowered->checked_packet;
        if (current.length!=original->length || !original->bytes) status=XR_XIR_BAD_STRUCTURE;
        else {
            int order=0;status=xir_receive_compare(control,current.bytes,original->bytes,current.length,&order);
            if (status==XR_XIR_OK && order) status=XR_XIR_BAD_STRUCTURE;
        }
    }
    xr_xir_compile_checked_packet_free(&current);return status;
}
static bool instance_view_empty(const XirCtfeInstanceView *view) {
    return !view->checked && !view->definition && !view->result_types && !view->result_target &&
        !view->value && !view->instance_function && !view->definition_function;
}
static XirCtfeInstanceView instance_result_view(const XrXirArtifact *checked,const XrXirArtifact *lowered,
    const XrXirArtifact *definition,const XrXirValue *value,uint32_t function,uint32_t declaration) {
    return (XirCtfeInstanceView){.checked=checked,.definition=definition,.result_types=lowered->module.types,
        .result_target=&lowered->target,.value=value,.instance_function=function,.definition_function=declaration};
}
XR_FUNC void xr_xir_compile_ctfe_instance_free(XirCtfeInstanceResult *owner) {
    if (!owner) return;
    xr_xir_value_drop(&owner->value);
    xr_xir_compile_artifact_free(owner->lowered);
    xr_xir_compile_artifact_free(owner->checked);
    xr_compile_resources_free(owner->scope.reachable);
    xr_compile_resources_free(owner);
}
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_instance(const XirCtfeInstanceRequest *request,XrCompileRequestControl *control,
    XirCtfeInstanceResult **output) {
    if (!request || !request->checked || !output || *output || !instance_limits_valid(request))
        return XR_XIR_CTFE_BAD_ARGUMENT;
    XrXirCtfeStatus controlled=instance_control_poll(control);
    if (controlled!=XR_XIR_CTFE_OK) return controlled;
    const XrXirArtifact *input=request->checked;
    if (!xir_compile_context_valid(&input->context)) return XR_XIR_CTFE_BAD_ARTIFACT;
    XrXirStatus status=XR_XIR_OK;
    if(XR_XIR_PARANOID)status=xir_artifact_verify(input,NULL,control);
    if (status!=XR_XIR_OK) return instance_compile_status(status);
    const XrXirArtifact *definition=NULL;uint32_t declaration=0;
    XrXirCtfeStatus admitted=instance_definition(input,request->function,&definition,&declaration);
    if (admitted!=XR_XIR_CTFE_OK) return admitted;
    (void)definition;(void)declaration;
    XirCtfeInstanceResult *owner=xir_type_copy_zero(&input->context,1,sizeof(*owner),&status,control);
    if (!owner) return instance_compile_status(status);

    owner->context=input->context;owner->function=request->function;
    status=instance_checked_receive(input,&owner->checked,control);
    if (status==XR_XIR_OK) {
        controlled=instance_control_poll(control);
        if (controlled!=XR_XIR_CTFE_OK) { xr_xir_compile_ctfe_instance_free(owner);return controlled; }
        owner->scope=(XirCtfeFrameScope){.roots=&owner->function,.count=1};
        status=xir_ctfe_lower_borrow(owner->checked,&request->target,&owner->scope,control,&owner->lowered,NULL);
    }
    if (status!=XR_XIR_OK) { xr_xir_compile_ctfe_instance_free(owner);return instance_compile_status(status); }
    XirCtfeBatchRequest call={.artifact=owner->lowered,.functions=&owner->function,.count=1,
        .target=request->target,.limits=request->limits,.call_depth=request->call_depth};
    memcpy(call.checked_identity,owner->lowered->checked_identity,sizeof(call.checked_identity));
    uint32_t failed_index=UINT32_MAX;
    admitted=xir_ctfe_scoped_batch_at(&call,&owner->scope,control,&owner->value,&failed_index);
    if (admitted!=XR_XIR_CTFE_OK) { xr_xir_compile_ctfe_instance_free(owner);return admitted; }

    controlled=instance_control_poll(control);
    if (controlled!=XR_XIR_CTFE_OK) {xr_xir_compile_ctfe_instance_free(owner);return controlled;}
    *output=owner;return XR_XIR_CTFE_OK;
}
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_instance_view(const XirCtfeInstanceResult *owner,
    XirCtfeInstanceView *output) {
    if (!owner || !output || !instance_view_empty(output)) return XR_XIR_CTFE_BAD_ARGUMENT;

    XrXirStatus status=instance_inputs_match(&owner->context,owner->checked,owner->lowered,&owner->scope,NULL);
    if (status!=XR_XIR_OK) return instance_compile_status(status);
    const XrXirArtifact *definition=NULL;uint32_t declaration=0;
    XrXirCtfeStatus admitted=instance_definition(owner->checked,owner->function,&definition,&declaration);
    if (admitted!=XR_XIR_CTFE_OK) return admitted;
    if (owner->lowered->context.resources!=owner->context.resources ||
        owner->lowered->module.functions[owner->function].result!=(XrXirType)owner->value.type)
        return XR_XIR_CTFE_BAD_ARTIFACT;
    *output=instance_result_view(owner->checked,owner->lowered,definition,&owner->value,owner->function,declaration);
    return XR_XIR_CTFE_OK;
}
#include "xxir_ctfe_instance_batch.inc.c"
