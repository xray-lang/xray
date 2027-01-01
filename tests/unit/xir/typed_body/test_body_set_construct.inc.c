/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Array construction publishes complete Set loops and retires failed producers. */
#include "xir/xxir_internal.h"
static XrXirStatus collection_source_receive(const XrXirCompileContext *compile, const char *source,
    XrCompileRequestControl *control, XrXirSourceResult *result) {
    XrCompilerSession *session=NULL;
    XrCompileResourceStatus resource=xr_compile_session_new(compile->resources,&session);
    if(resource!=XR_COMPILE_RESOURCE_OK)return resource==XR_COMPILE_RESOURCE_OUT_OF_MEMORY?XR_XIR_OUT_OF_MEMORY:XR_XIR_BAD_STRUCTURE;
    if(control)resource=xr_compile_session_bind_request(session,control);
    if(resource!=XR_COMPILE_RESOURCE_OK){xr_compile_session_free(session);return XR_XIR_BAD_STRUCTURE;}
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,"collection-construction",NULL};
    XrXirSourceRequest request={session,NULL,&authority,compile,NULL,NULL,XR_XIR_PROGRAM,NULL, XR_XIR_HOST_TARGET};
    XrXirSourceText text={NULL,source,strlen(source)};XrXirSourceFailure failure={0};
    XrXirStatus status=xr_xir_compile_source_check_text(&request,&text,result,NULL,&failure);
    xr_xir_compile_source_failure_free(&failure);xr_compile_session_free(session);return status;
}
static void collection_source_retire(XrXirSourceResult *result) {
    xr_xir_compile_source_snapshot_free(result->snapshot);xr_xir_compile_artifact_free(result->checked);
    *result=(XrXirSourceResult){0};
}
static uint32_t interface_call_count(const XrXirModule *module,uint32_t target) {
    uint32_t calls=0;
    for(uint32_t f=0;f<module->function_count;++f)for(uint32_t n=0;n<module->functions[f].instruction_count;++n) {
        XrXirInstruction op=module->functions[f].instructions[n];
        calls+=op.op==XR_XIR_CALL && op.immediate==(int64_t)target;
    }
    return calls;
}
static void interface_array_receivers(void) {
    XrCompileResources *resources=NULL;XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    char source[]="interface Score { score() -> i64 add(n: i64) -> i64 }\n"
        "class A implements Score { init() {} score() -> i64 { return 1 } add(x: i64) -> i64 { return x+1 } }\n"
        "class B implements Score { init() {} score() -> i64 { return 2 } add(y: i64) -> i64 { return y+2 } }\n"
        "class C implements Score { init() {} score() -> i64 { return 3 } add(z: i64) -> i64 { return z+3 } }\n"
        "fn tick() -> i64 { print(0); return 7 }\n"
        "var values=[B(),A(),B()]\nfor (item in values) { print(item.score()); print(item.add(tick())) }\n";
    XrXirSourceResult result={0};
    CHECK(collection_source_receive(&compile,source,NULL,&result)==XR_XIR_OK);
    memset(source,0xa5,sizeof(source));
    xr_xir_compile_source_snapshot_free(result.snapshot);result.snapshot=NULL;
    CHECK(xir_artifact_verify(result.checked,NULL, NULL)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    CHECK(module && module->types && module->types->nominals && module->declarations);
    const XrXirImplementationTable *table=module->declarations->implementations;
    CHECK(table && table->count==3);
    const XrXirNominalTable *nominals=module->types->nominals;
    CHECK(nominals->count==4 && nominals->declarations);
    const XrXirNominalDeclaration *view=&nominals->declarations[3];
    CHECK(view->kind==XR_XIR_NOMINAL_ENUM && view->variant_count==2 && view->field_count==2);
    /* The argument producer must dominate the tag split, not be cloned into each arm. */
    uint32_t producer=UINT32_MAX;
    for(uint32_t f=0;f<module->function_count;++f)
        if(module->functions[f].name_length==4 && !memcmp(module->functions[f].name,"tick",4))producer=f;
    CHECK(producer!=UINT32_MAX && interface_call_count(module,producer)==1);
    for(uint32_t i=0;i<table->count;++i) {
        const XrXirImplementation *record=&table->records[i];
        CHECK(record->binding_count==2 && record->nominal_declaration<3);
        XrXirLiteral name=nominals->declarations[record->nominal_declaration].name;
        for(uint32_t b=0;b<record->binding_count;++b) {
            uint32_t calls=interface_call_count(module,record->bindings[b].function);
            CHECK(name.length==1 && calls==(name.bytes[0]=='C'?0u:1u));
        }
    }
    collection_source_retire(&result);
    xr_compile_resources_release(resources);CHECK(!physical_live && !physical_bytes);
}
static void set_construct_receivers(void) {
    XrCompileResources *resources=NULL;XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCompileContext compile={.resources=resources,.limits=xr_xir_compile_default_limits()};
    char source[]="fn values()->Array<i64>{const first=[1,2];return [...first,1]}\nfn main(){const value=Set(values());print(len(value))}\nmain()\n";
    XrXirSourceResult result={0};size_t first=physical_attempts;
    CHECK(collection_source_receive(&compile,source,NULL,&result)==XR_XIR_OK);
    size_t sites=physical_attempts-first;CHECK(sites>0);memset(source,0xa5,sizeof(source));
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);CHECK(module);
    uint32_t factory=UINT32_MAX,creates=0,inserts=0,calls=0;
    for(uint32_t f=0;f<module->function_count;++f)
        if(module->functions[f].name_length==6 && !memcmp(module->functions[f].name,"values",6))factory=f;
    CHECK(factory!=UINT32_MAX);
    for(uint32_t f=0;f<module->function_count;++f)for(uint32_t n=0;n<module->functions[f].instruction_count;++n) {
        XrXirInstruction op=module->functions[f].instructions[n];
        creates+=op.op==XR_XIR_SET_NEW;inserts+=op.op==XR_XIR_SET_ADD;
        calls+=op.op==XR_XIR_CALL && op.immediate==(int64_t)factory;
    }
    CHECK(creates==1 && inserts==1 && calls==1 && xir_artifact_verify(result.checked,NULL, NULL)==XR_XIR_OK);
    collection_source_retire(&result);size_t live=physical_live,bytes=physical_bytes;
    memcpy(source,"fn values()->Array<i64>{const first=[1,2];return [...first,1]}\nfn main(){const value=Set(values());print(len(value))}\nmain()\n",sizeof(source));
    for(size_t point=0;point<sites;point=fault_point_next(point,sites)) {
        physical_fail=physical_attempts+point;XrXirStatus status=collection_source_receive(&compile,source,NULL,&result);physical_fail=SIZE_MAX;
        if(status!=XR_XIR_OUT_OF_MEMORY)fprintf(stderr,"Set source fault %zu/%zu status %u\n",point,sites,(unsigned)status);
        CHECK(status==XR_XIR_OUT_OF_MEMORY && !result.checked && !result.snapshot);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    Cancel cancellation={0,SIZE_MAX};XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&cancellation};
    XrCompileRequestControl control={0};CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(collection_source_receive(&compile,source,&control,&result)==XR_XIR_OK);
    size_t polls=cancellation.polls;collection_source_retire(&result);CHECK(polls>0);
    for(size_t point=1;point<=polls;point=fault_point_next(point,polls+1)) {
        cancellation=(Cancel){0,point};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(collection_source_receive(&compile,source,&control,&result)==XR_XIR_CANCELLED && !result.checked && !result.snapshot);
        CHECK(physical_live==live && physical_bytes==bytes);
    }
    xr_compile_resources_release(resources);CHECK(!physical_live && !physical_bytes);
}
