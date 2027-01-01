/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "xir/xxir_source.h"
#include "xir/xxir_source_corpus.h"
#include "xir/xxir_checked.h"
#include "types/xcompile_memory.h"
#include "types/xty_pool.h"
#include "toolchain/xcompiler_session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1); } } while (0)
#include "../xir_source_compile_owner.h"

static XrXirStatus check_source(const char *source,XrCompileResourceLimits limits,bool observe,
    XrXirSourceResult *result,uint64_t *peak) {
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    XrCompileResourceStatus created=xr_compile_resources_new(&limits,&context.resources);
    if(created!=XR_COMPILE_RESOURCE_OK)return xir_compile_resource_status(created);
    XrCompilerSession *session=NULL;
    XrXirStatus status=xir_compile_resource_status(xr_compile_session_new(context.resources,&session));
    if(status==XR_XIR_OK) {
        XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,XR_CONDITIONAL_ROOT};
        XrXirSourceRequest request={.session=session,.entry_path=XR_CONDITIONAL_ROOT "/conditional.xr",
            .authority=&authority,.context=&context,.linkage_kind=XR_XIR_PROGRAM,.target=XR_XIR_HOST_TARGET};
        XrXirSourceText text={"conditional.xr",source,strlen(source)};
        XrXirSourceDiagnostic diagnostic={0};
        status=xr_xir_compile_source_check_corpus(
            &(XrXirSourceCorpusRequest){.entry=&request,.text=&text,.observe=observe},result,&diagnostic,NULL);
        CHECK(diagnostic.status==status);
        if(status!=XR_XIR_OK && status!=XR_XIR_MEMORY_LIMIT && status!=XR_XIR_OUT_OF_MEMORY)
            fprintf(stderr,"%d:%d %s\n",diagnostic.line,diagnostic.column,diagnostic.message);
    }
    xr_compile_session_free(session);
    XrCompileResourceStats stats={0};
    CHECK(xr_compile_resources_stats(context.resources,&stats)==XR_COMPILE_RESOURCE_OK);
    *peak=stats.peak_bytes;
    xr_compile_resources_release(context.resources);
    return status;
}
static XrXirStatus check_text(const char *source,XrCompileResourceLimits limits,
    XrXirSourceResult *result,uint64_t *peak) {
    return check_source(source,limits,false,result,peak);
}
static void release_result(XrXirSourceResult *result,bool success) {
    CHECK((result->checked!=NULL)==success && (result->snapshot!=NULL)==success);
    xr_xir_compile_source_result_free(result);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
static void failures(void) {
    const char *source="fn f(t:bool,a:i8,b:i64)->i64{var x=t?a:b;var y=t?null:x;return y??0}\n";
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirSourceResult result={0};uint64_t peak=0,unused=0;
    source_fixture_compile_attempts=0;
    CHECK(check_text(source,limits,&result,&peak)==XR_XIR_OK);
    size_t sites=source_fixture_compile_attempts;
    CHECK(sites && peak>1);
    release_result(&result,true);
    for(size_t i=0;i<sites;++i) {
        source_fixture_compile_attempts=0;
        source_fixture_compile_fail_at=i;
        source_fixture_compile_injected=false;
        CHECK(check_text(source,limits,&result,&unused)==XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected);
        release_result(&result,false);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    source_fixture_compile_injected=false;
    limits=(XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE,peak-1,true};
    CHECK(check_text(source,limits,&result,&unused)==XR_XIR_MEMORY_LIMIT);
    release_result(&result,false);
    limits.memory_limit=peak;
    CHECK(check_text(source,limits,&result,&unused)==XR_XIR_OK);
    release_result(&result,true);
    printf("Conditional Source allocation failures=%zu exact budget=%llu\n",sites,(unsigned long long)peak);
}
/* A direct loan keeps the actual signature. A conditional has a common
 * source type, including its error, even if execution can use a narrower one. */
static void callback_types(void) {
    const char *source =
        "enum Fault { Bad }\n"
        "fn answer() -> i64 { return 42 }\n"
        "fn fail() throws(Fault) -> i64 { throw Fault.Bad }\n"
        "fn apply(cb: fn() throws(Error) -> i64) throws(Error) -> i64 { return cb() }\n"
        "fn worker() -> i64 {\n"
        "    try {\n"
        "        const a = apply(answer)\n"
        "        const b = apply(true ? answer : fail)\n"
        "        return apply(false ? (true ? answer : answer) : fail) + a + b\n"
        "    } catch(e) { return 17 }\n"
        "}\n"
        "print(worker())\n";
    XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_ORDINARY, 0, true};
    XrXirSourceResult result = {0};
    uint64_t peak = 0;
    CHECK(check_source(source, limits, true, &result, &peak) == XR_XIR_OK);
    const XrXirTypes *types = xr_xir_compile_artifact_module(result.checked)->types;
    const XrXirSourceObserved *known = xr_xir_compile_source_snapshot_observed(result.snapshot);
    unsigned found[3] = {0};
    for (uint32_t i = 0; i < known->value_count; ++i) {
        const XrXirObservedValue *e = &known->values[i];
        if (e->range.module || e->range.line < 7 || e->range.line > 9) continue;
        const XrXirTypeNode *type = xr_xir_type_node(types, e->type);
        if (!type || type->kind != XR_XIR_TYPE_CALLABLE || type->parameter_count) continue;
        CHECK(type->element == (e->range.line == 7 ? XR_XIR_NEVER : XR_XIR_ERROR));
        ++found[e->range.line - 7];
    }
    CHECK(found[0] == 1 && found[1] == 3 && found[2] == 5);
    xr_xir_compile_source_result_free(&result);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}

int main(int argc,char **argv) {
    CHECK(argc==1 || argc==2);
    char source[4096];
    FILE *file=fopen(XR_CONDITIONAL_ROOT "/conditional.xr","rb");CHECK(file);
    size_t length=fread(source,1,sizeof(source),file);
    CHECK(length && length<sizeof(source) && feof(file) && fclose(file)==0);
    source[length]=0;
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,true};
    XrXirSourceResult result={0};uint64_t peak=0;
    CHECK(check_text(source,limits,&result,&peak)==XR_XIR_OK);
    memset(source,'!',sizeof(source));
    XrXirCheckedPacket packet={0},again={0};
    CHECK(xr_xir_compile_checked_write(result.checked,&packet,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&result);
    XrXirCompileContext reader={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&reader.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirArtifact *artifact=NULL;
    CHECK(xr_xir_compile_checked_read(&reader,packet.bytes,packet.length,&artifact,NULL)==XR_XIR_OK);
    CHECK(xr_xir_compile_checked_write(artifact,&again,NULL)==XR_XIR_OK);
    CHECK(packet.length && packet.length==again.length && !memcmp(packet.bytes,again.bytes,again.length));
    if(argc==2) {
        file=fopen(argv[1],"wb");CHECK(file);
        CHECK(fwrite(packet.bytes,1,packet.length,file)==packet.length && fclose(file)==0);
    }
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_checked_packet_free(&again);
    xr_xir_compile_artifact_free(artifact);
    xr_compile_resources_release(reader.resources);
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
    callback_types();
    failures();
    return 0;
}
