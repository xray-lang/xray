/* Folded JSON: exact static domain, real Source/Checked cold ownership. */
#include "xir/xxir_json_value.h"
#include "xir/xxir_json_codec_selection.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_defaults_internal.h"
#include "xir/xxir_array.h"
#include "xir/xxir_map.h"
#include "xir/xxir_compile_domain.h"
#include "xir/xxir_type_arena.h"
#include "types/xcompile_memory.h"
#include "types/xty_pool.h"
#include "xir/xxir_source.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_constraint_proof_internal.h"
#include "types/xty_description.h"
#include "xir/xxir_internal.h"
#include "xir/xxir_instruction_flow.h"
#include "xir/xxir_library_catalog.h"
#include "base/xsha256.h"
#include "xir/xxir_value.h"
#include "xir/xxir_typed_literal.h"
#include "xir/xxir_typed_conversion.h"
#include "toolchain/xcompiler_session.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
#include "../xir_source_compile_owner.h"
static const char json_domain_source[]="struct User {name:string;age:i64}\n"
    "var user=User{name:\"Alice\",age:30}\n"
    "var data:JSON.Object={\"name\":\"Alice\",\"age\":30,\"ok\":true,\"ratio\":1.5,\"nil\":null}\n"
    "data[\"traceId\"]=\"req-1\"\n"
    "var direct:Map<string,JSON.Value>=data\nvar back:JSON.Object=direct\n"
    "var present:JSON.Value=null\nvar absent:JSON.Value?=null\nvar some:JSON.Value?=present\n"
    "var path:JSON.Path=[\"user\",0]\n";
static void zero(void) {CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);}
static XrXirStatus check_text(const char *text,size_t length,XrCompileRequestControl *control,XrXirSourceResult *output) {
    XrXirCompileContext context={0};XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrCompileResourceStatus made=xr_compile_resources_new(&limits,&context.resources);
    if(made!=XR_COMPILE_RESOURCE_OK)return xir_compile_resource_status(made);
    context.limits=xr_xir_compile_default_limits();XrCompilerSession *session=NULL;
    made=xr_compile_session_new(context.resources,&session);
    if(made==XR_COMPILE_RESOURCE_OK && control)made=xr_compile_session_bind_request(session,control);
    XrXirStatus status=xir_compile_resource_status(made);
    if(status==XR_XIR_OK) {
        XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,"folded-json-domain",NULL};
        XrXirSourceRequest request={.session=session,.authority=&authority,.context=&context,.linkage_kind=XR_XIR_PROGRAM, .target = XR_XIR_HOST_TARGET};
        XrXirSourceDiagnostic diagnostic={0};
        status=xr_xir_compile_source_check_text(&request,&(XrXirSourceText){NULL,text,length},output,&diagnostic,NULL);
        CHECK(diagnostic.status==status);
        if(status!=XR_XIR_OK && status!=XR_XIR_OUT_OF_MEMORY && status!=XR_XIR_CANCELLED)
            fprintf(stderr,"JSON source status=%u line=%d column=%d: %s\n",(unsigned)status,
                diagnostic.line,diagnostic.column,diagnostic.message);
    }
    xr_compile_session_free(session);xr_compile_resources_release(context.resources);return status;
}
static void facts(const XrXirArtifact *artifact) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);CHECK(module && module->stage==XR_XIR_CHECKED);
    uint32_t objects=0,nullable=0,inject=0,nulls=0,none=0,some=0;
    for(uint32_t t=0;t<module->types->count;++t) {
        XrXirType type=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+t);
        if(xr_xir_json_object_type(module->types,type))++objects;
        if(xr_xir_type_is_nullable(module->types,type) && xr_xir_nullable_element(module->types,type)==XR_XIR_JSON_VALUE)++nullable;
    }
    CHECK(objects==1 && nullable==1);
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *fn=&module->functions[f];
        for(uint32_t i=0;i<fn->instruction_count;++i) {
            const XrXirInstruction *op=&fn->instructions[i];
            if(op->op==XR_XIR_JSON_NULL){CHECK(op->type==XR_XIR_JSON_VALUE);++nulls;}
            if(op->op==XR_XIR_JSON_VALUE_INJECT) {
                CHECK(op->type==XR_XIR_JSON_VALUE && xr_xir_json_implicit_scalar(xr_xir_operand_type(fn,op->args[0])));++inject;
            }
            if(op->op==XR_XIR_NULLABLE_NONE && xr_xir_nullable_element(module->types,op->type)==XR_XIR_JSON_VALUE)++none;
            if(op->op==XR_XIR_NULLABLE_SOME && xr_xir_nullable_element(module->types,op->type)==XR_XIR_JSON_VALUE)++some;
        }
    }
    CHECK(inject>=5 && nulls>=2 && none>=1 && some>=1);
    XrXirDiagnostic diagnostic={0};CHECK(xr_xir_compile_artifact_verify(artifact,&diagnostic)==XR_XIR_OK);
}
static void packet_failures(const XrXirArtifact *producer) {
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    XrXirCheckedPacket measured={0};XrXirDiagnostic diagnostic={0};
    source_fixture_compile_attempts=0;
    CHECK(xr_xir_compile_checked_write(producer,&measured,&diagnostic)==XR_XIR_OK);
    size_t writer_sites=source_fixture_compile_attempts;CHECK(writer_sites);
    xr_xir_compile_checked_packet_free(&measured);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    for(size_t p=0;p<writer_sites;++p) {
        source_fixture_compile_attempts=0;source_fixture_compile_fail_at=p;source_fixture_compile_injected=false;
        XrXirCheckedPacket refused={0};
        CHECK(xr_xir_compile_checked_write(producer,&refused,&diagnostic)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && !refused.bytes && !refused.length);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    XrXirCheckedPacket packet={0};CHECK(xr_xir_compile_checked_write(producer,&packet,&diagnostic)==XR_XIR_OK);
    live=source_fixture_compile_live;bytes=source_fixture_compile_bytes;
    size_t reader_sites=0;
    for(size_t p=0;p<=reader_sites;++p) {
        source_fixture_compile_attempts=0;source_fixture_compile_fail_at=p?p-1:SIZE_MAX;source_fixture_compile_injected=false;
        XrXirCompileContext context={0};XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
        XrCompileResourceStatus made=xr_compile_resources_new(&limits,&context.resources);
        XrXirStatus status=xir_compile_resource_status(made);XrXirArtifact *received=NULL;
        if(status==XR_XIR_OK) {
            context.limits=xr_xir_compile_default_limits();
            status=xr_xir_compile_checked_read(&context,packet.bytes,packet.length,&received,&diagnostic);
        }
        if(!p) {CHECK(status==XR_XIR_OK);reader_sites=source_fixture_compile_attempts;CHECK(reader_sites);facts(received);}
        else {CHECK(status==XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected && !received);}
        xr_xir_compile_artifact_free(received);if(context.resources)xr_compile_resources_release(context.resources);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    xr_xir_compile_checked_packet_free(&packet);
    printf("Folded JSON packet FI: writer=%zu reader=%zu\n",writer_sites,reader_sites);
}
typedef struct JsonColdCancel {size_t polls,after;} JsonColdCancel;
static bool json_cold_cancel(const void *opaque) {
    JsonColdCancel *state=(JsonColdCancel *)opaque;return ++state->polls>=state->after;
}
static void packet_controls(const XrXirArtifact *producer) {
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    JsonColdCancel state={0,SIZE_MAX};XrCompileRequestControl control={0};
    XrCompileRequestOptions options={.cancel_poll=json_cold_cancel,.cancel_context=&state};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    XrXirCheckedPacket packet={0};CHECK(xir_checked_write(producer,&packet,NULL,&control)==XR_XIR_OK);
    size_t writes=state.polls;xr_xir_compile_checked_packet_free(&packet);CHECK(writes);
    for(size_t point=1;point<=writes;++point) {
        state=(JsonColdCancel){0,point};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xir_checked_write(producer,&packet,NULL,&control)==XR_XIR_CANCELLED && !packet.bytes && !packet.length);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    CHECK(xr_xir_compile_checked_write(producer,&packet,NULL)==XR_XIR_OK);
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    size_t held=source_fixture_compile_live,held_bytes=source_fixture_compile_bytes;
    state=(JsonColdCancel){0,SIZE_MAX};control=(XrCompileRequestControl){0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *received=NULL;CHECK(xir_checked_read(&context,packet.bytes,packet.length,&received,NULL,&control)==XR_XIR_OK);
    size_t reads=state.polls;facts(received);xr_xir_compile_artifact_free(received);received=NULL;CHECK(reads);
    for(size_t point=1;point<=reads;++point) {
        state=(JsonColdCancel){0,point};control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xir_checked_read(&context,packet.bytes,packet.length,&received,NULL,&control)==XR_XIR_CANCELLED && !received);
        CHECK(source_fixture_compile_live==held && source_fixture_compile_bytes==held_bytes);
    }
    xr_compile_resources_release(context.resources);xr_xir_compile_checked_packet_free(&packet);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    printf("Folded JSON packet control: writer=%zu reader=%zu cancellation prefixes\n",writes,reads);
}
static void owned_receiving(void) {
    char *buffer=malloc(sizeof(json_domain_source)-1);CHECK(buffer);memcpy(buffer,json_domain_source,sizeof(json_domain_source)-1);
    XrXirSourceResult result={0};CHECK(check_text(buffer,sizeof(json_domain_source)-1,NULL,&result)==XR_XIR_OK);
    memset(buffer,0xa5,sizeof(json_domain_source)-1);free(buffer);facts(result.checked);packet_failures(result.checked);packet_controls(result.checked);
    XrXirCheckedPacket packet={0};XrXirDiagnostic diagnostic={0};
    CHECK(xr_xir_compile_checked_write(result.checked,&packet,&diagnostic)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirCompileContext context={0};XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);context.limits=xr_xir_compile_default_limits();
    XrXirArtifact *received=NULL;CHECK(xr_xir_compile_checked_read(&context,packet.bytes,packet.length,&received,&diagnostic)==XR_XIR_OK);
    xr_compile_resources_release(context.resources);
    memset(packet.bytes,0xa5,packet.length);xr_xir_compile_checked_packet_free(&packet);facts(received);
    XrXirTarget target=XR_XIR_HOST_TARGET;XrXirArtifact *lowered=NULL;
    CHECK(xr_xir_compile_lower(received,&target,NULL,&lowered,&diagnostic)!=XR_XIR_OK && !lowered);
    xr_xir_compile_artifact_free(received);zero();
}
typedef struct Cancel {size_t polls,trigger;} Cancel;
static bool cancel(const void *opaque) {Cancel *state=(Cancel *)opaque;++state->polls;return state->trigger && state->polls>=state->trigger;}
static void failures_for(const char *program, size_t length, bool inspect_folded) {
    size_t sites=0;
    for(size_t p=0;p<=sites;++p) {
        source_fixture_compile_attempts=0;source_fixture_compile_fail_at=p?p-1:SIZE_MAX;source_fixture_compile_injected=false;
        XrXirSourceResult result={0};XrXirStatus status=check_text(program,length,NULL,&result);
        if(!p) {CHECK(status==XR_XIR_OK);sites=source_fixture_compile_attempts;CHECK(sites);if (inspect_folded) facts(result.checked);}
        else {CHECK(source_fixture_compile_injected && status==XR_XIR_OUT_OF_MEMORY);CHECK(!result.checked && !result.snapshot);}
        xr_xir_compile_source_result_free(&result);zero();
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    size_t polls=0;
    for(size_t p=0;p<=polls;++p) {
        Cancel state={0,p};XrCompileRequestControl control={0};
        CHECK(xr_compile_request_control_init(&(XrCompileRequestOptions){.cancel_poll=cancel,.cancel_context=&state},&control)==XR_COMPILE_RESOURCE_OK);
        XrXirSourceResult result={0};XrXirStatus status=check_text(program,length,&control,&result);
        if(!p) {CHECK(status==XR_XIR_OK);polls=state.polls;CHECK(polls);}
        else {CHECK(status==XR_XIR_CANCELLED);CHECK(!result.checked && !result.snapshot);}
        xr_xir_compile_source_result_free(&result);zero();
    }
    printf("Folded JSON: FI=%zu cancel-prefixes=%zu physical=0/0\n",sites,polls);
}
static XrXirStatus check_script(const XrXirCompileContext *compile,const char *logical,const char *text,
    XrXirLinkageKind kind,const XrXirLibraryCatalog *catalog,XrCompileRequestControl *control,XrXirSourceResult *output) {
    XrCompilerSession *session=NULL;XrCompileResourceStatus made=xr_compile_session_new(compile->resources,&session);
    if(made!=XR_COMPILE_RESOURCE_OK)return xir_compile_resource_status(made);
    if(control)made=xr_compile_session_bind_request(session,control);
    if(made!=XR_COMPILE_RESOURCE_OK){xr_compile_session_free(session);return xir_compile_resource_status(made);}
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,JSON_LIBRARY_ROOT};
    char path[2048];int length=snprintf(path,sizeof(path),"%s/%s",JSON_LIBRARY_ROOT,logical);
    CHECK(length>0 && (size_t)length<sizeof(path));
    XrXirSourceRequest request={.session=session,.entry_path=path,.authority=&authority,
        .context=compile,.linkage_kind=kind,.libraries=catalog, .target = XR_XIR_HOST_TARGET};
    XrXirSourceDiagnostic diagnostic={0};
    XrXirStatus status=xr_xir_compile_source_check_text(&request,&(XrXirSourceText){logical,text,strlen(text)},output,&diagnostic,NULL);
    if(status!=XR_XIR_OK && status!=XR_XIR_OUT_OF_MEMORY && status!=XR_XIR_CANCELLED)
        fprintf(stderr,"JSON library %s: %u %s\n",logical,(unsigned)status,diagnostic.message);
    xr_compile_session_free(session);return status;
}
#include "json_catalog_controls.inc.c"
static void cold_catalog_case(const char *text, const char *body, const char *negative) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext producer={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&producer.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirSourceResult source_result={0};CHECK(check_script(&producer,"library.xr",text,XR_XIR_LIBRARY,NULL,NULL,&source_result)==XR_XIR_OK);
    XrXirCheckedPacket packet={0};CHECK(xr_xir_compile_checked_write(source_result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&source_result);xr_compile_resources_release(producer.resources);
    XrXirCompileContext receiving={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&receiving.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirLibraryModuleInput binding={{XR_MODULE_IDENTITY_SCRIPT,NULL,JSON_LIBRARY_ROOT},"library.xr"};
    XrXirLibraryInput input={.packet=packet.bytes,.length=packet.length,.modules=&binding,.module_count=1};
    xr_sha256(packet.bytes,packet.length,input.sha256);XrXirLibraryCatalog *catalog=NULL;
    if (!negative) json_catalog_failures(&input);
    XrXirStatus catalog_status=xr_xir_compile_library_catalog_new_v2(&receiving,&input,1,&catalog);
    if(catalog_status!=XR_XIR_OK)fprintf(stderr,"JSON cold Catalog status=%u\n",(unsigned)catalog_status);
    CHECK(catalog_status==XR_XIR_OK);
    xr_compile_resources_release(receiving.resources);
    memset(packet.bytes,0xa5,packet.length);xr_xir_compile_checked_packet_free(&packet);
    memset(&binding,0xa5,sizeof(binding));memset(&input,0xa5,sizeof(input));
    /* Catalog and importing session share the actual receiving ledger. The
     * consumer artifact owns its own lifetime lease when that Catalog retires. */
    const XrXirCompileContext *consumer=xr_xir_compile_library_catalog_context(catalog);
    CHECK(consumer && consumer->resources);
    if (negative) json_capability_catalog_refusal(consumer, catalog, negative);
    else json_consumer_failures(catalog,body);
    CHECK(check_script(consumer,"consumer.xr",body,XR_XIR_PROGRAM,catalog,NULL,&source_result)==XR_XIR_OK);
    xr_xir_compile_library_catalog_free(catalog);
    CHECK(xr_xir_compile_artifact_verify(source_result.checked,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&source_result);zero();
}
static void cold_catalog(void) {
    const char text[]="export fn wrap(value:JSON.Value)->JSON.Object{return {\"value\":value}}\n"
        "export fn empty()->JSON.Value{return null}\n";
    const char body[]="import {wrap,empty} from \"./library\"\nclass Map{}\n"
        "var object:JSON.Object=wrap(\"payload\")\nvar value:JSON.Value=empty()\n";
    cold_catalog_case(text, body, NULL);
    const char capabilities[] =
        "export fn encode<T>() -> i64 where T: JSON.Encodable {return 1}\n"
        "export fn decode<T>() -> i64 where T: JSON.Decodable {return 2}\n";
    const char positive[] =
        "import {encode,decode} from \"./library\"\n"
        "struct Reading<T>{value:T}\n"
        "var a=encode<Array<rune>>()\nvar b=decode<Reading<string>>()\n";
    const char negative[] =
        "import {decode} from \"./library\"\n"
        "struct Reading<T>{value:T}\nvar b=decode<Reading<Set<i64>>>()\n";
    cold_catalog_case(capabilities, positive, negative);
    json_cold_bound_entailment();
    json_record_map_catalog();
    json_reject_contract_132();
    json_recursive_budget();
}
static void canonical(void) {
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_JSON_VALUE},
        {.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_STRING,.result=XR_XIR_JSON_VALUE}};
    XrXirTypes types={.nodes=nodes,.count=2};XrXirType array=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE,object=(XrXirType)(array+1);
    CHECK(XR_XIR_JSON_ARM_COUNT==7 && xr_xir_json_array_type(&types,array) && xr_xir_json_object_type(&types,object));
    CHECK(xr_xir_json_inject_arm(&types,array)==XR_XIR_JSON_ARRAY_ARM && xr_xir_json_inject_arm(&types,object)==XR_XIR_JSON_OBJECT_ARM);
    CHECK(!xr_xir_json_implicit_scalar(array) && !xr_xir_json_implicit_scalar(object));
    CHECK(xr_xir_json_inject_arm(&types,XR_XIR_UNIT)==XR_XIR_JSON_ARM_COUNT);
    CHECK(!xr_xir_json_implicit_scalar(XR_XIR_I8) && !xr_xir_json_implicit_scalar(XR_XIR_F32));
    nodes[1].element=XR_XIR_I64;CHECK(!xr_xir_json_object_type(&types,object));nodes[1].element=XR_XIR_STRING;
    nodes[0].element=XR_XIR_I64;CHECK(!xr_xir_json_array_type(&types,array));nodes[0].element=XR_XIR_JSON_VALUE;
    nodes[0].flags=1;CHECK(!xr_xir_json_array_type(&types,array));nodes[0].flags=0;
    XrXirValue forged={XR_XIR_JSON_VALUE,0,0};CHECK(!xr_xir_value_valid(&forged));
    XrXirInstruction null={0};const char *reason=NULL;XrXirTypedConversionOrigin origin={.node_id=1};
    CHECK(xr_xir_typed_json_null_check(origin,true,XR_XIR_JSON_VALUE,NULL,&null,&reason)==XR_XIR_OK && null.op==XR_XIR_JSON_NULL);
    null=(XrXirInstruction){.op=XR_XIR_INVALID};
    CHECK(xr_xir_typed_json_null_check(origin,true,XR_XIR_UNIT,NULL,&null,&reason)==XR_XIR_BAD_TYPE && null.op==XR_XIR_INVALID);
}

static void owned_tags(void) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    const XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_JSON_VALUE},
        {.kind=XR_XIR_TYPE_MAP,.element=XR_XIR_STRING,.result=XR_XIR_JSON_VALUE}};
    const XrXirTypes types={.nodes=nodes,.count=2};
    const XrXirType array=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE, object=(XrXirType)(array+1);
    XrXirTypeArena *arena=NULL,*foreign=NULL;
    CHECK(xr_xir_compile_type_arena_new(&context,&types,&arena)==XR_XIR_VALUE_OK);
    CHECK(xr_xir_compile_type_arena_new(&context,&types,&foreign)==XR_XIR_VALUE_OK);
    XrXirDomain *domain=NULL;
    CHECK(xr_xir_domain_new(1048576,&domain)==XR_XIR_VALUE_OK);
    XrXirValueAdmission admission={.arena=arena,.domain=domain,.work=1000000,.scratch_bytes=65536};
    uint64_t baseline=xr_xir_domain_stats(domain).live_bytes;
    XrXirValue boxes[XR_XIR_JSON_ARM_COUNT]={0};
    XrXirValue members[XR_XIR_JSON_ARM_COUNT]={
        {0},{XR_XIR_BOOL,0,1},{XR_XIR_I64,0,-7},{XR_XIR_F64,0,INT64_MIN}};
    CHECK(xr_xir_string_new(domain,"field",5,&members[XR_XIR_JSON_STRING_ARM])==XR_XIR_VALUE_OK);

    XrXirValue refused={0};
    CHECK(xr_xir_json_value_new(NULL,NULL,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    XrXirValueAdmission incomplete=admission;
    incomplete.domain=NULL;
    CHECK(xr_xir_json_value_new(NULL,&incomplete,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    incomplete=admission;
    incomplete.arena=NULL;
    CHECK(xr_xir_json_value_new(NULL,&incomplete,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(!refused.type && !refused.reserved && !refused.payload);
    XrXirDomain *fault_domain=NULL;
    CHECK(xr_xir_compile_domain_new(context.resources,1048576,&fault_domain)==XR_XIR_VALUE_OK);
    XrXirValueAdmission fault=admission;
    fault.domain=fault_domain;
    size_t held=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    source_fixture_compile_fail_at=source_fixture_compile_attempts;
    source_fixture_compile_injected=false;
    CHECK(xr_xir_json_value_new(&members[XR_XIR_JSON_STRING_ARM],&fault,&refused)==XR_XIR_VALUE_OOM);
    source_fixture_compile_fail_at=SIZE_MAX;
    CHECK(source_fixture_compile_injected && !refused.type && !refused.reserved && !refused.payload);
    CHECK(source_fixture_compile_live==held && source_fixture_compile_bytes==bytes);
    xr_xir_domain_drop(fault_domain);

    CHECK(xr_xir_json_value_new(NULL,&admission,&boxes[XR_XIR_JSON_NULL_ARM])==XR_XIR_VALUE_OK);
    int64_t null_payload=boxes[XR_XIR_JSON_NULL_ARM].payload;
    CHECK(xr_xir_json_value_new(NULL,&admission,&boxes[XR_XIR_JSON_NULL_ARM])==XR_XIR_VALUE_BAD_ARGUMENT &&
        boxes[XR_XIR_JSON_NULL_ARM].payload==null_payload);
    for (unsigned arm=XR_XIR_JSON_BOOL_ARM;arm<=XR_XIR_JSON_STRING_ARM;++arm)
        CHECK(xr_xir_json_value_new(&members[arm],&admission,&boxes[arm])==XR_XIR_VALUE_OK);
    CHECK(xr_xir_array_new(array,boxes,XR_XIR_JSON_ARRAY_ARM,&admission,&members[XR_XIR_JSON_ARRAY_ARM])==XR_XIR_VALUE_OK);
    CHECK(xr_xir_json_value_new(&members[XR_XIR_JSON_ARRAY_ARM],&admission,&boxes[XR_XIR_JSON_ARRAY_ARM])==XR_XIR_VALUE_OK);
    CHECK(xr_xir_map_new(object,&members[XR_XIR_JSON_STRING_ARM],&boxes[XR_XIR_JSON_ARRAY_ARM],1,
        &admission,&members[XR_XIR_JSON_OBJECT_ARM])==XR_XIR_VALUE_OK);
    CHECK(xr_xir_json_value_new(&members[XR_XIR_JSON_OBJECT_ARM],&admission,&boxes[XR_XIR_JSON_OBJECT_ARM])==XR_XIR_VALUE_OK);

    XrXirValueAdmission other=admission;other.arena=foreign;
    CHECK(xr_xir_json_value_new(&members[XR_XIR_JSON_ARRAY_ARM],&other,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_json_value_new(&members[XR_XIR_JSON_NULL_ARM],&admission,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(!refused.type && !refused.reserved && !refused.payload);
    XrXirJsonArm observed=XR_XIR_JSON_ARM_COUNT;
    CHECK(xr_xir_json_value_arm(&boxes[XR_XIR_JSON_NULL_ARM],foreign,&observed)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(observed==XR_XIR_JSON_ARM_COUNT);
    CHECK(xr_xir_json_value_scalar(&boxes[XR_XIR_JSON_I64_ARM],foreign,XR_XIR_I64,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_json_value_scalar(&boxes[XR_XIR_JSON_I64_ARM],arena,XR_XIR_I32,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_json_value_scalar(&boxes[XR_XIR_JSON_STRING_ARM],foreign,XR_XIR_STRING,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(xr_xir_json_value_scalar(&boxes[XR_XIR_JSON_ARRAY_ARM],arena,array,&refused)==XR_XIR_VALUE_BAD_ARGUMENT);
    CHECK(!refused.type && !refused.reserved && !refused.payload);
    for (unsigned arm=0;arm<XR_XIR_JSON_ARM_COUNT;++arm) {
        CHECK(xr_xir_json_value_arm(&boxes[arm],arena,&observed)==XR_XIR_VALUE_OK && (unsigned)observed==arm);
        CHECK(xr_xir_value_admit(&boxes[arm],XR_XIR_JSON_VALUE,&admission)==XR_XIR_VALUE_OK);
        const XrXirType families[]={XR_XIR_I64,XR_XIR_F64,XR_XIR_BOOL,XR_XIR_STRING};
        for (unsigned i=0;i<sizeof(families)/sizeof(families[0]);++i) {
            XrXirValue scalar={0};
            XrXirValueStatus got=xr_xir_json_value_scalar(&boxes[arm],arena,families[i],&scalar);
            if (members[arm].type==(uint32_t)families[i]) {
                CHECK(got==XR_XIR_VALUE_OK && scalar.type==members[arm].type && !scalar.reserved);
                CHECK(xr_xir_json_value_scalar(&boxes[arm],arena,families[i],&scalar)==XR_XIR_VALUE_BAD_ARGUMENT);
                CHECK(scalar.payload==members[arm].payload);
                xr_xir_value_drop(&scalar);
            } else CHECK(got==XR_XIR_VALUE_BAD_ARGUMENT && !scalar.type && !scalar.reserved && !scalar.payload);
        }
    }

    XrXirValue retained={0},text={0};
    CHECK(xr_xir_json_value_scalar(&boxes[XR_XIR_JSON_STRING_ARM],arena,XR_XIR_STRING,&text)==XR_XIR_VALUE_OK);
    CHECK(xr_xir_value_copy(&boxes[XR_XIR_JSON_OBJECT_ARM],&retained)==XR_XIR_VALUE_OK);
    for (unsigned arm=0;arm<XR_XIR_JSON_ARM_COUNT;++arm) {
        xr_xir_value_drop(&members[arm]);
        xr_xir_value_drop(&boxes[arm]);
    }
    xr_xir_compile_type_arena_drop(foreign);
    xr_xir_compile_type_arena_drop(arena);
    CHECK(xr_xir_json_value_arm(&retained,xr_xir_value_arena(&retained),&observed)==XR_XIR_VALUE_OK &&
        observed==XR_XIR_JSON_OBJECT_ARM);
    xr_xir_value_drop(&retained);
    const char *contents=NULL;
    size_t length=0;
    CHECK(xr_xir_string_view(&text,&contents,&length) && length==5 && !memcmp(contents,"field",length));
    xr_xir_value_drop(&text);
    CHECK(xr_xir_domain_stats(domain).live_bytes==baseline);
    xr_xir_domain_drop(domain);
    xr_compile_resources_release(context.resources);
    zero();
}

static void record_reader_facts(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    CHECK(module && module->stage == XR_XIR_CHECKED);
    static const char scanner_name[] = "jsonParseRecordTokens";
    uint32_t count;
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(artifact);
    const XrXirJsonRecordReader *reader = xir_json_record_readers(construction, &count);
    CHECK(count == 1 && reader->function < module->function_count);
    const XrXirJsonCodecSite *selector = xir_json_codec_site(construction);
    CHECK(selector && xir_json_record_reader_owns_result(module, reader));
    uint32_t selected, arguments;
    CHECK(xir_json_codec_dispatch(module, module->types, construction, selector->caller, selector->instruction,
        reader->result, &selected, &arguments) == XR_XIR_OK && selected == reader->function && arguments == 2);
    XrXirJsonRecordReader foreign = *reader;
    foreign.module = module->declarations->functions[selector->caller].module;
    CHECK(foreign.module != reader->module && !xir_json_record_reader_owns_result(module, &foreign));
    CHECK(xir_json_codec_dispatch(module, module->types, construction, reader->function, selector->instruction,
        reader->result, &selected, &arguments) == XR_XIR_BAD_STRUCTURE);
    const XrXirFunction *body = &module->functions[reader->function];
    const XrXirFunctionIdentity *identity = &module->declarations->functions[reader->function];
    uint32_t entry = module->declarations->entry_function;
    CHECK(identity->module == reader->module && reader->module == module->declarations->functions[entry].module &&
        !identity->exported && !identity->nominal_owner && !identity->native_callable && !identity->capture_owner);
    CHECK(!module->generics[reader->function].parameter_count && body->parameter_count == 2 &&
        body->parameters[0] == XR_XIR_STRING && xr_xir_type_is_enum(module->types, body->parameters[1]) &&
        xr_xir_type_is_enum(module->types, body->error_type) && xr_xir_type_is_struct(module->types, body->result) &&
        body->result == reader->result);
    uint32_t scans = 0, records = 0;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_INVOKE) {
            const XrXirFunction *target = &module->functions[op->immediate];
            if (target->name_length != sizeof(scanner_name) - 1 ||
                memcmp(target->name, scanner_name, sizeof(scanner_name) - 1)) continue;
            CHECK(target->parameter_count == 4 && target->parameters[3] == body->parameters[1] &&
                target->error_type == body->error_type && op->args[1] == 4 &&
                body->operands[op->args[0]] == 0 && body->operands[op->args[0] + 3] == 1);
            ++scans;
        } else if (op->op == XR_XIR_STRUCT_NEW && op->type == body->result) ++records;
    }
    CHECK(scans == 1 && records == 1);
}

static void concrete_record_reader(void) {
    const char text[] = "struct Report {code:i64}\n"
        "fn read(text:string) throws(JSON.ParseError) -> Report{return JSON.parse<Report>(text)}\n"
        "fn again(text:string) throws(JSON.ParseError) -> Report{"
        "return JSON.parse<Report>(text,JSON.UnknownFields.Ignore)}\n"
        "print((try! read(\"{\\\"code\\\":1}\")).code)\n"
        "print((try! again(\"{\\\"code\\\":2}\")).code)\n";
    XrXirSourceResult source = {0};
    CHECK(check_text(text, sizeof(text) - 1, NULL, &source) == XR_XIR_OK);
    record_reader_facts(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);

    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *received = NULL;
    CHECK(xr_xir_compile_checked_read(&context, packet.bytes, packet.length, &received, NULL) == XR_XIR_OK);
    record_reader_facts(received);
    xr_xir_compile_artifact_free(received);
    xr_xir_compile_checked_packet_free(&packet);
    xr_compile_resources_release(context.resources);
    zero();
}

static uint32_t constructor_for(const XrXirModule *module, const char *name) {
    const XrXirNominalTable *nominals = module->types->nominals;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunctionIdentity *identity = &module->declarations->functions[f];
        if (identity->method_kind != XR_XIR_CONSTRUCTOR || !identity->nominal_owner) continue;
        XrXirLiteral nominal = nominals->declarations[identity->nominal_owner - 1].name;
        if (nominal.length == strlen(name) && !memcmp(nominal.bytes, name, nominal.length)) return f;
    }
    CHECK(false);
    return 0;
}

static void class_constructor_facts(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(artifact);
    uint32_t entry = module->declarations->entry_function;
    XrXirProofContext proof = {module, {XR_XIR_CONTEXT_FUNCTION, entry, 0}};
    uint32_t parcel = constructor_for(module, "Parcel"), peer = constructor_for(module, "Peer");
    XrXirType type = module->functions[parcel].result;
    CHECK(xir_json_class_constructor_prove(context, &proof, construction, type, parcel, NULL) == XR_XIR_OK);
    CHECK(xir_json_class_constructor_prove(context, &proof, construction, type, peer, NULL) == XR_XIR_BAD_TYPE);
    const XrXirJsonCodecSite *parser = xir_json_codec_site(construction);
    CHECK(parser && module->declarations->functions[parser->caller].module !=
        module->declarations->functions[parcel].module);
    const XrXirProofContext foreign = {module, {XR_XIR_CONTEXT_FUNCTION, parser->caller, 0}};
    CHECK(xir_json_class_constructor_prove(context, &foreign, construction, type, parcel, NULL) == XR_XIR_BAD_TYPE);
    uint32_t readers, selected, arguments;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &readers);
    CHECK(readers == 1 && rows[0].result == type && xir_json_record_reader_owns_result(module, &rows[0]));
    CHECK(xir_json_codec_dispatch(module, module->types, construction, parser->caller, parser->instruction,
        type, &selected, &arguments) == XR_XIR_OK && selected == rows[0].function && arguments == 2);
    CHECK(xr_xir_compile_type_markers_prove(context, &proof, type, XR_XIR_CONSTRAINT_JSON_DECODABLE) ==
        XR_XIR_UNSUPPORTED);
    CHECK(xir_json_class_reader_prove(context, module, construction, module->functions[peer].result,
        parser->caller, NULL) == XR_XIR_UNSUPPORTED);
    const XrXirFunction *reader = &module->functions[selected];
    uint32_t calls = 0;
    for (uint32_t i = 0; i < reader->instruction_count; ++i) {
        const XrXirInstruction *op = &reader->instructions[i];
        if (op->op == XR_XIR_CALL && op->immediate == parcel) {
            uint32_t next = xr_xir_next_operation(reader, i + 1);
            CHECK(next < reader->instruction_count && reader->instructions[next].op == XR_XIR_RETURN);
            ++calls;
        }
    }
    CHECK(calls == 1);

    const char *denied[] = {"MissingDerive", "WrongName", "HiddenConstructor", "HiddenField", "WithDefault", "WithFieldDefault"};
    for (size_t i = 0; i < sizeof(denied) / sizeof(*denied); ++i) {
        uint32_t constructor = constructor_for(module, denied[i]);
        CHECK(xir_json_class_constructor_prove(context, &proof, construction,
            module->functions[constructor].result, constructor, NULL) == XR_XIR_BAD_TYPE);
    }
}

static void checked_class_constructor(void) {
    const char text[] =
        "@derive(JSON) class Parcel { title:string; id:i64\n"
        " init(id:i64,title:string) { this.title=title; this.id=id } }\n"
        "@derive(JSON) class Peer { title:string; id:i64\n"
        " init(id:i64,title:string) { this.title=title; this.id=id } }\n"
        "class MissingDerive { value:i64; init(value:i64) {this.value=value} }\n"
        "@derive(JSON) class WrongName { value:i64; init(other:i64) {this.value=other} }\n"
        "@derive(JSON) class HiddenConstructor { value:i64; private init(value:i64) {this.value=value} }\n"
        "@derive(JSON) class HiddenField { private value:i64; init(value:i64) {this.value=value} }\n"
        "@derive(JSON) class WithDefault { value:i64; init(value:i64=1) {this.value=value} }\n"
        "@derive(JSON) class WithFieldDefault { value:i64=0; init(value:i64) {this.value=value} }\n"
        "fn read<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T{ return JSON.parse<T>(text) }\n"
        "fn middle<T:JSON.Decodable>(text:string, unknown:JSON.UnknownFields)"
        " throws(JSON.ParseError)->T{ return JSON.parse<T>(text,unknown) }\n"
        "fn readPolicy<T:JSON.Decodable>(text:string, unknown:JSON.UnknownFields=JSON.UnknownFields.Reject)"
        " throws(JSON.ParseError)->T{ return middle<T>(text,unknown) }\n"
        "const record = try! read<Parcel>(\"{\\\"title\\\":\\\"passed\\\",\\\"id\\\":2}\")\n"
        "print(record.title)\n"
        "print((try! readPolicy<Parcel>(\"{\\\"title\\\":\\\"also passed\\\",\\\"id\\\":9}\")).title)\n";
    XrXirSourceResult source = {0};
    CHECK(check_text(text, sizeof(text) - 1, NULL, &source) == XR_XIR_OK);
    class_constructor_facts(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);

    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *received = NULL;
    CHECK(xr_xir_compile_checked_read(&context, packet.bytes, packet.length, &received, NULL) == XR_XIR_OK);
    class_constructor_facts(received);
    XrXirArtifact *closed = NULL;
    CHECK(xr_xir_compile_specialize(received, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_artifact_free(received);
    xr_xir_compile_checked_packet_free(&packet);
    xr_compile_resources_release(context.resources);
    zero();
}

static void json_reader_allocation_failures(const XrXirCompileContext *context, const XrXirModule *module,
    const XrXirConstruction *construction, size_t minimum) {
    source_fixture_compile_attempts = 0;
    CHECK(xir_json_record_readers_verify(context, module, construction, NULL) == XR_XIR_OK);
    size_t attempts = source_fixture_compile_attempts;
    size_t live = source_fixture_compile_live, bytes = source_fixture_compile_bytes;
    CHECK(attempts >= minimum);
    for (size_t p = 0; p < attempts; ++p) {
        source_fixture_compile_attempts = 0;
        source_fixture_compile_fail_at = p;
        source_fixture_compile_injected = false;
        CHECK(xir_json_record_readers_verify(context, module, construction, NULL) == XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && source_fixture_compile_live == live &&
            source_fixture_compile_bytes == bytes);
    }
    source_fixture_compile_fail_at = SIZE_MAX;
}

static void nested_constructor_inputs(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(artifact);
    uint32_t count;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    uint32_t item = constructor_for(module, "Item"), batch = constructor_for(module, "Batch");
    CHECK(count == 1 && rows[0].result == module->functions[batch].result);
    const XrXirFunction *reader = &module->functions[rows[0].function];
    uint32_t children[2], found = 0;
    for (uint32_t i = 0; i < reader->instruction_count; ++i) {
        const XrXirInstruction *op = &reader->instructions[i];
        if (op->op == XR_XIR_CALL && op->immediate == item) {
            CHECK(found < 2);
            children[found++] = reader->parameter_count + i;
        }
    }
    CHECK(found == 2 && reader->instruction_count >= 2);
    const XrXirInstruction *leave = &reader->instructions[reader->instruction_count - 1];
    CHECK(leave->op == XR_XIR_RETURN && leave->args[0] >= reader->parameter_count);
    const XrXirInstruction *root = &reader->instructions[leave->args[0] - reader->parameter_count];
    CHECK(root->op == XR_XIR_CALL && root->immediate == batch && root->args[1] == 2 &&
        root->args[0] + 1 < reader->operand_count);
    uint32_t operand = root->args[0];
    CHECK(reader->operands[operand] == children[1] && reader->operands[operand + 1] == children[0]);

    XrXirStatus status = XR_XIR_OK;
    XrXirFunction *functions = xir_compile_copy(context, module->functions,
        module->function_count * sizeof(*functions), &status);
    uint32_t *operands = xir_compile_copy(context, reader->operands,
        reader->operand_count * sizeof(*operands), &status);
    CHECK(status == XR_XIR_OK && functions && operands);
    functions[rows[0].function].operands = operands;
    XrXirModule copied = *module;
    copied.functions = functions;
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_OK);
    operands[operand] = children[0];
    operands[operand + 1] = children[1];
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    operands[operand + 1] = children[0];
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    operands[operand] = children[1];
    json_reader_allocation_failures(context, &copied, construction, 3);
    xr_compile_resources_free(operands);
    xr_compile_resources_free(functions);
}

static void checked_constructor_roundtrip(const char *text, size_t length,
    void (*observe)(const XrXirArtifact *)) {
    XrXirSourceResult source = {0};
    CHECK(check_text(text, length, NULL, &source) == XR_XIR_OK);
    observe(source.checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);

    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrXirCompileContext context = {.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *received = NULL;
    CHECK(xr_xir_compile_checked_read(&context, packet.bytes, packet.length, &received, NULL) == XR_XIR_OK);
    observe(received);
    xr_xir_compile_artifact_free(received);
    xr_xir_compile_checked_packet_free(&packet);
    xr_compile_resources_release(context.resources);
    zero();
}

static void initializer_record_reader(void) {
    const char text[] =
        "struct Report {code:i64}\n"
        "struct Other {code:i64}\n"
        "fn read<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T{ return JSON.parse<T>(text) }\n"
        "fn passthrough<T:JSON.Decodable>(value:T)->T{ return value }\n"
        "const parsed=try! read<Report>(\"{\\\"code\\\":3}\")\n"
        "const untouched=passthrough(Other{code:4})\n"
        "print(parsed.code)\n"
        "print(untouched.code)\n";
    checked_constructor_roundtrip(text, sizeof(text) - 1, record_reader_facts);
}

static void checked_nested_constructor(void) {
    const char text[] =
        "@derive(JSON) class Item { id:i64; init(id:i64) {this.id=id} }\n"
        "@derive(JSON) class Batch { first:Item; second:Item\n"
        " init(second:Item,first:Item) {this.first=first; this.second=second} }\n"
        "fn read<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T{ return JSON.parse<T>(text) }\n"
        "const batch=try! read<Batch>(\"{\\\"first\\\":{\\\"id\\\":1},\\\"second\\\":{\\\"id\\\":2}}\")\n"
        "print(batch.first.id)\n";
    checked_constructor_roundtrip(text, sizeof(text) - 1, nested_constructor_inputs);
}

static void nullable_constructor_edges(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(artifact);
    uint32_t count;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    CHECK(count == 1 && rows[0].result == module->functions[constructor_for(module, "Batch")].result);
    const XrXirFunction *reader = &module->functions[rows[0].function];
    uint32_t merge = UINT32_MAX, earlier_jump = UINT32_MAX;
    for (uint32_t b = 0; b < reader->block_count; ++b) {
        const XrXirInstruction *first = &reader->instructions[reader->blocks[b].first];
        if (first->op == XR_XIR_PHI &&
            xr_xir_type_is_class(module->types, xr_xir_nullable_element(module->types, first->type))) merge = b;
    }
    CHECK(merge != UINT32_MAX && merge >= 2);
    uint32_t absent = merge - 2, present = merge - 1;
    uint32_t guard = reader->blocks[absent].first + reader->blocks[absent].count - 1;
    CHECK(reader->instructions[guard].op == XR_XIR_BRANCH);
    for (uint32_t i = 0; i < reader->blocks[absent].first; ++i)
        if (reader->instructions[i].op == XR_XIR_JUMP && reader->instructions[i].targets[0] == absent)
            earlier_jump = i;
    CHECK(earlier_jump != UINT32_MAX && reader->blocks[0].count);
    const XrXirInstruction *scan = &reader->instructions[reader->blocks[0].count - 1];
    CHECK(scan->op == XR_XIR_INVOKE && scan->targets[1] < reader->block_count);
    uint32_t error = xr_xir_next_operation(reader, reader->blocks[scan->targets[1]].first + 1);
    CHECK(reader->instructions[error].op == XR_XIR_THROW);
    uint32_t phi = reader->blocks[merge].first, edge = reader->instructions[phi].args[0];

    XrXirStatus status = XR_XIR_OK;
    XrXirFunction *functions = xir_compile_copy(context, module->functions,
        module->function_count * sizeof(*functions), &status);
    XrXirInstruction *ops = xir_compile_copy(context, reader->instructions,
        reader->instruction_count * sizeof(*ops), &status);
    uint32_t *operands = xir_compile_copy(context, reader->operands,
        reader->operand_count * sizeof(*operands), &status);
    CHECK(status == XR_XIR_OK && functions && ops && operands);
    functions[rows[0].function].instructions = ops;
    functions[rows[0].function].operands = operands;
    XrXirModule copied = *module;
    copied.functions = functions;
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_OK);
    ops[guard].targets[0] = present;
    ops[guard].targets[1] = merge;
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    ops[guard] = reader->instructions[guard];
    operands[edge + 1] = operands[edge + 3];
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    operands[edge + 1] = reader->operands[edge + 1];
    ops[earlier_jump].targets[0] = present;
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    ops[earlier_jump] = reader->instructions[earlier_jump];
    ops[error] = (XrXirInstruction){.op=XR_XIR_JUMP,.type=XR_XIR_UNIT,.targets={absent,0}};
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    ops[error] = reader->instructions[error];
    json_reader_allocation_failures(context, &copied, construction, 5);
    xr_compile_resources_free(operands);
    xr_compile_resources_free(ops);
    xr_compile_resources_free(functions);
}

static void checked_nullable_constructor(void) {
    const char text[] =
        "@derive(JSON) class Item { id:i64; init(id:i64) {this.id=id} }\n"
        "@derive(JSON) class Batch { item:Item?; init(item:Item?) {this.item=item} }\n"
        "fn read<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T{ return JSON.parse<T>(text) }\n"
        "const batch=try! read<Batch>(\"{\\\"item\\\":{\\\"id\\\":1}}\")\n"
        "print(batch.item != null)\n";
    checked_constructor_roundtrip(text, sizeof(text) - 1, nullable_constructor_edges);
}

static void composed_constructor_lift(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(artifact);
    uint32_t count;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    CHECK(count == 1 && rows[0].result == module->functions[constructor_for(module, "Envelope")].result);
    const XrXirFunction *reader = &module->functions[rows[0].function];
    const XrXirInstruction *lift = NULL;
    for (uint32_t i = 0; i < reader->instruction_count; ++i) {
        const XrXirInstruction *op = &reader->instructions[i];
        if (op->op == XR_XIR_PHI && op->type == XR_XIR_BOOL) {
            CHECK(!lift);
            lift = op;
        }
    }
    CHECK(lift && lift->args[1] == 4 && lift->args[0] + 3 < reader->operand_count);
    uint32_t edge = lift->args[0], skipped = reader->operands[edge + 2];
    uint32_t absent = reader->operands[edge + 3] - reader->parameter_count;
    CHECK(absent < reader->instruction_count && reader->instructions[absent].op == XR_XIR_CONST_BOOL &&
        reader->instructions[absent].immediate == 1);
    const XrXirInstruction *parent = NULL;
    for (uint32_t i = 0; i < reader->instruction_count; ++i) {
        const XrXirInstruction *op = &reader->instructions[i];
        if (op->op == XR_XIR_BRANCH && op->targets[0] == skipped) parent = op;
    }
    CHECK(parent && parent->args[0] != reader->operands[edge + 1]);

    XrXirStatus status = XR_XIR_OK;
    XrXirFunction *functions = xir_compile_copy(context, module->functions,
        module->function_count * sizeof(*functions), &status);
    XrXirInstruction *ops = xir_compile_copy(context, reader->instructions,
        reader->instruction_count * sizeof(*ops), &status);
    uint32_t *operands = xir_compile_copy(context, reader->operands,
        reader->operand_count * sizeof(*operands), &status);
    CHECK(status == XR_XIR_OK && functions && ops && operands);
    functions[rows[0].function].instructions = ops;
    functions[rows[0].function].operands = operands;
    XrXirModule copied = *module;
    copied.functions = functions;

    ops[absent].immediate = 0;
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    ops[absent] = reader->instructions[absent];
    operands[edge + 1] = parent->args[0];
    CHECK(xir_json_record_readers_verify(context, &copied, construction, NULL) == XR_XIR_BAD_TYPE);
    operands[edge + 1] = reader->operands[edge + 1];
    json_reader_allocation_failures(context, &copied, construction, 5);
    xr_compile_resources_free(operands);
    xr_compile_resources_free(ops);
    xr_compile_resources_free(functions);
}

static void checked_composed_constructor(void) {
    const char text[] =
        "@derive(JSON) class Item { id:i64; init(id:i64) {this.id=id} }\n"
        "@derive(JSON) class Branch { item:Item?; init(item:Item?) {this.item=item} }\n"
        "@derive(JSON) class Envelope { branch:Branch?; init(branch:Branch?) {this.branch=branch} }\n"
        "fn read<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T{ return JSON.parse<T>(text) }\n"
        "const value=try! read<Envelope>(\"{\\\"branch\\\":{\\\"item\\\":{\\\"id\\\":1}}}\")\n"
        "print(value.branch != null)\n";
    checked_constructor_roundtrip(text, sizeof(text) - 1, composed_constructor_lift);
}

static void forwarded_result_binding_facts(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(artifact);
    const XrXirConstruction *construction = xr_xir_compile_artifact_construction(artifact);
    uint32_t count;
    const XrXirJsonRecordReader *rows = xir_json_record_readers(construction, &count);
    const XrXirJsonCodecSite *codec = xir_json_codec_site(construction);
    CHECK(count == 1 && codec && rows[0].result == module->functions[constructor_for(module, "Parcel")].result);
    uint32_t via = UINT32_MAX, caller = UINT32_MAX;
    const XrXirInstruction *invoke = NULL, *policy = NULL, *lexical = NULL;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        if (function->name_length == 3 && !memcmp(function->name, "via", 3)) via = f;
    }
    CHECK(via != UINT32_MAX && xir_json_class_forwarder_result_parameter(module, via) == 1);
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *function = &module->functions[f];
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *op = &function->instructions[i];
            if (f == via && op->op == XR_XIR_INVOKE && op->immediate == codec->caller) lexical = op;
            if (op->op == XR_XIR_INVOKE && op->immediate == via) { invoke = op; caller = f; }
            if ((op->op == XR_XIR_CALL_DEFAULT || op->op == XR_XIR_INVOKE_DEFAULT) &&
                xr_xir_default_identity(op)[0] == via) policy = op;
        }
    }
    CHECK(invoke && caller < module->function_count);
    CHECK(policy);
    CHECK(lexical);
    XrXirType result;
    CHECK(xir_json_forwarder_argument(module, caller, invoke, 1, &result) && result == rows[0].result);
    CHECK(xir_compile_generic_call_with_reader(context, module, construction, caller, invoke, NULL) == XR_XIR_OK);
    CHECK(xir_compile_default_call_verify(context, module, construction, caller, policy, NULL) == XR_XIR_OK);

    XrXirStatus status = XR_XIR_OK;
    XrXirGeneric *generics = xir_compile_copy(context, module->generics,
        module->function_count * sizeof(*generics), &status);
    XrXirType *arguments = xir_compile_copy(context, module->generics[caller].arguments,
        module->generics[caller].argument_count * sizeof(*arguments), &status);
    XrXirType *forwarded = xir_compile_copy(context, module->generics[via].arguments,
        module->generics[via].argument_count * sizeof(*forwarded), &status);
    CHECK(status == XR_XIR_OK && generics && arguments && forwarded);
    XrXirModule copied = *module;
    copied.generics = generics;
    generics[caller].arguments = arguments;
    generics[via].arguments = forwarded;
    CHECK(invoke->type_arguments[0] < generics[caller].argument_count &&
        policy->type_arguments[0] < generics[caller].argument_count &&
        lexical->type_arguments[0] < generics[via].argument_count);
    CHECK(arguments[invoke->type_arguments[0]] == XR_XIR_I64 && arguments[policy->type_arguments[0]] == XR_XIR_I64);
    arguments[invoke->type_arguments[0]] = result;
    CHECK(xir_compile_generic_call_with_reader(context, &copied, construction, caller, invoke, NULL) == XR_XIR_UNSUPPORTED);
    arguments[invoke->type_arguments[0]] = XR_XIR_I64;
    arguments[policy->type_arguments[0]] = result;
    CHECK(xir_compile_default_call_verify(context, &copied, construction, caller, policy, NULL) == XR_XIR_UNSUPPORTED);
    arguments[policy->type_arguments[0]] = XR_XIR_I64;

    CHECK(forwarded[lexical->type_arguments[0]] == XR_XIR_TYPE_PARAMETER_BASE + 1);
    forwarded[lexical->type_arguments[0]] = XR_XIR_TYPE_PARAMETER_BASE;
    CHECK(xir_json_class_forwarder_prove(context, &copied, codec, via, NULL) == XR_XIR_UNSUPPORTED);
    xr_compile_resources_free(forwarded);
    xr_compile_resources_free(arguments);
    xr_compile_resources_free(generics);
    XrXirArtifact *instance = NULL;
    CHECK(xr_xir_compile_specialize(artifact, &instance, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(instance);
}

static void checked_forwarded_result_binding(void) {
    const char text[] =
        "@derive(JSON) class Parcel { id:i64; init(id:i64) {this.id=id} }\n"
        "fn policy() -> JSON.UnknownFields { print(\"default\"); return JSON.UnknownFields.Reject }\n"
        "fn via<W:JSON.Decodable,T:JSON.Decodable>(text:string,unknown:JSON.UnknownFields=policy())"
        " throws(JSON.ParseError)->T{ return JSON.parse<T>(text,unknown) }\n"
        "fn run() { const value=try! via<i64,Parcel>(\"{\\\"id\\\":1}\"); print(value.id) }\n"
        "run()\n";
    checked_constructor_roundtrip(text, sizeof(text) - 1, forwarded_result_binding_facts);
}

static void nongoverned_class_forwarder(void) {
    const char text[] =
        "@derive(JSON) class Report {code:i64; init(code:i64) {this.code=code} }\n"
        "fn actual<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T { return JSON.parse<T>(text) }\n"
        "fn read<T:JSON.Decodable>(text:string, unknown:JSON.UnknownFields=JSON.UnknownFields.Reject) throws(JSON.ParseError)->T {\n"
        "return loop<T>(text,unknown)\n}\n"
        "fn loop<T:JSON.Decodable>(text:string, unknown:JSON.UnknownFields) throws(JSON.ParseError)->T {\n"
        "return read<T>(text,unknown)\n}\n"
        "print((try! actual<Report>(\"{\\\"code\\\":1}\")).code)\n"
        "print((try! read<Report>(\"{\\\"code\\\":2}\")).code)\n";
    XrXirSourceResult source = {0};
    CHECK(check_text(text, sizeof(text) - 1, NULL, &source) == XR_XIR_UNSUPPORTED);
    CHECK(!source.checked);
    xr_xir_compile_source_result_free(&source);
    zero();
}

static void nongoverned_record_selector(void) {
    const char text[] = "struct Report {code:i64}\n"
        "fn read<T:JSON.Decodable>(text:string) throws(JSON.ParseError)->T {\n"
        "return __jsonReadScalar<T>(text,JSON.UnknownFields.Reject)\n"
        "}\n"
        "print((try! read<Report>(\"{\\\"code\\\":1}\")).code)\n";
    XrXirSourceResult source = {0};
    CHECK(check_text(text, sizeof(text) - 1, NULL, &source) == XR_XIR_BAD_TYPE);
    CHECK(!source.checked);
    xr_xir_compile_source_result_free(&source);
    zero();
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--enum-encode-failures")) {
        const char enum_writer[] = "enum WireKind { Text, Binary, Other }\n"
            "fn write(value: WireKind) -> JSON.Value { return JSON.value(value) }\n";
        failures_for(enum_writer, sizeof(enum_writer)-1, false);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--enum-decode-failures")) {
        const char enum_reader[] = "enum WireKind { Text, Binary, Other }\n"
            "fn read(value: JSON.Value) -> WireKind? { return JSON.decode<WireKind>(value) }\n";
        failures_for(enum_reader, sizeof(enum_reader)-1, false);
        const char array_reader[] = "enum WireKind { Text, Binary }\n"
            "fn read(value: JSON.Value) -> Array<WireKind>? { return JSON.decode<Array<WireKind>>(value) }\n";
        failures_for(array_reader, sizeof(array_reader)-1, false);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--nullable-class-array-failures")) {
        const char reader[] = "@derive(JSON) class Parcel { id:i64; init(id:i64) {this.id=id} }\n"
            "fn read(value: JSON.Value) -> Array<Parcel>? { return JSON.decode<Array<Parcel>?>(value)! }\n";
        failures_for(reader, sizeof(reader)-1, false);
        return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--projection-failures")) {
        const char projection[]="fn read(value:JSON.Value)->string {return (value as string?)!}\n"
            "const result=comptime read(\"a\\0b\")\n";
        failures_for(projection,sizeof(projection)-1,false);
        return 0;
    }
    CHECK(argc==1);
    puts("JSON owner phase: canonical logical domain");fflush(stdout);canonical();
    concrete_record_reader();
    initializer_record_reader();
    checked_class_constructor();
    checked_nested_constructor();
    checked_nullable_constructor();
    checked_composed_constructor();
    checked_forwarded_result_binding();
    nongoverned_class_forwarder();
    nongoverned_record_selector();
    puts("JSON owner phase: active value tags and retirement");fflush(stdout);owned_tags();
    puts("JSON owner phase: Source producer retirement / cold packet / packet FI and cancellation");fflush(stdout);owned_receiving();
    puts("JSON owner phase: every Source allocation and cancellation");fflush(stdout);
    failures_for(json_domain_source, sizeof(json_domain_source)-1, true);
    const char staged_rows[] = "struct Item { id:i64 }\n"
        "struct Bag { items:Array<Item>? }\n"
        "fn decode(value: JSON.Value) -> Bag? { return JSON.decode<Bag>(value) }\n";
    failures_for(staged_rows, sizeof(staged_rows)-1, false);
    const char bounded[] = "struct Reading<T>{value:T}\n"
        "fn admit<T>() -> i64 where T: JSON.Decodable {return 1}\n"
        "var n=admit<Reading<Array<i64>>>()\n";
    XrXirSourceResult bounded_result = {0};
    CHECK(check_text(bounded, sizeof(bounded)-1, NULL, &bounded_result) == XR_XIR_OK);
    xr_xir_compile_source_result_free(&bounded_result);
    zero();
    puts("JSON owner phase: independent cold Catalog and consumer import");fflush(stdout);cold_catalog();
    puts("Folded JSON common values, Source, HIR, and Checked PASS");return 0;
}
