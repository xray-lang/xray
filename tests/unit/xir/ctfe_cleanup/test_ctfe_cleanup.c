/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_ctfe_cleanup.c - Real cleanup frames on independently received Checked data
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1); } } while (0)
#include "base/xmalloc.h"
static size_t attempts,live;
static size_t fail_at;
static bool injected,deny_allocations;
static void *observed_malloc(size_t size) {
    ++attempts;
    if (deny_allocations || attempts==fail_at) {injected=true;return NULL;}
    void *pointer=xr_malloc(size);if(pointer)++live;return pointer;
}
static void observed_free(void *pointer) {if(pointer){CHECK(live);--live;}xr_free(pointer);}
#undef xr_malloc
#undef xr_free
#define xr_malloc(size) observed_malloc(size)
#define xr_free(pointer) observed_free(pointer)
#include "base/xcompile_resources.c"
#undef xr_malloc
#undef xr_free
#include "base/xsha256.h"
#include "xir/xxir_source.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_ctfe.h"
#include "xir/xxir_error.h"
#include "xir/xxir_enum.h"
#include "xir/xxir_compile_memory.h"
#include "toolchain/xcompiler_session.h"

/* Observe unchanged evaluator call sites, never a production hook. Canonical
 * Source, CLI and installed consumers are verified against their own archives. */
static XrCompileResourceStatus probe_calloc(XrCompileResources *,size_t,size_t,void **,const char *);
static void probe_free(void *,const char *);
static XrXirValueStatus probe_erase(const XrXirValue *,XrXirValueAdmission *,XrXirValue *,const char *);
#define xr_compile_resources_calloc(r,n,s,o) probe_calloc(r,n,s,o,__func__)
#define xr_compile_resources_free(p) probe_free(p,__func__)
#define xr_xir_error_erase(v,a,o) probe_erase(v,a,o,__func__)
#include "xir/xxir_ctfe.c"
#undef xr_compile_resources_calloc
#undef xr_compile_resources_free
#undef xr_xir_error_erase

typedef struct ProbeFrame {void *memory;size_t size,ordinal;} ProbeFrame;
static ProbeFrame frames[32];
static size_t frame_count,frame_ordinal,cleanup_ordinal,cleanup_bytes;
static size_t erased_requests,erase_allocations;
static uint32_t cleanup_function;
static bool calibrating;
static XrCompileResourceStatus probe_calloc(XrCompileResources *resources,size_t count,size_t size,void **output,const char *caller) {
    bool frame=calibrating && !strcmp(caller,"ctfe_call_frame_new");
    if(frame)++frame_ordinal;
    XrCompileResourceStatus status=xr_compile_resources_calloc(resources,count,size,output);
    if(frame && status==XR_COMPILE_RESOURCE_OK) {
        CHECK(frame_count<sizeof(frames)/sizeof(frames[0]));frames[frame_count++]=(ProbeFrame){*output,size,frame_ordinal};
    }
    return status;
}
static void probe_free(void *memory,const char *caller) {
    if(memory && calibrating && !strcmp(caller,"ctfe_call_frame_free")) {
        const CtfeCallFrame *frame=memory;
        if(frame->cleanup && frame->function==cleanup_function) {
            CHECK(frame->parent && frame->execution->artifact->module.declarations->functions[frame->function].cleanup_owner==frame->parent->function+1);
            CHECK(!cleanup_ordinal);
            for(size_t i=0;i<frame_count;++i)if(frames[i].memory==memory) {cleanup_ordinal=frames[i].ordinal;cleanup_bytes=frames[i].size;}
            CHECK(cleanup_ordinal && cleanup_bytes==frame->bytes);
        }
    }
    xr_compile_resources_free(memory);
}
static bool old_error(const XrXirValue *value) {
    XrXirEnumBorrow concrete={0};
    if(xr_xir_enum_borrow(value,&concrete)!=XR_XIR_VALUE_OK || concrete.field_count!=2) return false;
    const char *bytes=NULL;size_t length=0;const char expected[]="old \303\251\000\347\225\214";
    return concrete.fields[1].type==XR_XIR_I64 && concrete.fields[1].payload==23 &&
        xr_xir_string_view(&concrete.fields[0],&bytes,&length) && length==sizeof(expected)-1 && !memcmp(bytes,expected,length);
}
static XrXirValueStatus probe_erase(const XrXirValue *value,XrXirValueAdmission *admission,XrXirValue *output,const char *caller) {
    bool watched=calibrating && !strcmp(caller,"ctfe_invoke_deliver") && old_error(value);
    size_t before=attempts;XrXirValueStatus status=xr_xir_error_erase(value,admission,output);
    if(watched) {++erased_requests;erase_allocations+=attempts-before;}
    return status;
}
static XrXirCompileContext context_new(void) {
    const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);return context;
}
static uint64_t held(const XrXirCompileContext *context) {
    XrCompileResourceStats stats={0};CHECK(xr_compile_resources_stats(context->resources,&stats)==XR_COMPILE_RESOURCE_OK);
    return stats.held_bytes;
}
static XrXirArtifact *receive(const XrXirCompileContext *receiver,const char *path,uint8_t identity[32]) {
    FILE *file=fopen(path,"rb");CHECK(file);
    char text[16384];size_t length=fread(text,1,sizeof(text),file);
    CHECK(length && length<sizeof(text) && feof(file) && !ferror(file) && fclose(file)==0);
    XrXirCompileContext producer=context_new();uint64_t empty=held(&producer);
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(producer.resources,&session)==XR_COMPILE_RESOURCE_OK);
    const XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,"ctfe-cleanup",NULL};
    XrXirSourceRequest request={session,NULL,&authority,&producer,XR_CTFE_CLEANUP_STDLIB,NULL,XR_XIR_PROGRAM,NULL, XR_XIR_HOST_TARGET};
    XrXirSourceText input={NULL,text,length};XrXirSourceResult result={0};XrXirSourceDiagnostic diagnostic={0};
    XrXirStatus status=xr_xir_compile_source_check_text(&request,&input,&result,&diagnostic,NULL);
    if(status!=XR_XIR_OK)fprintf(stderr,"Source %u %d:%d %s\n",(unsigned)status,diagnostic.line,diagnostic.column,diagnostic.message);
    CHECK(status==XR_XIR_OK);memset(text,'!',sizeof(text));xr_compile_session_free(session);
    XrXirCheckedPacket packet={0};CHECK(xr_xir_compile_checked_write(result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);xr_compile_resources_release(producer.resources);producer.resources=NULL;
    XrXirArtifact *received=NULL,*closed=NULL,*lowered=NULL;
    CHECK(xr_xir_compile_checked_read(receiver,packet.bytes,packet.length,&received,NULL)==XR_XIR_OK);
    memset(packet.bytes,'!',packet.length);xr_xir_compile_checked_packet_free(&packet);
    CHECK(empty>0 && xr_xir_compile_specialize(received,&closed,NULL, NULL)==XR_XIR_OK);xr_xir_compile_artifact_free(received);
    CHECK(xr_xir_compile_checked_write(closed,&packet,NULL)==XR_XIR_OK);
    xr_sha256(packet.bytes,packet.length,identity);xr_xir_compile_checked_packet_free(&packet);
    const XrXirTarget target=XR_XIR_HOST_TARGET;
    CHECK(xr_xir_compile_lower(closed,&target,NULL,&lowered,NULL)==XR_XIR_OK);xr_xir_compile_artifact_free(closed);
    CHECK(xr_xir_compile_artifact_verify(lowered,NULL)==XR_XIR_OK);return lowered;
}
static XrXirCtfeCallRequest selected(const XrXirArtifact *artifact,const uint8_t identity[32],const char *name) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);uint32_t found=UINT32_MAX;
    for(uint32_t i=0;i<module->function_count;++i)if(module->functions[i].name_length==strlen(name) &&
        !memcmp(module->functions[i].name,name,strlen(name))) {CHECK(found==UINT32_MAX);found=i;}
    CHECK(found!=UINT32_MAX);
    XrXirCtfeCallRequest request={.evaluation={.artifact=artifact,.function=found,
        .target=XR_XIR_HOST_TARGET,
        .limits={XR_XIR_CTFE_MAX_STEPS,XR_XIR_CTFE_MAX_FRAME_BYTES,XR_XIR_CTFE_MAX_OUTPUT_BYTES}},
        .call_depth=XR_XIR_CTFE_MAX_CALL_DEPTH};
    memcpy(request.evaluation.checked_identity,identity,32);return request;
}
static void number(const XrXirArtifact *artifact,const uint8_t identity[32],const char *name,int64_t expected) {
    XrXirCtfeCallRequest request=selected(artifact,identity,name);XrXirValue value={0};
    XrXirCtfeStatus status=xr_xir_compile_ctfe_calls(&request,&value);
    if(status!=XR_XIR_CTFE_OK)fprintf(stderr,"CTFE %s status%u\n",name,(unsigned)status);
    CHECK(status==XR_XIR_CTFE_OK && value.type==XR_XIR_I64 && value.payload==expected);xr_xir_value_drop(&value);
}
static void check_output(const XrXirValue *value,XrXirCtfeStatus expected) {
    if (expected!=XR_XIR_CTFE_OK) {
        CHECK(!value->type && !value->reserved && !value->payload);
        return;
    }
    const char expected_text[]="received new \303\251\000\347\225\214";
    const char *bytes=NULL;size_t length=0;
    CHECK(xr_xir_string_view(value,&bytes,&length));
    CHECK(length==sizeof(expected_text)-1 && !memcmp(bytes,expected_text,length));
}
static void failures(const XrXirCompileContext *context,const XrXirArtifact *artifact,const uint8_t identity[32]) {
    static const struct {const char *name;XrXirCtfeStatus expected;} cases[]={
        {"ctfeDouble",XR_XIR_CTFE_DIVIDE_BY_ZERO},{"ctfeDouble446",XR_XIR_CTFE_TRY_ASSERT_FAILURE},
        {"ctfeLexicalOutside",XR_XIR_CTFE_DIVIDE_BY_ZERO},{"ctfeLexicalInside",XR_XIR_CTFE_DIVIDE_BY_ZERO},
        {"ctfeReplace",XR_XIR_CTFE_DIVIDE_BY_ZERO},{"ctfeReplace446",XR_XIR_CTFE_TRY_ASSERT_FAILURE},
        {"returned",XR_XIR_CTFE_DIVIDE_BY_ZERO}
    };
    uint64_t before=held(context);size_t blocks=live;
    for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        XrXirCtfeCallRequest request=selected(artifact,identity,cases[i].name);XrXirValue output={0};
        XrXirCtfeStatus status=xr_xir_compile_ctfe_calls(&request,&output);
        if(status!=cases[i].expected)fprintf(stderr,"CTFE %s: got %u expected %u\n",
            cases[i].name,(unsigned)status,(unsigned)cases[i].expected);
        CHECK(status==cases[i].expected);
        check_output(&output,status);
        CHECK(held(context)==before && live==blocks);
        number(artifact,identity,"ctfeOldGraph",42);CHECK(held(context)==before && live==blocks);
    }
}
/* Refuse every physical allocation in the real request, including the
 * cleanup frame, the two owned error graphs and the final string. Repeat
 * the same request on the same owner after each failure. */
static void allocation_failures(const XrXirCompileContext *context,const XrXirArtifact *artifact,
    const uint8_t identity[32],const char *name,XrXirCtfeStatus expected) {
    XrXirCtfeCallRequest request=selected(artifact,identity,name);XrXirValue output={0};
    uint64_t before=held(context);size_t blocks=live;
    size_t start=attempts;
    CHECK(xr_xir_compile_ctfe_calls(&request,&output)==expected);
    size_t sites=attempts-start;CHECK(sites);
    check_output(&output,expected);xr_xir_value_drop(&output);
    CHECK(held(context)==before && live==blocks);
    for(size_t site=1;site<=sites;++site) {
        injected=false;fail_at=attempts+site;
        XrXirCtfeStatus status=xr_xir_compile_ctfe_calls(&request,&output);fail_at=0;
        if(status!=XR_XIR_CTFE_OUT_OF_MEMORY)fprintf(stderr,"CTFE %s site %zu/%zu: got %u\n",
            name,site,sites,(unsigned)status);
        CHECK(injected && status==XR_XIR_CTFE_OUT_OF_MEMORY);
        check_output(&output,status);
        CHECK(held(context)==before && live==blocks);
        start=attempts;
        CHECK(xr_xir_compile_ctfe_calls(&request,&output)==expected && attempts-start==sites);
        check_output(&output,expected);xr_xir_value_drop(&output);
        CHECK(held(context)==before && live==blocks);
    }
    fprintf(stderr,"CTFE %s: %zu allocation failures, no publication, same-owner retries\n",name,sites);
}
static void observe_cleanup(const XrXirArtifact *artifact,const uint8_t identity[32]) {
    const XrXirModule *module=xr_xir_compile_artifact_module(artifact);
    XrXirCtfeCallRequest parent=selected(artifact,identity,"oldBusiness");const XrXirFunction *body=&module->functions[parent.evaluation.function];
    cleanup_function=UINT32_MAX;
    for(uint32_t i=0;i<body->instruction_count;++i)if(body->instructions[i].op==XR_XIR_CLEANUP_REGISTER) {
        CHECK(cleanup_function==UINT32_MAX);cleanup_function=(uint32_t)body->instructions[i].immediate;
    }
    CHECK(cleanup_function!=UINT32_MAX);calibrating=true;
    XrXirCtfeCallRequest request=selected(artifact,identity,"ctfeBothMessage");XrXirValue output={0};
    CHECK(xr_xir_compile_ctfe_calls(&request,&output)==XR_XIR_CTFE_OK);calibrating=false;
    CHECK(cleanup_ordinal && cleanup_bytes && erased_requests);check_output(&output,XR_XIR_CTFE_OK);
    xr_xir_value_drop(&output);
    fprintf(stderr,"Owned Error delivery through cleanup: %zu erasures, %zu allocation requests\n",erased_requests,erase_allocations);
}
/* An evaluation fault must diagnose the comptime expression, even in a
 * later batch member. No partial snapshot may escape; the next request on
 * this compiler owner must still succeed. */
static void diagnostic_cases(XrXirCompileContext *context) {
    static const struct {const char *name;int line,column;const char *message;} cases[]={
        {"class_panic",3,29,"comptime index out of bounds"},
        {"class_ref_dynamic_panic",5,29,"comptime index out of bounds"},
        {"panic_array",2,29,"comptime division by zero"},
        {"panic_assert",2,29,"comptime assertion failed"},
        {"panic_assert_normal",2,29,"comptime assertion failed"},
        {"panic_assert_panics",2,29,"comptime assertion failed"},
        {"panic_batch",4,14,"comptime division by zero"},
        {"panic_bounds_message",2,29,"comptime index out of bounds"},
        {"panic_capture",2,29,"comptime division by zero"},
        {"panic_cell",2,29,"comptime division by zero"},
        {"panic_cleanup",2,29,"comptime division by zero"},
        {"panic_cleanup_local",3,29,"comptime division by zero"},
        {"panic_code",2,29,"comptime division by zero"},
        {"panic_cross",3,29,"comptime division by zero"},
        {"panic_enum",3,29,"comptime division by zero"},
        {"panic_error_cleanup_local",4,29,"comptime division by zero"},
        {"panic_eval_once",3,29,"comptime index out of bounds"},
        {"panic_invoke",4,29,"comptime division by zero"},
        {"panic_io",2,29,"comptime requires an admitted deterministic closed-value call closure"},
        {"panic_local",2,29,"comptime division by zero"},
        {"panic_math",2,16,"comptime value range violation"},
        {"panic_nested",3,29,"comptime division by zero"},
        {"panic_null",2,29,"comptime null unwrap"},
        {"panic_nullable",3,29,"comptime division by zero"},
        {"panic_owning",2,32,"comptime assertion failed"},
        {"panic_path_bounds",2,29,"comptime index out of bounds"},
        {"panic_pending_cleanup",2,29,"comptime division by zero"},
        {"panic_project_bounds",3,29,"comptime index out of bounds"},
        {"panic_projection_recheck",4,29,"comptime index out of bounds"},
        {"panic_range",2,29,"comptime value range violation"},
        {"panic_return_info",3,29,"comptime division by zero"},
        {"panic_struct",3,29,"comptime division by zero"},
        {"panic_tuple",2,29,"comptime division by zero"},
        {"panic_unhandled_assert",2,29,"comptime assertion failed"},
        {"ref_closure_panic",2,29,"comptime division by zero"},
        {"try_assert_comptime",6,16,"comptime forced try raised panic"},
        {"panic_error_channel",0,0,NULL}
    };
    static const char original[]=XR_CTFE_CLEANUP_ORIGINAL;
    static const char suffix[]="panic_cleanup_escape.xr";
    _Static_assert(sizeof(original)>sizeof(suffix),"fixture path includes its directory");
    const size_t prefix=sizeof(original)-sizeof(suffix);
    CHECK(!strcmp(original+prefix,suffix));
    const XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_MEMORY,"ctfe-diagnostics",NULL};
    uint64_t before=held(context);size_t blocks=live;
    for(size_t i=0;i<sizeof(cases)/sizeof(cases[0]);++i) {
        char path[sizeof(original)+64],text[4096];
        int n=snprintf(path,sizeof(path),"%.*s%s.xr",(int)prefix,original,cases[i].name);
        CHECK(n>0 && (size_t)n<sizeof(path));
        FILE *input=fopen(path,"rb");CHECK(input);
        size_t length=fread(text,1,sizeof(text),input);
        CHECK(length && length<sizeof(text) && feof(input) && !ferror(input) && fclose(input)==0);
        XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(context->resources,&session)==XR_COMPILE_RESOURCE_OK);
        XrXirSourceRequest request={session,NULL,&authority,context,XR_CTFE_CLEANUP_STDLIB,NULL,XR_XIR_PROGRAM,NULL,XR_XIR_HOST_TARGET};
        XrXirSourceText source={NULL,text,length};XrXirSourceResult result={0};XrXirSourceDiagnostic diagnostic={0};
        XrXirStatus status=xr_xir_compile_source_check_text(&request,&source,&result,&diagnostic,NULL);
        xr_compile_session_free(session);
        if(cases[i].message) {
            if(status!=XR_XIR_BAD_TYPE || strcmp(diagnostic.message,cases[i].message))
                fprintf(stderr,"%s: %u at %d:%d %s\n",cases[i].name,(unsigned)status,diagnostic.line,diagnostic.column,diagnostic.message);
            CHECK(status==XR_XIR_BAD_TYPE && diagnostic.status==status && !result.checked && !result.snapshot);
            CHECK(diagnostic.line==cases[i].line && diagnostic.column==cases[i].column);
            CHECK(!strcmp(diagnostic.message,cases[i].message));
        } else CHECK(status==XR_XIR_OK && result.checked && result.snapshot);
        xr_xir_compile_source_result_free(&result);
        CHECK(held(context)==before && live==blocks);
    }
}
int main(void) {
    XrXirCompileContext context=context_new();uint64_t empty=held(&context);uint8_t identity[32]={0};
    XrXirArtifact *artifact=receive(&context,XR_CTFE_CLEANUP_ORIGINAL,identity);
    allocation_failures(&context,artifact,identity,"answer",XR_XIR_CTFE_DIVIDE_BY_ZERO);
    xr_xir_compile_artifact_free(artifact);CHECK(held(&context)==empty);
    artifact=receive(&context,XR_CTFE_CLEANUP_FIXTURE,identity);
    const char *names[]={"ctfeOldGraph","ctfePendingLocal","ctfeRemaining","ctfeBusinessLocal"};
    for(size_t i=0;i<sizeof(names)/sizeof(names[0]);++i)number(artifact,identity,names[i],42);
    observe_cleanup(artifact,identity);
    allocation_failures(&context,artifact,identity,"ctfeBothMessage",XR_XIR_CTFE_OK);
    allocation_failures(&context,artifact,identity,"ctfeReplace",XR_XIR_CTFE_DIVIDE_BY_ZERO);
    allocation_failures(&context,artifact,identity,"ctfeReplace446",XR_XIR_CTFE_TRY_ASSERT_FAILURE);
    diagnostic_cases(&context);
    failures(&context,artifact,identity);
    XrXirCtfeCallRequest request=selected(artifact,identity,"ctfeBothMessage");XrXirValue value={0};
    CHECK(xr_xir_compile_ctfe_calls(&request,&value)==XR_XIR_CTFE_OK);xr_xir_compile_artifact_free(artifact);
    xr_compile_resources_release(context.resources);context.resources=NULL;
    check_output(&value,XR_XIR_CTFE_OK);
    size_t calls=attempts;deny_allocations=true;xr_xir_value_drop(&value);deny_allocations=false;
    CHECK(empty>0 && calls==attempts && !live);
    puts("CTFE cleanup: error graphs, first-fault diagnostics, active frame rollback and retired owned message PASS");return 0;
}
