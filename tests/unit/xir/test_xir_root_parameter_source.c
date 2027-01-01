/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_root_parameter_source.c - Source actual bindings through Checked
 */
#include "types/xcompile_memory.h"
#include "xir/xxir_source.h"
#include "xir_effect_fixture.h"
#include "xir/xxir_effects.h"
#include "types/xty_pool.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_internal.h"
#include "toolchain/xcompiler_session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xir_lower_fixture.h"
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#include "xir_library_compile_owner.h"
#include "xir_root_parameter_oracles.h"
typedef struct RootParameterSourceOperation {
    const RootParameterSourceOracle *oracle;
    bool qualify;
} RootParameterSourceOperation;
static const RootParameterSourceOracle rps_capture_oracles[]={
    {"capture-pure.xr",
     "fn apply(callback:fn()->i64)->i64{return callback()}\n"
     "fn capture(callback:fn()->i64)->i64{const thunk=fn()->i64{return callback()};return apply(thunk)}\n"
     "fn pure()->i64{return 7}\n"
     "fn run()->i64{return capture(pure)}\nprint(run())\n",7,"7\n",2},
    {"capture-root.xr",
     "var state:i64=9\n"
     "fn apply(callback:fn()->i64)->i64{return callback()}\n"
     "fn capture(callback:fn()->i64)->i64{const thunk=fn()->i64{return callback()};return apply(thunk)}\n"
     "fn rooted()->i64{return state}\n"
     "fn run()->i64{return capture(rooted)}\nprint(run())\n",9,"9\n",2},
    {"capture-fixed.xr",
     "fn apply(callback:fn()->i64)->i64{return callback()}\n"
     "fn capture(callback:fn()->i64)->i64{const thunk=fn()->i64{return callback()};return apply(thunk)}\n"
     "fn pure()->i64{return 7}\n"
     "fn run()->i64{const fixed:fn()->i64=pure;return capture(fixed)}\nprint(run())\n",7,"7\n",2}
};

/* The type of a function value is refined after its uses exist. Reading the
 * written artifact back verifies that every use still has the same type. */
#define RPS_FLOW \
    "fn one()->i64{return 1}\nfn two()->i64{return 2}\n" \
    "fn show(f:fn()->i64){print(f())}\n" \
    "fn sum(a:Array<fn()->i64>)->i64{return a[0]()+a[1]()}\n"
/* The same with a function that only the main program can run. */
#define RPS_MEET RPS_FLOW "var step=2\nfn moves()->i64{return 10*step}\n"
static const RootParameterSourceOracle rps_flow_oracles[]={
    {"flow-loop.xr",RPS_FLOW "for(f in [one,two]){show(()=>{return f()})}\n",0,"1\n2\n",4},
    {"flow-loop-local.xr",RPS_FLOW "fn run(){for(f in [one,two]){show(()=>{return f()})}}\nrun()\n",0,"1\n2\n",4},
    {"flow-map.xr",RPS_FLOW "for(k,f in {\"a\":one}){show(()=>{return f()+len(k)})}\n",0,"2\n",2},
    {"flow-tuple.xr",RPS_FLOW "match((one,2)){(f,n)=>show(()=>{return f()+n})}\n",0,"3\n",2},
    {"flow-self.xr",RPS_FLOW "fn run(){fn down(n:i64)->i64{return n==0?5:down(n-1)}\nshow(()=>{return down(3)})}\nrun()\n",
     0,"5\n",2},
    {"flow-module-array.xr",RPS_FLOW "const a=[one,two]\nfor(f in a){show(()=>{return f()+a[1]()})}\n",
     0,"3\n4\n",4},
    {"flow-module-tuple.xr",RPS_FLOW "const t=(one,2)\nconst (f,n)=t\nshow(()=>{return f()+n})\n",0,"3\n",2},
    {"flow-written-type.xr",RPS_FLOW "fn run(){const a=[one,two]\nshow(()=>{return sum(a)})}\nrun()\n",0,"3\n",2},
    {"flow-written-type-module.xr",RPS_FLOW "const a=[one,two]\nprint(sum(a))\nvar b:Array<fn()->i64>=[]\nb.push(a[1])\n",
     0,"3\n",2},
    {"flow-written-type-result.xr",RPS_FLOW "fn run(){const make=()=>{return [one,two]}\nprint(sum(make()))}\nrun()\n",
     0,"3\n",2},
    {"meet-rows.xr",RPS_MEET "fn run(){const rows=[[one],[moves,one]]\nprint(rows[1][0]())}\nrun()\n",0,"20\n",3},
    {"meet-tuples.xr",RPS_MEET "fn run(){for((f,n) in [(one,1),(moves,2)]){print(f()+n)}}\nrun()\n",0,"2\n22\n",5},
    {"meet-map.xr",RPS_MEET "fn run(){const m={\"a\":[one],\"b\":[moves]}\nprint(m[\"b\"]![0]())}\nrun()\n",0,"20\n",3},
    {"meet-condition.xr",RPS_MEET "fn run(b:bool){const row=b ? [one] : [moves]\nprint(row[0]())}\nrun(true)\nrun(false)\n",
     0,"1\n20\n",5},
    {"meet-match.xr",RPS_MEET "fn run(n:i64){const row=match(n){0=>[one],_=>match(n){1=>[two],_=>[moves]}}\nprint(row[0]())}\n"
     "run(0)\nrun(1)\nrun(2)\n",0,"1\n2\n20\n",7},
    {"meet-returns.xr",RPS_MEET "fn run(b:bool){const make=()=>{if(b){return [one]}\nreturn [moves]}\nprint(make()[0]())}\n"
     "run(true)\nrun(false)\n",0,"1\n20\n",5},
    {"meet-captured.xr",RPS_MEET "fn run(b:bool){const a=[one]\nconst c=[moves]\nshow(()=>{const row=b?a:c\nreturn row[0]()})}\n"
     "run(true)\nrun(false)\n",0,"1\n20\n",5},
    {"meet-module.xr",RPS_MEET "const a=[one]\nconst c=[moves]\nconst rows=[a,c]\nshow(()=>{return rows[0][0]()+rows[1][0]()})\n",
     0,"21\n",3},
    {"meet-closures.xr",RPS_MEET "fn run(b:bool){const make=b ? (()=>[one]) : (()=>[moves])\nshow(()=>{return make()[0]()})}\n"
     "run(true)\nrun(false)\n",0,"1\n20\n",5},
    {"meet-frozen.xr",RPS_MEET "fn run(b:bool){const make=()=>{if(b){return [one]}\nreturn [moves]}\n"
     "const rows=[make(),[two]]\nprint(sum([...rows[0],...rows[1]]))}\nrun(true)\nrun(false)\n",0,"3\n22\n",5}
};

static void rps_write(const RootParameterSourceOracle *oracle) {
    char path[1024];CHECK(snprintf(path,sizeof(path),"%s/%s",XR_ROOT_PARAMETER_SOURCE_FIXTURES,oracle->file)>0);
    FILE *file=NULL;
#ifdef _MSC_VER
    CHECK(fopen_s(&file,path,"wb")==0 && file);
#else
    file=fopen(path,"wb");CHECK(file);
#endif
    size_t bytes=strlen(oracle->text);
    CHECK(fwrite(oracle->text,1,bytes,file)==bytes && fclose(file)==0);
}
static uint32_t rps_named(const XrXirModule *module, const char *name) {
    size_t length=strlen(name);
    for (uint32_t f=0;f<module->function_count;++f)
        if (module->functions[f].name_length==length && !memcmp(module->functions[f].name,name,length)) return f;
    return UINT32_MAX;
}
static void rps_template(XrXirArtifact *artifact) {
    const XrXirModule *m=xr_xir_compile_artifact_module(artifact);
    CHECK(m && m->stage==XR_XIR_CHECKED && m->provenance && m->provenance->kind==1);
    uint32_t apply=rps_named(m,"apply");CHECK(apply!=UINT32_MAX);
    XrXirEffects *effects=NULL;
    CHECK(xir_fixture_effects(artifact,&effects)==XR_XIR_OK && effects);
    const XrXirFunctionEffectContract *c=xir_effects_contract(effects,apply);
    CHECK(c && c->parameter_count==1 && c->parameters[0].kind==1);
    xr_xir_compile_effects_free(effects);
}
static void rps_instance(XrXirArtifact *artifact) {
    const XrXirModule *m=xr_xir_compile_artifact_module(artifact);
    CHECK(m && m->provenance && m->provenance->kind==2 && m->provenance->source);
    const XrXirModule *source=xr_xir_compile_artifact_module(m->provenance->source);
    uint32_t run=rps_named(source,"run");CHECK(run!=UINT32_MAX);
    uint32_t destination=UINT32_MAX;
    for (uint32_t f=0;f<m->function_count;++f)
        if (m->provenance->origins[f].function==run && !m->provenance->origins[f].argument_count &&
            !m->provenance->origins[f].effect_argument_count) destination=f;
    CHECK(destination!=UINT32_MAX);
    XrXirEffects *effects=NULL;
    CHECK(xir_fixture_effects(artifact,&effects)==XR_XIR_OK && effects);
    CHECK(xir_fixture_effect_read(&artifact->context, effects,destination).status == XR_XIR_OK);
    uint32_t instances=0;
    uint32_t apply=rps_named(source,"apply");CHECK(apply!=UINT32_MAX);
    for (uint32_t f=0;f<m->function_count;++f) {
        const XrXirOrigin *origin=&m->provenance->origins[f];
        if (origin->function!=apply) continue;
        CHECK(!origin->effect_argument_count && !origin->effect_arguments && !origin->argument_count);
        ++instances;
    }
    CHECK(instances==1);xr_xir_compile_effects_free(effects);
}
static XrXirStatus rps_operation(const XrXirCompileContext *context, void *opaque) {
    const RootParameterSourceOperation *operation=opaque;
    const RootParameterSourceOracle *oracle=operation->oracle;
    char path[1024];CHECK(snprintf(path,sizeof(path),"%s/%s",XR_ROOT_PARAMETER_SOURCE_FIXTURES,oracle->file)>0);
    XrCompilerSession *session=NULL;
    XrCompileResourceStatus created=xr_compile_session_new(context->resources,&session);
    if (created!=XR_COMPILE_RESOURCE_OK)
        return xir_compile_resource_status(created);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,XR_ROOT_PARAMETER_SOURCE_FIXTURES};
    XrXirSourceRequest request={session,path,&authority,context,NULL,NULL,XR_XIR_PROGRAM,NULL, XR_XIR_HOST_TARGET};
    XrXirSourceResult result={0};XrXirSourceDiagnostic diagnostic={0};XrXirSourceFailure failure={0};
    XrXirArtifact *read=NULL,*instance=NULL,*lowered=NULL;XrXirCheckedPacket packet={0};
    const XrXirTarget target=XR_XIR_HOST_TARGET;
    XrXirStatus status=xr_xir_compile_source_check(&request,&result,&diagnostic,&failure);
    xr_compile_session_free(session);
    if (status==XR_XIR_OK) {
        CHECK(result.checked && result.snapshot && !failure.path);
        if (operation->qualify) rps_template(result.checked);
        status=xr_xir_compile_checked_write(result.checked,&packet,NULL);
    }
    if (status==XR_XIR_OK) status=xr_xir_compile_checked_read(context,packet.bytes,packet.length,&read,NULL);
    if (status==XR_XIR_OK) status=xr_xir_compile_specialize(read,&instance,NULL, NULL);
    if (status==XR_XIR_OK) {
        if (operation->qualify) rps_instance(instance);
        status=xir_fixture_lower(instance,&target, NULL,&lowered,NULL);
    }
    if (status==XR_XIR_OK) { CHECK(lowered);status=xir_artifact_verify(lowered,NULL, NULL); }
    if (status!=XR_XIR_OK && source_program_compile_fail_at==SIZE_MAX && status!=XR_XIR_BUDGET)
        fprintf(stderr,"%s status%u %d:%d %s\n",oracle->file,status,diagnostic.line,diagnostic.column,diagnostic.message);
    xr_xir_compile_artifact_free(lowered);xr_xir_compile_artifact_free(instance);xr_xir_compile_artifact_free(read);
    xr_xir_compile_checked_packet_free(&packet);xr_xir_compile_source_failure_free(&failure);
    xr_xir_compile_source_result_free(&result);return status;
}
static void rps_write_all(void) {
    for(size_t i=0;i<sizeof(rps_oracles)/sizeof(rps_oracles[0]);++i)rps_write(&rps_oracles[i]);
    for(size_t i=0;i<sizeof(rps_capture_oracles)/sizeof(rps_capture_oracles[0]);++i)rps_write(&rps_capture_oracles[i]);
    for(size_t i=0;i<sizeof(rps_flow_oracles)/sizeof(rps_flow_oracles[0]);++i)rps_write(&rps_flow_oracles[i]);
}
int main(void) {
    rps_write_all();
    RootParameterSourceOperation operation={&rps_oracles[0],true};
    for (size_t i=0;i<sizeof(rps_oracles)/sizeof(rps_oracles[0]);++i) {
        LibraryCompileOwner owner={0};CHECK(library_compile_owner_new(&owner,&library_compile_limits)==XR_XIR_OK);
        operation.oracle=&rps_oracles[i];
        CHECK(rps_operation(&owner.context,&operation)==XR_XIR_OK);library_compile_owner_drop(&owner);
    }
    for (size_t i=0;i<sizeof(rps_capture_oracles)/sizeof(rps_capture_oracles[0]);++i) {
        LibraryCompileOwner owner={0};CHECK(library_compile_owner_new(&owner,&library_compile_limits)==XR_XIR_OK);
        operation.oracle=&rps_capture_oracles[i];
        CHECK(rps_operation(&owner.context,&operation)==XR_XIR_OK);library_compile_owner_drop(&owner);
    }
    size_t refused=0;
    for (size_t i=0;i<sizeof(rps_flow_oracles)/sizeof(rps_flow_oracles[0]);++i) {
        LibraryCompileOwner owner={0};CHECK(library_compile_owner_new(&owner,&library_compile_limits)==XR_XIR_OK);
        operation=(RootParameterSourceOperation){&rps_flow_oracles[i],false};
        refused+=rps_operation(&owner.context,&operation)!=XR_XIR_OK;library_compile_owner_drop(&owner);
    }
    CHECK(!refused);
    operation=(RootParameterSourceOperation){&rps_oracles[0],false};
    library_compile_operation_cases("apply",rps_operation,&operation);
    operation.oracle=&rps_capture_oracles[0];
    library_compile_operation_cases("capture",rps_operation,&operation);
    library_compile_observer_free();return 0;
}
