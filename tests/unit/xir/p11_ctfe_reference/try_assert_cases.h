/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * try_assert_cases.h - Source-created forced-error panic ownership cases
 */
#include "xir/xxir_format.h"
static XrXirArtifact *slice_try_artifact(XrXirCompileContext *context) {
    XrXirSourceResult source={0};XrXirSourceDiagnostic diagnostic={0};
    XrXirStatus status=slice_source(context,"try_assert_owned",&source,&diagnostic);
    if(status!=XR_XIR_OK) fprintf(stderr,"Try Source %u %d:%d %s\n",status,diagnostic.line,diagnostic.column,diagnostic.message);
    CHECK(status==XR_XIR_OK);const XrXirModule *module=xr_xir_compile_artifact_module(source.checked);
    const XrXirFunction *fold=&module->functions[slice_function(module,"foldedCode")];bool constant=false;
    for(uint32_t i=0;i<fold->instruction_count;++i) {
        const XrXirInstruction *op=&fold->instructions[i];
        CHECK(op->op!=XR_XIR_CALL && op->op!=XR_XIR_INVOKE && op->op!=XR_XIR_CALL_INDIRECT);
        constant|=op->op==XR_XIR_CONST_INT && op->type==XR_XIR_I64 && op->immediate==17;
    }
    CHECK(constant);return slice_lower(context,&source);
}
static void slice_try_message(const XrXirValue *value) {
    static const char expected[]="received \xc3\xa9\0\xe7\x95\x8c";
    const char *bytes=NULL;size_t length=0;
    CHECK(xr_xir_string_view(value,&bytes,&length) && length==sizeof(expected)-1);
    CHECK(!memcmp(bytes,expected,length));
}
static void slice_try_owner(void) {
    XrXirCompileContext context={0};slice_context_new(&context);XrXirArtifact *artifact=slice_try_artifact(&context);
    XrXirCtfeCallRequest request=slice_request(artifact,"message");
    XrXirValue message={0},copy={0};
    CHECK(xr_xir_compile_ctfe_calls(&request,&message)==XR_XIR_CTFE_OK);
    CHECK(xr_xir_value_copy(&message,&copy)==XR_XIR_VALUE_OK);
    xr_xir_value_drop(&message);
    xr_xir_compile_artifact_free(artifact);xr_compile_resources_release(context.resources);
    slice_try_message(&copy);xr_xir_value_drop(&copy);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
static void slice_try_vm(void) {
    XrXirCompileContext context={0};slice_context_new(&context);XrXirArtifact *artifact=slice_try_artifact(&context);
    uint32_t entry=slice_function(&artifact->module,"message");XrXirProgram *program=NULL;
    CHECK(xr_xir_compile_vm_program_take(&artifact,&program)==XR_XIR_OK && !artifact);
    XrXirInstanceConfig config;CHECK(xr_xir_instance_config_init(&config,sizeof(config))==XR_XIR_CALL_READY);
    XrXirInstance *instance=NULL;config.abi_version=35;
    CHECK(xr_xir_instance_new(program,&config,&instance)==XR_XIR_CALL_BAD_ABI && !instance);
    config.abi_version=XR_XIR_CALL_ABI_VERSION;CHECK(xr_xir_instance_new(program,&config,&instance)==XR_XIR_CALL_READY);
    xr_xir_compile_program_drop(program);CHECK(xr_xir_instance_start(instance,entry,NULL,0)==XR_XIR_CALL_READY);
    XrXirInstanceResult result=xr_xir_instance_poll_bounded(instance,UINT64_MAX);
    CHECK(result.outcome.status==XR_XIR_CALL_RETURNED);
    XrXirValue held={0};CHECK(xr_xir_instance_take_result(instance,&held)==XR_XIR_CALL_RETURNED);
    CHECK(xr_xir_instance_free(instance)==XR_XIR_CALL_READY);xr_compile_resources_release(context.resources);
    slice_try_message(&held);xr_xir_value_drop(&held);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
static void slice_try_resources(void) {
    XrXirCompileContext context={0};slice_context_new(&context);XrXirArtifact *artifact=slice_try_artifact(&context);
    XrXirCtfeCallRequest request=slice_request(artifact,"message");
    XrXirValue answer={0};size_t start=source_fixture_compile_attempts;
    CHECK(xr_xir_compile_ctfe_calls(&request,&answer)==XR_XIR_CTFE_OK);
    size_t sites=source_fixture_compile_attempts-start;CHECK(sites>=3);
    slice_try_message(&answer);xr_xir_value_drop(&answer);
    XrCompileResourceStats before={0},after={0};
    CHECK(xr_compile_resources_stats(context.resources,&before)==XR_COMPILE_RESOURCE_OK);
    for(size_t site=0;site<sites;++site) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+site;
        XrXirCtfeStatus status=xr_xir_compile_ctfe_calls(&request,&answer);
        source_fixture_compile_fail_at=SIZE_MAX;
        CHECK(status==XR_XIR_CTFE_OUT_OF_MEMORY && source_fixture_compile_injected);
        CHECK(!answer.type && !answer.reserved && !answer.payload);
        CHECK(xr_compile_resources_stats(context.resources,&after)==XR_COMPILE_RESOURCE_OK && before.held_bytes==after.held_bytes);
        CHECK(xr_xir_compile_ctfe_calls(&request,&answer)==XR_XIR_CTFE_OK);
        slice_try_message(&answer);xr_xir_value_drop(&answer);
        CHECK(xr_compile_resources_stats(context.resources,&after)==XR_COMPILE_RESOURCE_OK && before.held_bytes==after.held_bytes);
    }
    xr_xir_compile_artifact_free(artifact);xr_compile_resources_release(context.resources);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
static void slice_try_controls(void) {
    XrXirCompileContext context={0};slice_context_new(&context);XrXirArtifact *artifact=slice_try_artifact(&context);
    XrXirCtfeCallRequest request=slice_request(artifact,"message");
    for(unsigned mode=0;mode<2;++mode) {
        SliceArgumentCancel cancel={0,1};XrCompileRequestControl control={0};
        XrCompileRequestOptions options=mode?(XrCompileRequestOptions){.deadline_mode=XR_COMPILE_DEADLINE_AFTER}:
            (XrCompileRequestOptions){.cancel_poll=slice_argument_cancel_poll,.cancel_context=&cancel};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);request.evaluation.control=&control;
        XrXirValue output={0};CHECK(xr_xir_compile_ctfe_calls(&request,&output)==(mode?XR_XIR_CTFE_DEADLINE:XR_XIR_CTFE_CANCELLED));
        CHECK(!output.type && !output.payload);
    }
    request.evaluation.control=NULL;XrXirValue value={0};CHECK(xr_xir_compile_ctfe_calls(&request,&value)==XR_XIR_CTFE_OK);
    xr_xir_value_drop(&value);request=slice_request(artifact,"raw");
    CHECK(xr_xir_compile_ctfe_calls(&request,&value)==XR_XIR_CTFE_TRY_ASSERT_FAILURE && !value.type && !value.payload);
    request=slice_request(artifact,"originalPanic");CHECK(xr_xir_compile_ctfe_calls(&request,&value)==XR_XIR_CTFE_DIVIDE_BY_ZERO && !value.type && !value.payload);
    xr_xir_compile_artifact_free(artifact);xr_compile_resources_release(context.resources);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    puts("Cancelled/deadline stay outside business/panic; uncaught try has exact failure and division is diagnosed");
}
static void slice_try_memory(void) {
    uint64_t peak=0;CHECK(slice_memory_attempt("try_assert_owned",0,&peak)==XR_XIR_OK && peak>1);
    CHECK(slice_memory_attempt("try_assert_owned",peak-1,NULL)==XR_XIR_MEMORY_LIMIT);
    CHECK(slice_memory_attempt("try_assert_owned",peak,NULL)==XR_XIR_OK && slice_memory_attempt("try_assert_owned",peak+1,NULL)==XR_XIR_OK);
    fprintf(stderr,"Try Source measured held peak %llu +/-1; no fixed size contract\n",(unsigned long long)peak);
}

static void slice_try_rejections(void) {
    XrXirCompileContext context={0};slice_context_new(&context);XrXirSourceResult source={0};XrXirSourceDiagnostic source_diagnostic={0};
    CHECK(slice_source(&context,"try_assert_owned",&source,&source_diagnostic)==XR_XIR_OK);
    const XrXirArtifact *artifact=source.checked;XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(artifact,&packet,NULL)==XR_XIR_OK && packet.length>=64);
    uint8_t contract[4];memcpy(contract,packet.bytes+12,4);memset(packet.bytes+12,0,4);packet.bytes[12]=100;
    XrXirArtifact *rejected=NULL;CHECK(xr_xir_compile_checked_read(&context,packet.bytes,packet.length,&rejected,NULL)==XR_XIR_BAD_STRUCTURE && !rejected);
    memcpy(packet.bytes+12,contract,4);xr_xir_compile_checked_packet_free(&packet);
    XrXirModule module=artifact->module;uint32_t f=slice_function(&module,"raw");
    const XrXirFunction *function=&module.functions[f];
    XrXirFunction *functions=xr_malloc(module.function_count*sizeof(*functions));
    XrXirInstruction *instructions=xr_malloc(function->instruction_count*sizeof(*instructions));CHECK(functions && instructions);
    memcpy(functions,module.functions,module.function_count*sizeof(*functions));
    memcpy(instructions,function->instructions,function->instruction_count*sizeof(*instructions));
    functions[f].instructions=instructions;module.functions=functions;
    CHECK(xr_xir_compile_structure_verify_v2(&context,&module,artifact->construction,NULL)==XR_XIR_OK);
    uint32_t boolean=UINT32_MAX,panic=UINT32_MAX;
    for(uint32_t i=0;i<function->instruction_count;++i) {
        if(instructions[i].op==XR_XIR_CONST_BOOL) boolean=function->parameter_count+i;
        if(instructions[i].op==XR_XIR_PANIC_ERROR) panic=i;
    }
    CHECK(boolean!=UINT32_MAX && panic!=UINT32_MAX);instructions[panic].args[0]=boolean;
    XrXirDiagnostic diagnostic={0};
    CHECK(xr_xir_compile_structure_verify_v2(&context,&module,artifact->construction,&diagnostic)==XR_XIR_BAD_TYPE);
    CHECK(diagnostic.function==f && diagnostic.instruction==panic);
    xr_free(instructions);xr_free(functions);xr_xir_compile_source_result_free(&source);xr_compile_resources_release(context.resources);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    puts("Actual Source-derived PANIC_ERROR rejects Bool operand; old Checked100 and Call35 cannot enter");
}
