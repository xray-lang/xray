/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_root_effects.c - Numeric semantic summary ownership and failure boundaries
 */
#include "base/xmalloc.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_effects.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_source.h"
#include "xir/xxir_source_calls.h"
#include "xir/xxir_source_corpus.h"
#include "xir/xxir_source_query_internal.h"
#include "toolchain/xcompiler_session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c); exit(1); } } while (0)
#include "xir_effect_analysis_owner.h"
#include "xir/xxir_effects.c"
#include "xir/xxir_storage_flow.c"
#include "xir_local_error_atom_cases.h"
static uint8_t root_closed(const EffectCheckedRoots *roots, uint32_t function) {
    const EffectCheckFunction *row = effect_checked_root_row(roots, function);
    CHECK(row);
    return roots->node[row->root].closed;
}
static XrXirStatus preparation_observer_failure(void *context,const XrXirModule *module,
    uint32_t function,uint32_t instruction,const XrXirInstruction *op) {
    (void)module;(void)function;(void)op;
    return instruction==*(const uint32_t *)context?XR_XIR_BAD_VALUE:XR_XIR_OK;
}
static void preparation_failure_locations(void) {
    XrXirInstruction instructions[]={
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64,.immediate=1},
        {.op=XR_XIR_RETURN,.args={0}}
    };
    XrXirBlock block={.count=3};XrXirTypes types={0};
    XrXirFunction function={.result=XR_XIR_I64,.error_type=XR_XIR_NEVER,
        .instructions=instructions,.instruction_count=3,.blocks=&block,.block_count=1};
    XrXirModule module={.functions=&function,.function_count=1,.types=&types};
    EffectMark baseline=effect_mark();
    for (uint32_t instruction=0;instruction<3;++instruction) {
        EffectCheckedRoots *roots=NULL;
        XrXirDiagnostic diagnostic={XR_XIR_OK,71,72,73,XR_XIR_DIAGNOSTIC_NONE,0};
        XrXirRootRefiner refiner={.context=&instruction,.observe=preparation_observer_failure};
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &refiner, &roots, false, &diagnostic)==XR_XIR_BAD_VALUE);
        CHECK(!roots && diagnostic.status==XR_XIR_BAD_VALUE && diagnostic.function==0 &&
            diagnostic.block==0 && diagnostic.instruction==instruction && diagnostic.reason==XR_XIR_DIAGNOSTIC_NONE);
        effect_mark_check(baseline);
    }
    uint32_t no_failure=UINT32_MAX;EffectCheckedRoots *roots=NULL;
    XrXirDiagnostic diagnostic={XR_XIR_OK,71,72,73,XR_XIR_DIAGNOSTIC_NONE,0};
    XrXirRootRefiner refiner={.context=&no_failure,.observe=preparation_observer_failure};
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &refiner, &roots, false, &diagnostic)==XR_XIR_OK);
    CHECK(roots && diagnostic.status==XR_XIR_OK && diagnostic.function==71 && diagnostic.block==72 && diagnostic.instruction==73);
    effect_checked_roots_free(roots);effect_mark_check(baseline);
}
static uint32_t root_find(const XrXirModule *module,const char *name) {
    size_t length=strlen(name);
    for(uint32_t f=0;f<module->function_count;++f)
        if(module->functions[f].name_length==length&&!memcmp(module->functions[f].name,name,length))return f;
    fprintf(stderr,"root oracle missing function %s\n",name);return UINT32_MAX;
}
static XrXirStatus root_call_snapshot_copy(const XrXirSourceSnapshot *source,XrXirSourceSnapshot **output) {
    XrXirSourceSnapshot *copy=NULL;
    XrXirStatus status=xr_xir_compile_source_snapshot_copy_v2(&effect_context,
        xr_xir_compile_source_snapshot_view(source),xr_xir_compile_source_snapshot_construction(source),&copy);
    if(status==XR_XIR_OK)status=xr_xir_compile_source_snapshot_syntax_copy(copy,
        xr_xir_compile_source_snapshot_syntax(source));
    if(status==XR_XIR_OK)status=xr_xir_compile_source_snapshot_calls_copy(copy,
        xr_xir_compile_source_snapshot_calls(source));
    if(status!=XR_XIR_OK){xr_xir_compile_source_snapshot_free(copy);return status;}
    *output=copy;return XR_XIR_OK;
}
static XrXirSourceSnapshot *root_generator_call_owner(const XrXirSourceSnapshot *source) {
    EffectMark baseline=effect_mark();XrXirSourceSnapshot *copy=NULL;
    attempts=0;injected=false;
    CHECK(root_call_snapshot_copy(source,&copy)==XR_XIR_OK);
    size_t sites=attempts;xr_xir_compile_source_snapshot_free(copy);effect_mark_check(baseline);
    for(size_t site=0;site<sites;++site) {
        copy=NULL;attempts=0;injected=false;fail_at=site;
        XrXirStatus status=root_call_snapshot_copy(source,&copy);fail_at=SIZE_MAX;
        if(status!=XR_XIR_OUT_OF_MEMORY||!injected||copy)
            fprintf(stderr,"generator call snapshot site%zu/%zu status%u injected%d\n",site,sites,(unsigned)status,injected);
        CHECK(status==XR_XIR_OUT_OF_MEMORY&&injected&&!copy);effect_mark_check(baseline);
    }
    attempts=0;injected=false;CHECK(root_call_snapshot_copy(source,&copy)==XR_XIR_OK);
    printf("captured generator call snapshot: %zu allocation failures PASS\n",sites);
    return copy;
}
static void root_call_receiver_owner(const XrXirSourceSnapshot *source) {
    EffectMark baseline=effect_mark();
    XrXirSourceView view=*xr_xir_compile_source_snapshot_view(source);
    const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(source);
    const XrXirSourceCalls *calls=xr_xir_compile_source_snapshot_calls(source);
    uint32_t method=0,other=UINT32_MAX;
    for(uint32_t i=0;i<view.declaration_count;++i) {
        if(syntax->declarations[i].role!=XR_XIR_SOURCE_SYNTAX_RECEIVER)continue;
        uint32_t parent=view.declarations[i].parent;
        if(!strcmp(view.declarations[parent-1].name,"get"))method=parent;
        if(!strcmp(view.declarations[parent-1].name,"init"))other=i;
    }
    CHECK(method&&other!=UINT32_MAX);
    uint32_t call=UINT32_MAX;
    for(uint32_t i=0;i<calls->count;++i) {
        uint32_t ref=calls->items[i].reference;
        if(ref!=UINT32_MAX&&view.references[ref].target==method)call=i;
    }
    CHECK(call!=UINT32_MAX&&calls->items[call].signature.receiver_count==1);
    XrXirSourceDeclaration *decls=effect_malloc(view.declaration_count*sizeof(*decls));
    CHECK(decls);
    const XrXirSourceDeclaration *original=view.declarations;
    view.declarations=decls;
    enum { DUPLICATE, WRONG_ID, IMPLICIT_AND_EXPLICIT, VALID };
    for(int probe=DUPLICATE;probe<=VALID;++probe) {
        memcpy(decls,original,view.declaration_count*sizeof(*decls));
        if(probe==DUPLICATE)decls[other].parent=method;
        if(probe==WRONG_ID)decls[method-1].id=0;
        if(probe==IMPLICIT_AND_EXPLICIT)decls[method-1].checked_receiver_count=1;
        XrXirSourceSnapshot *copy=NULL;
        CHECK(xr_xir_compile_source_snapshot_copy_v2(&effect_context,&view,
            xr_xir_compile_source_snapshot_construction(source),&copy)==XR_XIR_OK);
        CHECK(xr_xir_compile_source_snapshot_syntax_copy(copy,syntax)==XR_XIR_OK);
        EffectMark mark=effect_mark();
        if(probe!=VALID) {
            CHECK(xr_xir_compile_source_snapshot_calls_copy(copy,calls)==XR_XIR_BAD_STRUCTURE);
            CHECK(!xr_xir_compile_source_snapshot_calls(copy));effect_mark_check(mark);
        } else {
            XrXirSourceCalls altered=*calls;
            XrXirSourceCall *items=effect_malloc(calls->count*sizeof(*items));
            CHECK(items);
            memcpy(items,calls->items,calls->count*sizeof(*items));
            items[call].signature.receiver_count=0;altered.items=items;
            CHECK(xr_xir_compile_source_snapshot_calls_copy(copy,&altered)==XR_XIR_BAD_STRUCTURE);
            effect_free(items);
            CHECK(!xr_xir_compile_source_snapshot_calls(copy));effect_mark_check(mark);
            /* Each failed copy rolls back to the same syntax owner for a retry. */
            for(size_t site=0;;++site) {
                attempts=0;injected=false;fail_at=site;
                XrXirStatus status=xr_xir_compile_source_snapshot_calls_copy(copy,calls);
                fail_at=SIZE_MAX;
                if(status==XR_XIR_OK){CHECK(!injected&&site==attempts&&site>0);break;}
                CHECK(injected&&status==XR_XIR_OUT_OF_MEMORY);
                CHECK(!xr_xir_compile_source_snapshot_calls(copy));effect_mark_check(mark);
            }
            const XrXirSourceCalls *owned=xr_xir_compile_source_snapshot_calls(copy);
            CHECK(owned&&owned->items[call].signature.receiver_count==1);
            CHECK(owned->functions!=calls->functions);
            CHECK(!memcmp(owned->functions,calls->functions,calls->declaration_count*sizeof(*calls->functions)));
        }
        xr_xir_compile_source_snapshot_free(copy);
    }
    effect_free(decls);effect_mark_check(baseline);
}
static XrXirArtifact *root_source_expect(const char *file,XrXirStatus expected,const char *message) {
    char path[1024];CHECK(snprintf(path,sizeof(path),"%s/%s",XR_ROOT_EFFECT_FIXTURES,file)>0);
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(effect_context.resources,&session)==XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority={XR_MODULE_IDENTITY_SCRIPT,NULL,XR_ROOT_EFFECT_FIXTURES};
    XrXirSourceRequest request={session,path,&authority,&effect_context,NULL,NULL,XR_XIR_PROGRAM,NULL, XR_XIR_HOST_TARGET};
    XrXirSourceResult source={0};XrXirSourceDiagnostic diagnostic={0};XrXirSourceFailure failure_path={0};
    XrXirStatus status=xr_xir_compile_source_check(&request,&source,&diagnostic,&failure_path);
    if(status!=expected)fprintf(stderr,"root source %s status%u %d:%d %s\n",
        file,status,diagnostic.line,diagnostic.column,diagnostic.message);
    CHECK(status==expected);
    if (message && strcmp(diagnostic.message,message)) fprintf(stderr,"root source %s diagnostic: %s\n",file,diagnostic.message);
    CHECK(!message || !strcmp(diagnostic.message,message));
    CHECK(expected==XR_XIR_OK?(source.checked!=NULL):(!source.checked&&!source.snapshot));
    XrXirSourceSnapshot *retained_calls=NULL;
    if (expected==XR_XIR_OK) {
        CHECK(xr_xir_compile_source_snapshot_calls(source.snapshot)==NULL);
        XrXirSourceCorpusRequest corpus={&request,NULL,0,NULL,0};
        XrXirSourceResult observed={0};
        XrXirSourceDiagnostic observed_diagnostic={0};
        XrXirStatus observed_status=xr_xir_compile_source_check_corpus(&corpus,&observed,&observed_diagnostic,NULL);
        if(observed_status!=XR_XIR_OK)fprintf(stderr,"root observed source %s status%u %d:%d %s\n",
            file,(unsigned)observed_status,observed_diagnostic.line,observed_diagnostic.column,observed_diagnostic.message);
        CHECK(observed_status==XR_XIR_OK);
        const XrXirSourceCalls *calls=xr_xir_compile_source_snapshot_calls(observed.snapshot);
        const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(observed.snapshot);
        CHECK(calls && view && calls->declaration_count==view->declaration_count);
        if(!strcmp(file,"cleanup_receiver_footprints.xr"))root_call_receiver_owner(observed.snapshot);
        if(!strcmp(file,"entry_cell_footprints.xr"))retained_calls=root_generator_call_owner(observed.snapshot);
        xr_xir_compile_source_result_free(&observed);
    }
    XrXirArtifact *checked=source.checked;source.checked=NULL;
    xr_xir_compile_source_failure_free(&failure_path);xr_xir_compile_source_result_free(&source);xr_compile_session_free(session);
    if(retained_calls) {
        const XrXirSourceCalls *calls=xr_xir_compile_source_snapshot_calls(retained_calls);
        const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(retained_calls);
        const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(retained_calls);
        bool found=false;
        for(uint32_t c=0;c<calls->count;++c) {
            const XrXirSourceCall *call=&calls->items[c];if(call->reference==UINT32_MAX)continue;
            uint32_t target=view->references[call->reference].target;
            const XrXirSourceDeclaration *declaration=&view->declarations[target-1];
            if(strcmp(declaration->name,"values"))continue;
            CHECK(declaration->kind==XR_XIR_SOURCE_FUNCTION&&syntax->declarations[target-1].role==XR_XIR_SOURCE_SYNTAX_NAME);
            CHECK(!declaration->parameter_count&&call->signature.known&&!call->signature.parameter_count&&
                call->signature.result.known&&call->signature.result.type==declaration->type.type);
            found=true;
        }
        CHECK(found);xr_xir_compile_source_snapshot_free(retained_calls);
    }
    return checked;
}
static XrXirArtifact *root_source(const char *file,XrXirStatus expected) {
    return root_source_expect(file,expected,NULL);
}
#include "xir_checkpoint_cases.h"
#include "xir_signal_escaping_cases.h"
#include "xir_closure_placement_cases.h"
#include "xir_root_lifetime_cases.h"
#include "xir_cleanup_flow_cases.h"
#include "xir_indirect_callable_binding_cases.h"

#include "xir_storage_anchor_cases.h"

static void captured_cell_bound_types(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("captured_cell_bounds.xr",XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus status = xr_xir_compile_verify_effects_v2(&effect_context,module,
        artifact->construction,artifact->checked_effects,&diagnostic);
    if (status != XR_XIR_OK) fprintf(stderr,"captured Cell full verification status%u f%u b%u i%u\n",
        status,diagnostic.function,diagnostic.block,diagnostic.instruction);
    CHECK(status == XR_XIR_OK);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(artifact,&packet,&diagnostic) == XR_XIR_OK);
    XrXirArtifact *received = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context,packet.bytes,packet.length,&received,&diagnostic) == XR_XIR_OK);
    xr_xir_compile_artifact_free(received);
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(artifact);
    effect_mark_check(baseline);
    printf("captured Cell bounds: writers and captured handles pass complete verification\n");
}
static XrXirStatus stored_environment_case(const XrXirArtifact *artifact, bool relocate) {
    XrXirEffects *effects = NULL;
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus status = xir_effects_infer_lifetimes_input(&effect_context,
        (XirEffectInput){module,artifact->construction,NULL},&effects,&diagnostic);
    XirStorageFlowView view = {0};
    if (status == XR_XIR_OK) status = xir_storage_flow_view(effects->checked_roots->storage,&view);
    uint32_t opaque = 0;
    XirStoragePointValue observed = {0};
    for (uint32_t p = 0; status == XR_XIR_OK && p < view.point_value_count; ++p) {
        XirStoragePointValue point = view.point_values[p];
        if (point.footprint_input == UINT32_MAX) continue;
        bool external = false;
        for (uint32_t u = 0; u < view.unknown_count; ++u) {
            XirStorageUnknown unknown = view.unknowns[u];
            if (unknown.function == point.function && unknown.value == point.footprint_input)
                CHECK(unknown.bank == XIR_STORAGE_FOOTPRINT);
            external |= unknown.function == point.function && unknown.value == point.footprint_input;
        }
        if (!external) continue;
        EffectCheckOrigins origins = effects->checked_roots->storage_origins;
        CHECK(origins.heads[origins.offsets[point.function]+point.footprint_input] == UINT32_MAX);
        bool edge = false;
        XirStorageFlowFunction row = view.functions[point.function];
        for (uint32_t e = 0; e < row.footprint_flow_count; ++e)
            edge |= row.footprint_flows[e].source == point.footprint_input && row.footprint_flows[e].target == point.value;
        CHECK(edge);
        for (uint32_t e = 0; e < row.flow_count; ++e)
            CHECK(row.flows[e].source != point.footprint_input || row.flows[e].target != point.value);
        ++opaque;
        observed = point;
    }
    if (status == XR_XIR_OK) {
        CHECK(opaque);
        uint32_t f = root_find(module, "transport");
        CHECK(xr_xir_effects_read(effects, f).status == XR_XIR_OK);
        CHECK(root_closed(effects->checked_roots, f) & EFFECT_ROOT_UNRESOLVED);
    }
    uint32_t *values = NULL,*instructions = NULL;
    if (status == XR_XIR_OK && relocate) {
        const XrXirFunction *body = &module->functions[observed.function];
        uint32_t count = body->parameter_count+body->instruction_count;
        values = xir_compile_alloc(&effect_context,(size_t)count*sizeof(*values),&status);
        if (status == XR_XIR_OK) instructions = xir_compile_alloc(&effect_context,
            (size_t)body->instruction_count*sizeof(*instructions),&status);
        if (status == XR_XIR_OK) {
            for (uint32_t v = 0; v < count; ++v) values[v] = v < body->parameter_count ? v : v+1;
            for (uint32_t i = 0; i < body->instruction_count; ++i) instructions[i] = i+1;
            const XirStorageFlowFunction *before = view.functions;
            XirStorageRelocation map = {observed.function,count+1,body->instruction_count+1,values,instructions};
            status = xir_storage_flow_relocate(effects->checked_roots->storage,&map,1,NULL);
            CHECK(xir_storage_flow_view(effects->checked_roots->storage,&view) == XR_XIR_OK);
            if (status != XR_XIR_OK) CHECK(view.functions == before);
            else {
                bool moved = false;
                for (uint32_t p = 0; p < view.point_value_count; ++p) {
                    XirStoragePointValue point = view.point_values[p];
                    moved |= point.function == observed.function && point.value == observed.value+1 &&
                        point.footprint_input == observed.footprint_input+1 && point.instruction == observed.instruction+1;
                }
                CHECK(moved);
            }
        }
    }
    xr_compile_resources_free(values); xr_compile_resources_free(instructions);
    xr_xir_compile_effects_free(effects);
    return status;
}
static void stored_environment_ownership(void) {
    EffectMark baseline = effect_mark();
    XrXirArtifact *artifact = root_source("stored_opaque_transport.xr",XR_XIR_OK);
    EffectMark retained = effect_mark();
    size_t sites[2] = {0};
    for (uint32_t relocated = 0; relocated < 2; ++relocated) {
        attempts = 0; injected = false;
        CHECK(stored_environment_case(artifact,relocated != 0) == XR_XIR_OK);
        sites[relocated] = attempts;
        effect_mark_check(retained);
        for (size_t site = 0; site < sites[relocated]; ++site) {
            attempts = 0; injected = false; fail_at = site;
            CHECK(stored_environment_case(artifact,relocated != 0) == XR_XIR_OUT_OF_MEMORY && injected);
            fail_at = SIZE_MAX; effect_mark_check(retained);
        }
    }
    XrXirCheckedPacket packet = {0};
    XrXirDiagnostic diagnostic = {0};
    CHECK(xr_xir_compile_checked_write(artifact,&packet,&diagnostic) == XR_XIR_OK);
    XrXirArtifact *received = NULL;
    CHECK(xr_xir_compile_checked_read(&effect_context,packet.bytes,packet.length,&received,&diagnostic) == XR_XIR_OK);
    xr_xir_compile_artifact_free(received); xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(artifact); effect_mark_check(baseline);
    printf("stored callable environments: opaque loan leaves, ROOT upper and %zu/%zu allocation failures with relocation PASS\n",
        sites[0],sites[1]);
}
#include "xir_entry_footprint_cases.h"
#include "xir_result_environment_cases.h"
static void direct_root_equations(void) {
    XrXirTypeNode callable = {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_I64,
        .element = XR_XIR_NEVER, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes = &callable, .count = 1};
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE;
    uint32_t arguments[] = {0};
    XrXirType parameters[] = {fn};
    XrXirInstruction apply[] = {
        {.op = XR_XIR_CALL_INDIRECT, .type = XR_XIR_I64, .immediate = 0},
        {.op = XR_XIR_RETURN, .args = {1}}
    };
    XrXirInstruction leaf[] = {{.op = XR_XIR_PLACE_INIT}, {.op = XR_XIR_RETURN}};
    XrXirInstruction call[] = {
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 1},
        {.op = XR_XIR_CALL, .type = XR_XIR_I64, .args = {0, 1}, .immediate = 0},
        {.op = XR_XIR_RETURN, .args = {1}}
    };
    XrXirInstruction bind[] = {
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .args = {0, 1}, .immediate = 0},
        {.op = XR_XIR_RETURN, .args = {1}}
    };
    XrXirInstruction returned[] = {
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 1},
        {.op = XR_XIR_CALL, .type = fn, .args = {0, 1}, .immediate = 3},
        {.op = XR_XIR_CALL_INDIRECT, .type = XR_XIR_I64, .immediate = 1},
        {.op = XR_XIR_RETURN, .args = {2}}
    };
    XrXirFunction functions[] = {
        {.parameters = parameters, .parameter_count = 1, .instructions = apply, .instruction_count = 2},
        {.instructions = leaf, .instruction_count = 2},
        {.instructions = call, .instruction_count = 3, .operands = arguments, .operand_count = 1},
        {.parameters = parameters, .parameter_count = 1, .result = fn,
            .instructions = bind, .instruction_count = 2, .operands = arguments, .operand_count = 1},
        {.instructions = returned, .instruction_count = 4, .operands = arguments, .operand_count = 1}
    };
    for (uint32_t f = 0; f < 5; ++f) functions[f].error_type = XR_XIR_NEVER;
    XrXirEffectParameter parameter = {.kind = XR_XIR_EFFECT_PARAMETER_VARIABLE};
    XrXirFunctionEffectContract contracts[5] = {{.parameters = &parameter, .parameter_count = 1},
        {0}, {0}, {.parameters = &parameter, .parameter_count = 1}, {0}};
    XrXirModule module = {.functions = functions, .function_count = 5, .types = &types};
    EffectMark mark = effect_mark();
    EffectCheckedRoots *roots = NULL;
    attempts = 0;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, contracts, NULL, &roots, true, NULL) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(effect_check_bits(roots, roots->function[0].root)[0] == UINT64_C(1) << EFFECT_ROOT_FACTS);
    CHECK(effect_check_bits(roots, roots->function[1].root)[0] == 1);
    CHECK(effect_check_bits(roots, roots->function[2].root)[0] == 1);
    CHECK(effect_check_bits(roots, roots->function[3].root)[0] == 0);
    CHECK(effect_check_bits(roots, roots->function[3].result)[0] == UINT64_C(1) << EFFECT_ROOT_FACTS);
    CHECK(effect_check_bits(roots, roots->function[4].root)[0] == 1);
    CHECK(roots->modules == 1 && roots->module_offsets[0] == 0 && roots->module_offsets[1] == 5);
    CHECK(!roots->module_functions);
    XrXirRootFormula formula = {0};
    CHECK(effect_checked_root_formula(&effect_context, roots, 0, &formula) == XR_XIR_OK);
    CHECK(!formula.constant_mask && formula.term_count == 1 &&
        formula.terms[0].kind == XR_XIR_ROOT_TERM_PARAMETER && !formula.terms[0].index);
    xr_compile_resources_free((void *)formula.terms);
    size_t queries_before = attempts;
    uint32_t mask = UINT32_MAX, argument = 0;
    CHECK(effect_checked_root_mask(roots, roots->function[0].root, &argument, 1, &mask) == XR_XIR_OK && !mask);
    argument = XR_XIR_CALLABLE_ROOT_REQUIRED;
    CHECK(effect_checked_root_mask(roots, roots->function[0].root, &argument, 1, &mask) == XR_XIR_OK && mask == argument);
    CHECK(effect_checked_root_mask(roots, roots->function[0].root, NULL, 0, &mask) == XR_XIR_OK &&
        mask == XR_XIR_CALLABLE_ROOT_UNRESOLVED);
    mask = 91;
    CHECK(effect_checked_root_mask(roots, roots->function[0].root, &argument, 0, &mask) == XR_XIR_BAD_STRUCTURE && mask == 91);
    argument = 1024;
    CHECK(effect_checked_root_mask(roots, roots->function[0].root, &argument, 1, &mask) == XR_XIR_BAD_STRUCTURE && mask == 91);
    CHECK(attempts == queries_before);
    EffectCheckCause cause = {0};
    argument = XR_XIR_CALLABLE_ROOT_REQUIRED;
    CHECK(effect_checked_first_cause(roots, roots->function[0].root, &argument, 1, false, &cause) == XR_XIR_OK &&
        cause.function == 0 && cause.witness.cause == XR_XIR_ROOT_CAUSE_PARAMETER && !cause.witness.slot);
    CHECK(effect_checked_first_cause(roots, roots->function[4].root, NULL, 0, false, &cause) == XR_XIR_OK &&
        cause.function == 4 && cause.witness.cause != XR_XIR_ROOT_CAUSE_NONE);
    CHECK(attempts == queries_before);
    effect_checked_roots_free(roots);
    effect_mark_check(mark);
    for (size_t point = 0; point < sites; ++point) {
        roots = NULL;
        attempts = 0;
        injected = false;
        fail_at = point;
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, contracts, NULL, &roots, true, NULL) == XR_XIR_OUT_OF_MEMORY);
        CHECK(injected && !roots);
        fail_at = SIZE_MAX;
        effect_mark_check(mark);
    }
    const uint64_t finite_limits[] = {128, 4096};
    for (size_t i = 0; i < sizeof(finite_limits) / sizeof(*finite_limits); ++i) {
        XrXirCompileContext finite = effect_owner_new((XrCompileResourceLimits){
            XR_COMPILE_MEMORY_FINITE, finite_limits[i], true});
        uint64_t held = effect_stats(&finite).held_bytes;
        roots = NULL;
        CHECK(effect_checked_roots_build(&finite, (XirEffectInput){&module, NULL, NULL}, contracts, NULL, &roots, true, NULL) == XR_XIR_MEMORY_LIMIT && !roots);
        effect_owner_free(&finite, held);
        effect_mark_check(mark);
    }
    roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, contracts, NULL, &roots, true, NULL) == XR_XIR_OK);
    memset(functions, 0xCE, sizeof(functions));
    memset(&callable, 0xCE, sizeof(callable));
    memset(apply, 0xCE, sizeof(apply));
    memset(returned, 0xCE, sizeof(returned));
    CHECK(effect_check_bits(roots, roots->function[4].root)[0] == 1);
    CHECK(!effect_check_evaluate(roots, roots->function[4].root));
    effect_checked_roots_free(roots);
    effect_mark_check(mark);
    printf("direct ROOT equations: captures, returns, %zu allocation failures and detached numeric reads PASS\n", sites);
}

static XrXirStatus effect_term_index_construct(const XrXirCompileContext *context) {
    XrXirType arguments[]={XR_XIR_I64},first_fields[]={XR_XIR_I64},second_fields[]={XR_XIR_STRING};
    XrXirTypeNode seeds[4]={
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=7,.arguments=arguments,.argument_count=1,
            .fields=first_fields,.field_count=1}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=7,.arguments=arguments,.argument_count=1,
            .fields=second_fields,.field_count=1}},
        {.kind=XR_XIR_TYPE_CALLABLE,.flags=XR_XIR_CALLABLE_ROOT_NONE,.result=XR_XIR_I64,.element=XR_XIR_NEVER},
        {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_I64}};
    XrXirTypes types={.nodes=seeds,.count=4};
    EffectTerms owner={.remaining=context};
    XrXirStatus status=effect_terms_seed(&owner,&types);
    if (status!=XR_XIR_OK) goto done;
    memset(seeds,0xCE,sizeof(seeds));arguments[0]=first_fields[0]=second_fields[0]=XR_XIR_UNIT;
    XrXirTypeNode nominal=owner.types.nodes[1];
    XrXirType found=effect_term_intern_raw(&owner,nominal);
    if (owner.status!=XR_XIR_OK) goto done;
    CHECK(found==XR_XIR_CONSTRUCTED_TYPE_BASE);
    CHECK(owner.types.nodes[0].nominal.fields[0]==XR_XIR_I64);
    ++nominal.nominal.declaration;
    XrXirType declaration=effect_term_intern_raw(&owner,nominal);
    if (owner.status!=XR_XIR_OK) goto done;
    XrXirType changed_argument=XR_XIR_U64;
    nominal=owner.types.nodes[0];nominal.nominal.arguments=&changed_argument;
    XrXirType argument=effect_term_intern_raw(&owner,nominal);
    if (owner.status!=XR_XIR_OK) goto done;
    CHECK(declaration!=found && argument!=found && argument!=declaration);
    XrXirType signatures[7];
    for (uint32_t variant=0;variant<7;++variant) {
        XrXirCallableParameter parameter={XR_XIR_CONSTRUCTED_TYPE_BASE+2,XR_PARAM_READ,false};
        XrXirTypeNode signature={.kind=XR_XIR_TYPE_CALLABLE,.flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED,
            .result=XR_XIR_I64,.element=XR_XIR_NEVER,.parameters=&parameter,.parameter_count=1};
        switch (variant) {
        case 1: signature.flags|=XR_XIR_CALLABLE_NO_SUSPEND;break;
        case 2: signature.result=XR_XIR_U64;break;
        case 3: parameter.mode=XR_PARAM_REF;break;
        case 4: parameter.escaping=true;break;
        case 5: signature.element=XR_XIR_ERROR;break;
        case 6: signature.parameter_count=0;signature.parameters=NULL;break;
        default: break;
        }
        signatures[variant]=effect_term_intern_raw(&owner,signature);
        if (owner.status!=XR_XIR_OK) goto done;
        for (uint32_t earlier=0;earlier<variant;++earlier) CHECK(signatures[earlier]!=signatures[variant]);
        XrXirType repeated=effect_term_intern_raw(&owner,signature);
        if (owner.status!=XR_XIR_OK) goto done;
        CHECK(repeated==signatures[variant]);
    }
    XrXirType child=XR_XIR_I64;
    for (uint32_t i=0;i<96;++i) {
        XrXirTypeNode nullable={.kind=XR_XIR_TYPE_NULLABLE,.element=child};
        XrXirType next=effect_term_intern_raw(&owner,nullable);
        if (owner.status!=XR_XIR_OK) goto done;
        XrXirType repeated=effect_term_intern_raw(&owner,nullable);
        if (owner.status!=XR_XIR_OK) goto done;
        CHECK(next!=child && repeated==next);child=next;
    }
    XrXirTypeNode generic={.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_TYPE_PARAMETER_BASE,.parameter_span=1};
    XrXirType source=effect_term_intern_raw(&owner,generic);
    if (owner.status!=XR_XIR_OK) goto done;
    for (uint32_t i=0;i<32;++i) {
        XrXirGeneric substitution_arguments={.arguments=&child,.argument_count=1};XrXirType result=XR_XIR_UNIT;
        status=effect_terms_substitute(&owner,source,&substitution_arguments,&result);
        if (status!=XR_XIR_OK) goto done;
        CHECK(xr_xir_array_element(&owner.types,result)==child);child=result;
        CHECK(!owner.stack_claimed && !owner.cache_count);
    }
    EffectTerms borrowed=owner;EffectMark mark=effect_mark();
    CHECK(effect_terms_retire(context,&borrowed,false)==XR_XIR_OK && effect_terms_scratch_retired(&borrowed));
    effect_mark_check(mark);
    CHECK(owner.intern_index && owner.intern_capacity);
    CHECK(effect_terms_retire(context,&owner,true)==XR_XIR_OK && effect_terms_scratch_retired(&owner));
    owner.remaining=context;
    found=effect_term_intern_raw(&owner,owner.types.nodes[1]);
    if (owner.status!=XR_XIR_OK) goto done;
    CHECK(found==XR_XIR_CONSTRUCTED_TYPE_BASE);
done:
    if (status==XR_XIR_OK) status=owner.status;
    effect_terms_free(&owner);return status;
}

static void effect_term_index_ownership(void) {
    EffectMark mark=effect_mark();attempts=0;
    CHECK(effect_term_index_construct(&effect_context)==XR_XIR_OK);
    size_t sites=attempts;CHECK(sites>0);effect_mark_check(mark);
    for (size_t point=0;point<sites;++point) {
        attempts=0;injected=false;fail_at=point;
        XrXirStatus status=effect_term_index_construct(&effect_context);
        fail_at=SIZE_MAX;
        CHECK(status==XR_XIR_OUT_OF_MEMORY && injected);effect_mark_check(mark);
    }
    XrCompileResourceLimits caps=effect_caps();caps.memory_mode=XR_COMPILE_MEMORY_FINITE;caps.memory_limit=128;
    XrXirCompileContext finite=effect_owner_new(caps);uint64_t held=effect_stats(&finite).held_bytes;
    XrXirTypeNode node={.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_I64};
    EffectTerms owner={.types={.nodes=&node,.count=1},.remaining=&finite};
    CHECK(effect_term_intern_raw(&owner,node)==XR_XIR_UNIT && owner.status==XR_XIR_MEMORY_LIMIT);
    CHECK(owner.types.count==1 && !owner.intern_index && !owner.intern_capacity);
    effect_terms_free(&owner);effect_owner_free(&finite,held);effect_mark_check(mark);
    printf("effect term index: exact shapes, first ordinal, retired scratch and %zu allocation failures PASS\n",sites);
}

static void generic_resource_failures(void) {
    effect_term_index_ownership();
    XrXirArtifact *artifact = root_source("root.xr", XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    const XrXirFunctionEffectContract *contracts = effect_contracts_read(artifact->checked_effects);
    EffectMark mark = effect_mark();
    EffectCheckedRoots *roots = NULL;
    attempts = 0;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){module, xr_xir_compile_artifact_construction(artifact), NULL}, contracts, NULL, &roots, true, NULL) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(roots->functions > roots->templates && roots->terms &&
        effect_terms_scratch_retired(roots->terms));
    effect_checked_roots_free(roots);
    effect_mark_check(mark);
    for (size_t point = 0; point < sites; ++point) {
        roots = NULL;
        attempts = 0;
        injected = false;
        fail_at = point;
        XrXirStatus status = effect_checked_roots_build(&effect_context, (XirEffectInput){module, xr_xir_compile_artifact_construction(artifact), NULL}, contracts, NULL, &roots, true, NULL);
        if (status != XR_XIR_OUT_OF_MEMORY || !injected || roots)
            fprintf(stderr, "generic allocation %zu/%zu status%u injected%d roots%p\n", point, sites,
                status, injected, (void *)roots);
        CHECK(status == XR_XIR_OUT_OF_MEMORY && injected && !roots);
        fail_at = SIZE_MAX;
        effect_mark_check(mark);
    }
    roots = NULL;
    EffectCheckedRoots *interfaces = NULL;
    XrXirCompileContext producer = effect_context;
    CHECK(effect_checked_roots_collect(&producer, (XirEffectInput){module, xr_xir_compile_artifact_construction(artifact), NULL}, contracts, NULL, &interfaces, false, NULL) == XR_XIR_OK);
    CHECK(interfaces->terms && effect_terms_scratch_retired(interfaces->terms));
    memset(&producer, 0xCE, sizeof(producer));
    CHECK(effect_checked_roots_link_take(&effect_context, module, NULL, &interfaces, &roots, true, NULL,NULL) == XR_XIR_OK && !interfaces);
    uint32_t resolved = root_find(module, "instantiateRequirement");
    effect_artifact_free(artifact);
    XrXirRootFormula formula = {0};
    CHECK(effect_checked_root_formula(&effect_context, roots, resolved, &formula) == XR_XIR_OK &&
        !formula.constant_mask && !formula.term_count);
    CHECK(roots->terms->types.interfaces && roots->terms->types.nominals);
    uint32_t mask = UINT32_MAX;
    CHECK(effect_checked_root_mask(roots, roots->function[resolved].root, NULL, 0, &mask) == XR_XIR_OK && !mask);
    effect_checked_roots_free(roots);
    printf("generic numeric binding: %zu allocation failures, retired scratch and producer-dead projection PASS\n", sites);
}

static XrXirStatus root_control_summary_build(const XrXirCompileContext *context,
    const XrXirModule *module, XrCompileRequestControl *control, EffectControlSummary **output) {
    if (!output || *output) return XR_XIR_BAD_STRUCTURE;
    EffectCheckedRoots *roots = NULL;
    XrXirStatus status = effect_checked_roots_build(context, (XirEffectInput){module, NULL, control}, NULL, NULL, &roots, true, NULL);
    if (status == XR_XIR_OK) status = effect_checked_control_project(context, roots, output);
    effect_checked_roots_free(roots);
    return status;
}
static void control_summary_detached(void) {
    EffectMark baseline = effect_mark();
    XrXirInstruction rows[3][2] = {
        {{.op = XR_XIR_CALL, .immediate = 1}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_CALL, .immediate = 2}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_TASK_YIELD}, {.op = XR_XIR_RETURN}}
    };
    XrXirFunction functions[3] = {0};
    for (uint32_t f = 0; f < 3; ++f)
        functions[f] = (XrXirFunction){.name = "f", .name_length = 1, .error_type = XR_XIR_NEVER,
            .instructions = rows[f], .instruction_count = 2};
    XrXirModule module = {.stage = XR_XIR_CHECKED, .functions = functions, .function_count = 3};
    EffectCheckedRoots *interfaces = NULL, *roots = NULL;
    EffectControlSummary *summary = NULL;
    CHECK(effect_checked_roots_collect(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &interfaces, false, NULL) == XR_XIR_OK);
    memset(rows, 0xCE, sizeof(rows));
    for (uint32_t f = 0; f < 3; ++f) {
        functions[f].instructions = NULL;
        functions[f].instruction_count = UINT32_MAX;
    }
    CHECK(effect_checked_roots_link_take(&effect_context, &module, NULL, &interfaces, &roots, true, NULL,NULL) == XR_XIR_OK);
    CHECK(effect_checked_control_project(&effect_context, roots, &summary) == XR_XIR_OK);
    effect_checked_roots_free(roots);
    const EffectControlRow *control_rows = effect_control_rows(summary);
    CHECK(control_rows[0].facts.suspend == XR_XIR_EFFECT_MAY && control_rows[0].witness.callee == 1);
    CHECK(control_rows[0].witness.distance == 2 && control_rows[1].witness.callee == 2);
    CHECK(control_rows[2].witness.cause == XR_XIR_EFFECT_CAUSE_SUSPEND);
    xr_compile_resources_free(summary);
    effect_mark_check(baseline);
    puts("numeric control projections close without bodies and own detached values PASS");
}
#include "xir_module_borrow_cases.h"
#include "xir_effect_module_order_cases.h"

/* The deferred alias closes a cycle. Two paths name instruction 64 and
 * the unreachable pending call must not contribute instruction 1. */
static void deferred_formula_projection(void) {
    enum { P = 66, N = 65, VALUES = P + N, ROOT = 2 * VALUES + 1, SIZE = ROOT + 2 };
    EffectMark mark = effect_mark();
    EffectCheckNode nodes[SIZE] = {0};
    uint64_t bits[SIZE * 8] = {0};
    EffectCheckFunction row = {.parameters=P, .values=VALUES, .contents=VALUES, .root=ROOT,
        .result_contents=ROOT-1, .result=ROOT+1, .last=SIZE-1, .pending_count=3,
        .bits=bits, .stride=effect_equation_stride(P)};
    CHECK(row.stride <= 8);
    EffectCheckCall calls[] = {
        {.target=0, .instruction=64, .protocol=2, .next=1},
        {.target=0, .instruction=0, .protocol=EFFECT_CALL_MAIN_SPAWN, .next=UINT32_MAX}
    };
    EffectCheckAlias aliases[] = {
        {.source=0, .root=true, .next=UINT32_MAX},
        {.source=ROOT, .root=true, .next=UINT32_MAX}
    };
    EffectCheckPending pending[] = {
        {.node=0, .result=UINT32_MAX, .kind=EFFECT_CHECK_REQUIREMENT, .instruction=64},
        {.node=1, .result=0, .kind=EFFECT_CHECK_REQUIREMENT, .instruction=63},
        {.node=1, .result=UINT32_MAX, .kind=EFFECT_CHECK_REQUIREMENT, .instruction=1}
    };
    EffectCheckedRoots roots = {.resources=effect_context.resources, .function=&row, .node=nodes,
        .functions=1, .nodes=SIZE, .calls=2, .call=calls, .aliases=2, .alias=aliases,
        .pending=pending, .pending_count=3};
    nodes[ROOT] = (EffectCheckNode){.calls=0, .aliases=0, .deferred=true};
    nodes[0] = (EffectCheckNode){.calls=UINT32_MAX, .aliases=1, .deferred=true};
    const uint32_t parameters[] = {0, 60, 61, P-1, P+1, P*2-1};
    uint64_t *mask = effect_check_bits(&roots, ROOT);
    mask[0] = EFFECT_ROOT_PINNED;
    for (size_t i = 0; i < sizeof(parameters)/sizeof(*parameters); ++i) {
        uint32_t bit = EFFECT_ROOT_FACTS + parameters[i];
        mask[bit / 64] |= UINT64_C(1) << (bit % 64);
    }
    const XrXirRootTerm expected[] = {
        {XR_XIR_ROOT_TERM_PARAMETER, 0}, {XR_XIR_ROOT_TERM_PARAMETER, 60},
        {XR_XIR_ROOT_TERM_PARAMETER, 61}, {XR_XIR_ROOT_TERM_PARAMETER, P-1},
        {XR_XIR_ROOT_TERM_CONTEXT_CALL, 0}, {XR_XIR_ROOT_TERM_CONTEXT_CALL, 63},
        {XR_XIR_ROOT_TERM_CONTEXT_CALL, 64}, {XR_XIR_ROOT_TERM_CELL_PARAMETER, 1},
        {XR_XIR_ROOT_TERM_CELL_PARAMETER, P-1}
    };
    XrXirRootFormula formula = {0};
    attempts = 0;
    CHECK(effect_checked_root_formula(&effect_context, &roots, 0, &formula) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(formula.constant_mask == XR_XIR_CALLABLE_ROOT_PINNED &&
        formula.term_count == sizeof(expected)/sizeof(*expected));
    for (uint32_t i = 0; i < formula.term_count; ++i)
        CHECK(formula.terms[i].kind == expected[i].kind && formula.terms[i].index == expected[i].index);
    xr_compile_resources_free((void *)formula.terms);
    effect_mark_check(mark);
    for (size_t site = 0; site < sites; ++site) {
        formula = (XrXirRootFormula){0};
        attempts = 0; fail_at = site; injected = false;
        CHECK(effect_checked_root_formula(&effect_context, &roots, 0, &formula) == XR_XIR_OUT_OF_MEMORY);
        CHECK(injected && !formula.terms && !formula.term_count && !formula.constant_mask);
        fail_at = SIZE_MAX;
        effect_mark_check(mark);
    }
    fprintf(stderr, "deferred formula: %zu allocations\n", sites);
    CHECK(sites <= 3);
    /* One unknown target cannot erase the other ordered requirements. */
    calls[1].protocol = 0;
    CHECK(effect_checked_root_formula(&effect_context, &roots, 0, &formula) == XR_XIR_OK);
    CHECK(formula.constant_mask == (XR_XIR_CALLABLE_ROOT_PINNED | XR_XIR_CALLABLE_ROOT_UNRESOLVED));
    CHECK(formula.term_count == sizeof(expected)/sizeof(*expected) - 1);
    for (uint32_t i = 0; i < formula.term_count; ++i) {
        XrXirRootTerm term = expected[i + (i >= 4)];
        CHECK(formula.terms[i].kind == term.kind && formula.terms[i].index == term.index);
    }
    xr_compile_resources_free((void *)formula.terms);
    formula = (XrXirRootFormula){0};
    /* Contents cannot cross this boundary. Neither contents nor invalid
     * padding may allocate scratch storage or publish a partial formula. */
    attempts = 0;
    uint32_t bit = EFFECT_ROOT_FACTS + 2*P;
    mask[bit / 64] |= UINT64_C(1) << (bit % 64);
    CHECK(effect_checked_root_formula(&effect_context, &roots, 0, &formula) == XR_XIR_UNRESOLVED);
    mask[bit / 64] &= ~(UINT64_C(1) << (bit % 64));
    bit = EFFECT_ROOT_FACTS + 3*P;
    mask[bit / 64] |= UINT64_C(1) << (bit % 64);
    CHECK(effect_checked_root_formula(&effect_context, &roots, 0, &formula) == XR_XIR_BAD_STRUCTURE);
    CHECK(!attempts && !formula.terms && !formula.term_count && !formula.constant_mask);
    effect_mark_check(mark);
}
#include "xir_effect_call_schedule_cases.h"
#include "xir_effect_component_cases.h"
#include "xir_module_effect_export_cases.h"
static void module_interface_lifetime(void) {
    module_borrow_owner_cases();
    uint32_t imported = 1;
    XrXirSourceModule modules[2] = {
        {.name = "entry", .name_length = 5, .dependencies = &imported, .dependency_count = 1, .initializer = 2},
        {.name = "dependency", .name_length = 10, .initializer = 3}
    };
    XrXirFunctionIdentity identities[4] = {{.module = 0}, {.module = 1}, {.module = 0}, {.module = 1}};
    XrXirSlot slot = {.type = XR_XIR_I64, .module = 1, .mutable = true};
    XrXirDeclarations declarations = {.modules = modules, .module_count = 2,
        .functions = identities, .slots = &slot, .slot_count = 1};
    XrXirType scalar_argument = XR_XIR_I64;
    XrXirGeneric generics[4] = {{.arguments = &scalar_argument, .argument_count = 1}, {.parameter_count = 1}};
    const XrXirInstruction original[4][2] = {
        {{.op = XR_XIR_CALL, .immediate = 1, .type_arguments = {0, 1}}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_PLACE_INIT}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_RETURN}}, {{.op = XR_XIR_RETURN}}
    };
    XrXirInstruction rows[4][2];
    XrXirFunction functions[4] = {0};
    XrXirModule module = {.stage = XR_XIR_CHECKED, .linkage_kind = XR_XIR_PROGRAM,
        .functions = functions, .function_count = 4, .declarations = &declarations, .generics = generics};
    EffectMark baseline = effect_mark();
    size_t sites = 0;
    for (size_t point = 0; point <= sites; ++point) {
        memcpy(rows, original, sizeof(rows));
        for (uint32_t f = 0; f < 4; ++f)
            functions[f] = (XrXirFunction){.name = "f", .name_length = 1, .instructions = rows[f],
                .instruction_count = f < 2 ? 2 : 1, .error_type = XR_XIR_NEVER};
        EffectCheckedRoots *interfaces = NULL, *roots = NULL;
        XrXirCompileContext producer = effect_context;
        CHECK(effect_checked_roots_collect(&producer, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &interfaces, false, NULL) == XR_XIR_OK);
        CHECK(interfaces->terms && effect_terms_scratch_retired(interfaces->terms));
        memset(&producer, 0xCE, sizeof(producer));
        CHECK(interfaces->modules == 2 && interfaces->module_offsets[1] == 2 &&
            !effect_check_bits(interfaces, interfaces->function[0].root)[0]);
        CHECK(interfaces->module_offsets[0] == 0 && interfaces->module_offsets[2] == 4 &&
            !interfaces->module_functions);
        EffectCheckedRoots *occupied = interfaces;
        size_t prior = attempts;
        CHECK(effect_checked_roots_link_take(&effect_context, &module, NULL, &interfaces, &occupied, true, NULL,NULL) == XR_XIR_BAD_STRUCTURE);
        CHECK(interfaces == occupied && attempts == prior);
        memset(rows, 0xCE, sizeof(rows));
        for (uint32_t f = 0; f < 4; ++f) {
            functions[f].instructions = NULL;
            functions[f].instruction_count = UINT32_MAX;
        }
        attempts = 0;
        if (point) { injected = false; fail_at = point - 1; }
        XrXirStatus status = effect_checked_roots_link_take(&effect_context, &module, NULL, &interfaces, &roots, true, NULL,NULL);
        CHECK(!interfaces);
        if (point) {
            CHECK(status == XR_XIR_OUT_OF_MEMORY && injected && !roots);
            fail_at = SIZE_MAX;
        } else {
            CHECK(status == XR_XIR_OK && roots);
            sites = attempts;
            memset(functions, 0xCE, sizeof(functions));
            CHECK(roots->functions > roots->templates);
            const uint32_t order[] = {0, 2, 1, 3, 4};
            CHECK(roots->functions == 5 && roots->module_offsets[0] == 0 &&
                roots->module_offsets[1] == 2 && roots->module_offsets[2] == 5 &&
                roots->module_functions && !memcmp(roots->module_functions, order, sizeof(order)));
            const uint32_t *directory = roots->module_functions;
            EffectCheckBuild close = {.memory=&effect_context, .roots=roots};
            CHECK(effect_check_close(&close) == XR_XIR_OK && roots->module_functions == directory &&
                !memcmp(directory, order, sizeof(order)));
            CHECK(roots->node[roots->function[0].root].access_denied == EFFECT_ACCESS_UNKNOWN);
            effect_refinement_reset(roots);
            CHECK(effect_check_close(&close) == XR_XIR_OK && roots->module_functions == directory &&
                !memcmp(directory, order, sizeof(order)));
            module_components_precede(roots, 1, 0);
            uint32_t entry = roots->function[0].root;
            CHECK(roots->node[entry].calls < roots->calls);
            uint32_t selected = roots->call[roots->node[entry].calls].target;
            CHECK(selected != roots->function[1].root && module_dependency_count(roots, selected, entry) == 1);
            CHECK(module_dependency_count(roots, roots->function[1].root, entry) == 0);
            uint32_t mask = 0;
            CHECK(effect_checked_root_mask(roots, roots->function[0].root, NULL, 0, &mask) == XR_XIR_OK &&
                mask == XR_XIR_CALLABLE_ROOT_REQUIRED);
            CHECK(roots->node[roots->function[0].root].access_denied &&
                roots->node[roots->function[1].root].access_denied);
            CHECK(!roots->node[roots->function[2].root].access_denied &&
                !roots->node[roots->function[3].root].access_denied);
            effect_checked_roots_free(roots);
        }
        effect_mark_check(baseline);
    }
    printf("module interfaces: body-free cross-module closure, %zu consumed-owner failures and detached reads PASS\n", sites);
}

static XrXirStatus execution_value_oracle(void *context, const XirExecutionSite *site) {
    uint32_t *count = context;
    CHECK(site->protocol == 1 && site->declaration == 1);
    CHECK(site->environment == XIR_EXECUTION_CURRENT_ENVIRONMENT);
    ++*count;
    return XR_XIR_OK;
}

typedef struct ExecutionFormalProbe {
    EffectCheckedRoots *roots;
    uint32_t count;
} ExecutionFormalProbe;
static XrXirStatus execution_formal_oracle(void *context, const XirExecutionSite *site) {
    ExecutionFormalProbe *probe = context;
    CHECK(site->kind == XIR_EXECUTION_FORMAL && site->declaration == 0 && site->receiver_value == 0);
    XirExecutionArgument argument = {0};
    CHECK(xir_execution_argument(probe->roots, site, 0, &argument) == XR_XIR_OK);
    CHECK(argument.function == 0 && argument.value == 0 && !argument.escaping && !argument.cell);
    CHECK(argument.type == XR_XIR_CONSTRUCTED_TYPE_BASE && argument.environment == XIR_EXECUTION_CURRENT_ENVIRONMENT);
    ++probe->count;
    return XR_XIR_OK;
}

/* An indirect call needs one edge from its receiver. A callback passed on to
 * that receiver or to an abstract requirement needs its own suspension edge. */
static void suspension_call_edges(void) {
    enum { SIMPLE, NESTED, REQUIREMENT };
    static const struct {
        unsigned kind, flags;
        bool waits;
    } cases[] = {
        {SIMPLE, XR_XIR_CALLABLE_ROOT_UNRESOLVED, false},
        {NESTED, XR_XIR_CALLABLE_ROOT_UNRESOLVED, true},
        {REQUIREMENT, XR_XIR_CALLABLE_ROOT_NONE, true},
        {REQUIREMENT, XR_XIR_CALLABLE_ROOT_NONE | XR_XIR_CALLABLE_NO_SUSPEND, false},
        {REQUIREMENT, XR_XIR_CALLABLE_ROOT_UNRESOLVED, false},
        {REQUIREMENT, XR_XIR_CALLABLE_ROOT_UNRESOLVED | XR_XIR_CALLABLE_NO_SUSPEND, true}
    };
    EffectMark baseline = effect_mark();
    bool unique = true;
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        bool requirement = cases[i].kind == REQUIREMENT, nested = cases[i].kind == NESTED;
        XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE, higher = XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
        XrXirCallableParameter callback = {.type = fn};
        XrXirTypeNode nodes[] = {
            {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
                .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
            {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
                .flags = cases[i].flags, .parameters = &callback, .parameter_count = 1}
        };
        XrXirInterfaceMethod method = {{"apply", 5}, higher, 0, 0, NULL};
        XrXirInterfaceDeclaration interface = {{"a", 1}, {"Apply", 5}, 1, NULL, 0, NULL, 0, &method, 1};
        XrXirInterfaceTable table = {&interface, 1};
        XrXirTypes types = {.nodes = nodes, .count = 2, .interfaces = requirement ? &table : NULL};
        XrXirInterfaceApplication application = {0, NULL, 0};
        XrXirConstraint constraint = {0, &application, 1};
        XrXirGeneric generics[2] = {{.constraints = &constraint, .parameter_count = 1}};
        XrXirType receiver = requirement ? (XrXirType)XR_XIR_TYPE_PARAMETER_BASE : nested ? higher : fn;
        uint32_t operands[] = {0, 1, 1};
        XrXirInstruction caller[] = {
            {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 1},
            {.op = requirement ? XR_XIR_CALL_REQUIREMENT : XR_XIR_CALL_INDIRECT,
                .args = {requirement ? 0u : 1u, requirement ? 2u : nested ? 1u : 0u}},
            {.op = XR_XIR_RETURN}
        };
        XrXirInstruction body[] = {{.op = XR_XIR_TASK_YIELD}, {.op = XR_XIR_RETURN}};
        XrXirBlock block = {.count = 3};
        XrXirFunction functions[] = {
            {.parameters = &receiver, .parameter_count = 1, .error_type = XR_XIR_NEVER,
                .instructions = caller, .instruction_count = 3, .operands = operands, .operand_count = 3,
                .blocks = &block, .block_count = 1},
            {.error_type = XR_XIR_NEVER, .instructions = cases[i].waits ? body : body + 1,
                .instruction_count = cases[i].waits ? 2u : 1u}
        };
        XrXirModule module = {.stage = XR_XIR_CHECKED, .types = &types, .functions = functions,
            .function_count = 2, .generics = requirement ? generics : NULL};
        EffectCheckedRoots *roots = NULL;
        XirEffectInput input = {&module, NULL, NULL};
        CHECK(effect_checked_roots_build(&effect_context, input, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
        CHECK(roots->pending_count == 1 && !roots->pending[0].linked);
        uint32_t root = roots->function[0].root, first = roots->function[0].first;
        uint32_t receivers = 0, callbacks = 0, combined = 0;
        for (uint32_t a = roots->node[root].aliases; a != UINT32_MAX; a = roots->alias[a].next) {
            EffectCheckAlias edge = roots->alias[a];
            if (edge.instruction != 1 || !edge.suspension) continue;
            receivers += edge.source == first;
            callbacks += edge.source == first + 1;
            combined += edge.source == first && edge.root && (edge.module_transfer & EFFECT_MODULE_TRANSFER_EXECUTE);
        }
        if (!requirement) {
            uint32_t dependencies = module_dependency_count(roots, first, root);
            if (dependencies != 1) {
                fprintf(stderr, "suspension case %zu has %u receiver dependencies\n", i, dependencies);
                unique = false;
            }
        }
        CHECK(combined == (cases[i].kind == SIMPLE ? 1u : 0u));
        uint8_t seed = requirement && !(cases[i].flags & XR_XIR_CALLABLE_NO_SUSPEND);
        CHECK(roots->node[root].suspend_seed == seed);
        CHECK(effect_check_suspend_bits(roots, root)[0] == (uint64_t)(seed | (requirement ? 0 : 4) |
            (cases[i].waits ? 2 : 0)));
        if (receivers != (requirement ? 0u : 1u) || callbacks != (nested || requirement ? 1u : 0u)) {
            fprintf(stderr, "suspension case %zu receiver %u callback %u aliases %u dependencies %u\n",
                i, receivers, callbacks, roots->aliases, roots->dependencies);
            unique = false;
        }
        if (!requirement) {
            /* An unwind-only invocation no longer contributes a wait. It
             * must still propagate the receiver's package dispatch witness. */
            roots->node[first + functions[0].parameter_count + 1].unwinding = true;
            roots->node[first].package_dispatch_seed = 1;
            effect_suspend_reset(roots);
            CHECK(module_search_close(&effect_context, roots, NULL) == XR_XIR_OK);
            CHECK(roots->node[root].package_dispatch == 1);
            CHECK(!(effect_check_suspend_bits(roots, root)[0] & 2u));
        }
        effect_checked_roots_free(roots);
        roots = NULL;
        /* Even an already linked receiver must reject an extra argument. */
        caller[1].args[1] = requirement ? 1u : nested ? 2u : 1u;
        XrXirDiagnostic location = {0};
        CHECK(effect_checked_roots_build(&effect_context, input, NULL, NULL, &roots, true, &location) == XR_XIR_BAD_TYPE);
        CHECK(!roots);
        if (requirement && !(cases[i].flags & XR_XIR_CALLABLE_ROOT_UNRESOLVED))
            CHECK(location.status == XR_XIR_BAD_TYPE && !location.function && !location.block && location.instruction == 1);
        effect_mark_check(baseline);
    }
    CHECK(unique);
}

static void suspension_parameter_equations(void) {
    EffectMark baseline = effect_mark();
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE, cell = XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_CELL, .element = XR_XIR_CONSTRUCTED_TYPE_BASE}
    };
    XrXirTypes types = {.nodes = nodes, .count = 2};
    XrXirType parameter[] = {fn};
    uint32_t argument[] = {0};
    uint32_t escaping = 0;
    XrXirInstruction rows[17][5] = {0};
    XrXirFunction functions[17] = {0};
    for (uint32_t f = 0; f < 17; ++f) {
        rows[f][0] = (XrXirInstruction){.op = XR_XIR_RETURN};
        functions[f] = (XrXirFunction){.name = "f", .name_length = 1, .error_type = XR_XIR_NEVER,
            .instructions = rows[f], .instruction_count = 1, .operands = argument, .operand_count = 1};
    }
    const uint32_t parameters[] = {0, 6, 10, 13, 14};
    for (uint32_t p = 0; p < sizeof(parameters) / sizeof(*parameters); ++p) {
        functions[parameters[p]].parameters = parameter;
        functions[parameters[p]].parameter_count = 1;
    }
    rows[2][0] = (XrXirInstruction){.op = XR_XIR_TASK_YIELD};
    rows[2][1] = (XrXirInstruction){.op = XR_XIR_RETURN};
    functions[2].instruction_count = 2;
    const uint32_t callers[] = {3, 4, 7, 11, 12, 15, 16};
    const uint32_t targets[] = {0, 0, 6, 10, 10, 13, 13};
    for (uint32_t c = 0; c < sizeof(callers) / sizeof(*callers); ++c) {
        uint32_t f = callers[c];
        rows[f][0] = (XrXirInstruction){.op = XR_XIR_FUNCTION_REF, .type = fn,
            .immediate = f == 4 || f == 12 || f == 16 ? 2 : 1};
        rows[f][1] = (XrXirInstruction){.op = XR_XIR_CALL, .args = {0, 1}, .immediate = targets[c]};
        rows[f][2] = (XrXirInstruction){.op = XR_XIR_RETURN};
        functions[f].instruction_count = 3;
    }
    rows[5][0] = (XrXirInstruction){.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 2};
    rows[5][1] = (XrXirInstruction){.op = XR_XIR_RETURN};
    functions[5].instruction_count = 2;
    functions[6].escaping_parameter_count = 1;
    functions[6].escaping_parameters = &escaping;
    rows[6][0] = (XrXirInstruction){.op = XR_XIR_CALL_INDIRECT};
    rows[6][1] = (XrXirInstruction){.op = XR_XIR_RETURN};
    functions[6].instruction_count = 2;
    functions[8].result = fn;
    rows[8][0] = (XrXirInstruction){.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 1};
    rows[8][1] = (XrXirInstruction){.op = XR_XIR_FUNCTION_WEAKEN, .type = fn};
    rows[8][2] = (XrXirInstruction){.op = XR_XIR_RETURN, .args = {1}};
    functions[8].instruction_count = 3;
    rows[9][0] = (XrXirInstruction){.op = XR_XIR_CALL_DEFAULT, .type = fn, .targets = {0, 0}};
    rows[9][1] = (XrXirInstruction){.op = XR_XIR_CALL, .args = {0, 1}, .immediate = 0};
    rows[9][2] = (XrXirInstruction){.op = XR_XIR_RETURN};
    functions[9].instruction_count = 3;
    rows[10][0] = (XrXirInstruction){.op = XR_XIR_LOCAL_NEW, .type = fn};
    rows[10][1] = (XrXirInstruction){.op = XR_XIR_PLACE_BORROW, .type = cell, .args = {1}};
    rows[10][2] = (XrXirInstruction){.op = XR_XIR_PLACE_READ, .type = fn, .args = {2}};
    rows[10][3] = (XrXirInstruction){.op = XR_XIR_CALL_INDIRECT, .immediate = 3};
    rows[10][4] = (XrXirInstruction){.op = XR_XIR_RETURN};
    functions[10].instruction_count = 5;
    for (uint32_t f = 13; f < 15; ++f) {
        rows[f][0] = (XrXirInstruction){.op = XR_XIR_CALL, .args = {0, 1}, .immediate = f == 13 ? 14 : 13};
        rows[f][1] = (XrXirInstruction){.op = XR_XIR_RETURN};
        functions[f].instruction_count = 2;
    }
    XrXirDefaultBinding binding = {.owner_kind = XR_XIR_DEFAULT_PARAMETER, .owner = 0, .ordinal = 0, .function = 8};
    XrXirDefaultTable defaults = {.records = &binding, .count = 1};
    XrXirModule module = {.stage = XR_XIR_CHECKED, .types = &types, .functions = functions,
        .function_count = 17, .defaults = &defaults};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    CHECK(effect_check_suspend_bits(roots, roots->function[0].root)[0] == 4);
    CHECK(effect_checked_suspend_mask(roots, roots->function[0].root) == 1);
    const uint8_t expected[] = {1, 0, 2, 0, 2, 0, 1, 1, 0, 0, 1, 0, 2, 1, 1, 0, 2};
    for (uint32_t f = 0; f < 17; ++f)
        CHECK(effect_checked_suspend_mask(roots, roots->function[f].root) == expected[f]);
    CHECK(effect_check_suspend_bits(roots, roots->function[13].root)[0] == 4);
    CHECK(effect_check_suspend_bits(roots, roots->function[14].root)[0] == 4);
    uint32_t captures = 0;
    bool complete = false;
    CHECK(xir_execution_visit_value_captures(roots, 3, 0,
        execution_value_oracle, &captures, &complete) == XR_XIR_OK && complete && captures == 1);
    captures = 0; complete = true;
    XirExecutionValue formal = {0, 0, XIR_EXECUTION_CURRENT_ENVIRONMENT};
    CHECK(xir_execution_visit_value_captures_in(roots, &formal,
        execution_value_oracle, &captures, &complete, NULL) == XR_XIR_OK && !complete && !captures);
    ExecutionFormalProbe probe = {roots, 0};
    uint32_t before_calls = roots->calls, remainder = UINT32_MAX;
    CHECK(xir_execution_visit_value_environment_in(roots, &formal, execution_formal_oracle,
        &probe, &complete, &remainder) == XR_XIR_OK && complete && !remainder && probe.count == 1);
    CHECK(roots->calls == before_calls);
    for (uint32_t p = 0; p < roots->pending_count; ++p) {
        if (roots->pending[p].function != 6) continue;
        XirExecutionSite site = {0};
        CHECK(xir_execution_site(roots, XIR_EXECUTION_PENDING, p, &site) == XR_XIR_OK);
        uint32_t site_remainder = 0;
        CHECK(xir_execution_resolve_site(roots, &site, XIR_EXECUTION_CURRENT_ENVIRONMENT,
            execution_value_oracle, &captures, &complete, &site_remainder) == XR_XIR_OK);
        CHECK(!complete && !captures && (site_remainder & XIR_EXECUTION_REMAINDER_PARAMETER));
    }
    memset(rows, 0xCE, sizeof(rows));
    memset(functions, 0xCE, sizeof(functions));
    CHECK(effect_checked_suspend_mask(roots, roots->function[4].root) == 2);
    CHECK(!effect_check_evaluate(roots, roots->function[4].root));
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
    puts("suspension formulas preserve callback substitution, aliases, latent values, defaults and recursive bounds PASS");
}

static bool iterator_plan_local_wait(const void *context, uint32_t function, uint32_t instruction) {
    const XrXirModule *module = context;
    XrXirOp op = module->functions[function].instructions[instruction].op;
    CHECK(op != XR_XIR_GENERATOR_YIELD && !xr_xir_op_advances_iterator(op));
    return op == XR_XIR_TASK_YIELD;
}

/* Every producer takes each iterator twice. The final body shares a type
 * with the first and supplies the only real wait. Its cleanup follows it. */
static void iterator_plan_owners(void) {
    EffectMark baseline = effect_mark();
    const XrXirType elements[] = {XR_XIR_I8, XR_XIR_I16, XR_XIR_I32, XR_XIR_I64,
        XR_XIR_U8, XR_XIR_U16, XR_XIR_U32, XR_XIR_U64, XR_XIR_BOOL, XR_XIR_STRING};
    enum { WIDTH = sizeof(elements) / sizeof(elements[0]) };
    XrXirTypeNode nodes[WIDTH] = {0};
    XrXirTypes types = {.nodes=nodes, .count=WIDTH};
    XrXirType input[WIDTH];
    XrXirInstruction pulls[2 * WIDTH + 1] = {{.op=XR_XIR_GENERATOR_YIELD}};
    XrXirInstruction slow[] = {{.op=XR_XIR_TASK_YIELD}, {.op=XR_XIR_CLEANUP_ENTER}};
    XrXirFunction functions[WIDTH + 1] = {0};
    XrXirFunctionIdentity identities[WIDTH + 1] = {0};
    uint32_t selected[WIDTH + 1] = {WIDTH};
    for (uint32_t i = 0; i < WIDTH; ++i) {
        selected[i + 1] = i;
        identities[i].promises = XR_XIR_FUNCTION_GENERATOR;
        nodes[i] = (XrXirTypeNode){.kind=XR_XIR_TYPE_ITERATOR, .element=elements[i], .result=XR_XIR_NEVER};
        input[i] = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + i);
        pulls[i + 1] = pulls[i + WIDTH + 1] = (XrXirInstruction){.op=XR_XIR_ITERATOR_NEXT, .args={i}};
        functions[i] = (XrXirFunction){.result=input[i], .parameters=input,
            .parameter_count=WIDTH, .instructions=pulls, .instruction_count=2 * WIDTH + 1};
    }
    identities[WIDTH].promises = XR_XIR_FUNCTION_GENERATOR;
    functions[WIDTH] = (XrXirFunction){.result=input[0], .instructions=slow, .instruction_count=2};
    XrXirDeclarations declarations = {.functions=identities};
    XrXirArtifact artifact = {.context=effect_context, .module={.stage=XR_XIR_CHECKED, .types=&types,
        .functions=functions, .function_count=WIDTH + 1, .declarations=&declarations}};
    XirIteratorPlan plan = {0};
    CHECK(xir_effects_iterator_waits(&artifact, &plan, 0, 1));
    CHECK(xir_effects_iterator_plan(&artifact, NULL, 0, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_OK);
    CHECK(plan.complete && !plan.waits && !plan.cleanups && plan.type_count == WIDTH);
    CHECK(!xir_effects_iterator_waits(&artifact, &plan, 0, 1));
    effect_mark_check(baseline);
    plan = (XirIteratorPlan){0};
    uint32_t invalid[] = {WIDTH + 1, 0};
    CHECK(xir_effects_iterator_plan(&artifact, invalid, 2, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_BAD_STRUCTURE);
    CHECK(!plan.waits && !plan.type_count && !plan.complete && !plan.cleanups);
    effect_mark_check(baseline);
    attempts = 0;
    CHECK(xir_effects_iterator_plan(&artifact, selected + 1, WIDTH, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_OK);
    CHECK(attempts == 1); /* The result bitmap suffices without a physical wait. */
    CHECK(plan.complete && !plan.cleanups);
    CHECK(xir_effects_iterator_waits(&artifact, &plan, artifact.module.function_count, 0));
    CHECK(xir_effects_iterator_waits(&artifact, &plan, 0, functions[0].instruction_count));
    CHECK(xir_effects_iterator_waits(&artifact, &plan, 0, 0));
    for (uint32_t f = 0; f < WIDTH; ++f) CHECK(!xir_effects_iterator_waits(&artifact, &plan, f, f + 1));
    CHECK(xir_effects_iterator_plan(&artifact, selected, WIDTH + 1, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_BAD_STRUCTURE);
    CHECK(!xir_effects_iterator_waits(&artifact, &plan, 0, 1));
    xr_compile_resources_free(plan.waits);
    effect_mark_check(baseline);
    plan = (XirIteratorPlan){0};
    input[0] = XR_XIR_I64;
    CHECK(xir_effects_iterator_plan(&artifact, selected + 1, WIDTH, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_BAD_TYPE);
    CHECK(!plan.waits && !plan.type_count && !plan.complete && !plan.cleanups);
    input[0] = functions[0].result;
    effect_mark_check(baseline);
    CHECK(xir_effects_iterator_plan(&artifact, selected, WIDTH + 1, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_OK);
    CHECK(plan.complete && plan.cleanups);
    for (uint32_t f = 0; f < WIDTH; ++f) CHECK(xir_effects_iterator_waits(&artifact, &plan, f, f + 1));
    xr_compile_resources_free(plan.waits);
    effect_mark_check(baseline);
    plan = (XirIteratorPlan){0};
    /* Keep the dense cycle but leave only one pull of the waiting type,
     * at the end of the last unresolved body. Its callers need the queue. */
    pulls[1].args[0] = pulls[WIDTH + 1].args[0] = 1;
    XrXirInstruction last[2 * WIDTH + 1];
    memcpy(last, pulls, sizeof(last));
    last[2 * WIDTH].args[0] = 0;
    functions[1].instructions = last;
    attempts = 0; injected = false;
    CHECK(xir_effects_iterator_plan(&artifact, selected, WIDTH + 1, iterator_plan_local_wait,
        &artifact.module, &plan) == XR_XIR_OK);
    size_t sites = attempts;
    CHECK(sites > 1 && plan.complete && plan.cleanups);
    for (uint32_t f = 0; f < WIDTH; ++f) CHECK(xir_effects_iterator_waits(&artifact, &plan, f, f + 1));
    xr_compile_resources_free(plan.waits);
    effect_mark_check(baseline);
    for (size_t site = 0; site < sites; ++site) {
        plan = (XirIteratorPlan){0};
        attempts = 0; injected = false; fail_at = site;
        XrXirStatus status = xir_effects_iterator_plan(&artifact, selected, WIDTH + 1, iterator_plan_local_wait,
            &artifact.module, &plan);
        fail_at = SIZE_MAX;
        CHECK(injected && status == XR_XIR_OUT_OF_MEMORY);
        CHECK(!plan.waits && !plan.type_count && !plan.complete && !plan.cleanups);
        effect_mark_check(baseline);
    }
    printf("iterator waits: selected cycle, cleanup and %zu allocation failures PASS\n", sites);
}

/* Reverse the actuals so that confusing a formal, its contents, and its
 * argument cannot give the same cause on either side of a word boundary. */
static void suspension_wide_terms(void) {
    EffectMark baseline = effect_mark();
    enum { WIDTH = 129 };
    XrXirType parameters[WIDTH];
    for (uint32_t p = 0; p < WIDTH; ++p) parameters[p] = XR_XIR_I64;
    XrXirTypes types = {0};
    XrXirFunction functions[2] = {0};
    for (uint32_t f = 0; f < 2; ++f) functions[f] = (XrXirFunction){
        .parameters=parameters, .parameter_count=WIDTH, .error_type=XR_XIR_NEVER};
    XrXirModule module = {.functions=functions, .function_count=2, .types=&types};
    EffectCheckBuild build = {.memory=&effect_context, .module=&module};
    CHECK(effect_check_allocate(&build) == XR_XIR_OK);
    EffectCheckedRoots *roots = build.roots;
    const EffectCheckFunction *caller = &roots->function[0], *callee = &roots->function[1];
    for (uint32_t p = 0; p < WIDTH; ++p)
        CHECK(effect_check_argument(&build, caller->first + (WIDTH - 1 - p)));
    EffectCheckCall call = {.target=callee->root, .count=WIDTH};
    /* The three permission runs use this same permutation. Vary only a
     * closed input, so no constant or other term can conceal a lost bit. */
    uint64_t *terms = effect_check_bits(roots, call.target);
    for (uint32_t t = 0; t < WIDTH * 3; ++t) {
        uint32_t bit = t + EFFECT_ROOT_FACTS, p = t % WIDTH;
        uint32_t actual = (t < WIDTH * 2 ? caller->first : caller->contents) + (WIDTH - 1 - p);
        terms[bit / 64] = UINT64_C(1) << (bit % 64);
        uint8_t bound = (uint8_t)(1u << (t % EFFECT_ROOT_FACTS)), closed = 0;
        roots->node[actual].closed = bound;
        call.fixed_effects = true;
        CHECK(!effect_check_apply(roots, caller->root, &call, &closed) && !closed);
        call.fixed_effects = false;
        CHECK(!effect_check_apply(roots, caller->root, &call, &closed) && closed == bound);
        roots->node[actual].closed = 0;
        terms[bit / 64] = 0;
    }
    uint64_t *bits = effect_check_suspend_bits(roots, call.target);
    EffectCallCause cause = {0};
    for (uint32_t t = 0; t < WIDTH * 2; ++t) {
        uint32_t p = t % WIDTH;
        uint32_t formal = (t < WIDTH ? callee->first : callee->contents) + p;
        uint32_t actual = (t < WIDTH ? caller->first : caller->contents) + (WIDTH - 1 - p);
        bits[(t + 2) / 64] |= UINT64_C(1) << ((t + 2) % 64);
        roots->node[formal].suspend_bound = 1;
        CHECK(effect_checked_suspend_mask(roots, call.target) == 1);
        CHECK(!effect_call_facts(roots, &call, &cause));
        effect_check_suspend_bits(roots, actual)[0] = 2;
        CHECK(effect_call_facts(roots, &call, &cause) == XIR_INSTRUCTION_SUSPENDS);
        CHECK(cause.node == actual && cause.parameter == p);
        effect_check_suspend_bits(roots, actual)[0] = 0;
        bits[(t + 2) / 64] = 0;
    }
    /* The first value supplies the cause, the last cell contributes spawn.
     * An unconditional cause takes precedence over both. */
    bits[1] = 1;
    bits[4] = 8;
    effect_check_suspend_bits(roots, caller->first + WIDTH - 1 - 62)[0] = 1;
    effect_check_suspend_bits(roots, caller->contents)[0] = 2;
    roots->node[caller->contents].task_creation = true;
    CHECK(effect_call_facts(roots, &call, &cause) == (XIR_INSTRUCTION_SUSPENDS | XIR_INSTRUCTION_SPAWNS));
    CHECK(cause.parameter == 62 && cause.node == caller->first + WIDTH - 1 - 62);
    bits[0] = 2;
    CHECK(effect_call_facts(roots, &call, &cause) == (XIR_INSTRUCTION_SUSPENDS | XIR_INSTRUCTION_SPAWNS));
    CHECK(cause.parameter == UINT32_MAX && cause.node == call.target);
    call.count = 0;
    bits[0] = 0;
    CHECK(!effect_call_facts(roots, &call, &cause));
    call.protocol = 1;
    CHECK(effect_call_facts(roots, &call, &cause) == XIR_INSTRUCTION_SUSPENDS);
    CHECK(cause.parameter == 62 && cause.node == callee->first + 62);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

typedef struct SuspensionTraceProbe {
    uint32_t parameter, steps;
} SuspensionTraceProbe;

static XrXirStatus suspension_check_step(void *context, const XirSuspendCauseStep *step) {
    SuspensionTraceProbe *probe = context;
    CHECK(step->function == 0 && step->instruction == 0);
    if (!probe->steps) {
        CHECK(!step->terminal && step->parameter_dependency && step->callee == 1);
        CHECK(step->parameter == probe->parameter);
    } else {
        CHECK(step->terminal && !step->parameter_dependency && step->callee == UINT32_MAX);
    }
    ++probe->steps;
    return XR_XIR_OK;
}

/* The last cell can end exactly at bit 63 or start the next word.
 * In either case the callee's last parameter receives the caller's first. */
static void suspension_last_cell(void) {
    EffectMark baseline = effect_mark();
    XrXirTypes types = {0};
    XrXirType parameters[32];
    for (uint32_t p = 0; p < 32; ++p) parameters[p] = XR_XIR_I64;
    for (uint32_t width = 31; width <= 32; ++width) {
        XrXirInstruction op = {.op=XR_XIR_RETURN};
        XrXirFunction functions[2] = {0};
        for (uint32_t f = 0; f < 2; ++f) functions[f] = (XrXirFunction){
            .parameters=parameters, .parameter_count=width, .error_type=XR_XIR_NEVER,
            .instructions=&op, .instruction_count=1};
        XrXirModule module = {.functions=functions, .function_count=2, .types=&types};
        EffectCheckBuild build = {.memory=&effect_context, .module=&module};
        CHECK(effect_check_allocate(&build) == XR_XIR_OK);
        EffectCheckedRoots *roots = build.roots;
        const EffectCheckFunction *caller = &roots->function[0], *callee = &roots->function[1];
        for (uint32_t p = 0; p < width; ++p)
            CHECK(effect_check_argument(&build, caller->first + (width - 1 - p)));
        CHECK(effect_check_call_record(&build, caller->root, (EffectCheckCall){.target=callee->root, .count=width}));
        uint32_t bit = 2 * width + 1;
        effect_check_suspend_bits(roots, callee->root)[bit / 64] = UINT64_C(1) << (bit % 64);
        effect_check_suspend_seed(roots, caller->contents, 2, 0);
        CHECK(effect_check_suspend_apply(roots, caller->root, 0));
        CHECK(!effect_check_suspend_apply(roots, caller->root, 0));
        CHECK(effect_checked_suspend_mask(roots, caller->root) == 2);
        EffectFinalOutcomes owner = {0};
        XrXirEffects effects = {.resources=effect_context.resources, .count=2,
            .outcomes_owner=&owner, .checked_roots=roots};
        CHECK(effect_checked_parameters(&effect_context, (XirEffectInput){&module, NULL, NULL}, &effects) == XR_XIR_OK);
        CHECK(effect_checked_project(&effect_context, &effects) == XR_XIR_OK);
        CHECK(effect_checked_control_finish(&effect_context, &effects) == XR_XIR_OK);
        SuspensionTraceProbe probe = {width - 1, 0};
        CHECK(xir_effects_suspend_trace(&effects, 0, 0, suspension_check_step, &probe, NULL) == XR_XIR_OK);
        CHECK(probe.steps == 2);
        probe.steps = 0;
        CHECK(xir_effects_suspend_trace(&effects, 0, UINT32_MAX, suspension_check_step, &probe, NULL) == XR_XIR_OK);
        CHECK(probe.steps == 2);
        effect_outcomes_clear(&effects.outcomes_work, 2);
        effect_checked_roots_free(roots);
        effect_mark_check(baseline);
    }
}

static void suspension_reason_order(void) {
    EffectMark baseline = effect_mark();
    XrXirInstruction rows[5][3] = {
        {{.op = XR_XIR_CALL, .immediate = 1}, {.op = XR_XIR_CALL, .immediate = 2}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_CALL, .immediate = 0}, {.op = XR_XIR_CALL, .immediate = 3}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_CALL, .immediate = 4}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_TASK_YIELD}, {.op = XR_XIR_RETURN}},
        {{.op = XR_XIR_TASK_YIELD}, {.op = XR_XIR_RETURN}}
    };
    XrXirFunction functions[5] = {0};
    for (uint32_t f = 0; f < 5; ++f)
        functions[f] = (XrXirFunction){.name = "f", .name_length = 1, .error_type = XR_XIR_NEVER,
            .instructions = rows[f], .instruction_count = f < 2 ? 3 : 2};
    XrXirModule module = {.stage = XR_XIR_CHECKED, .functions = functions, .function_count = 5};
    EffectControlSummary *summary = NULL;
    CHECK(root_control_summary_build(&effect_context, &module, NULL, &summary) == XR_XIR_OK);
    const EffectControlRow *control_rows = effect_control_rows(summary);
    CHECK(control_rows[0].witness.distance == 2 && control_rows[0].witness.callee == 1 && !control_rows[0].witness.instruction);
    xr_compile_resources_free(summary);
    effect_mark_check(baseline);
    puts("equal-length suspension causes retain source order across recursive component scheduling PASS");
}

static void suspension_dependency_reclosure(void) {
    EffectMark baseline = effect_mark();
    XrXirInstruction a[] = {{.op=XR_XIR_CALL,.immediate=1},{.op=XR_XIR_RETURN}};
    XrXirInstruction b = {.op=XR_XIR_RETURN};
    XrXirBlock blocks[] = {{.count=2},{.count=1}};
    XrXirFunction functions[] = {
        {.instructions=a,.instruction_count=2,.blocks=blocks,.block_count=1,.error_type=XR_XIR_NEVER},
        {.instructions=&b,.instruction_count=1,.blocks=blocks+1,.block_count=1,.error_type=XR_XIR_NEVER}};
    XrXirModule module = {.stage=XR_XIR_CHECKED,.functions=functions,.function_count=2};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    uint32_t first = roots->function[0].root, second = roots->function[1].root;
    CHECK(roots->node[first].component != roots->node[second].component);
    EffectCheckBuild build = {.memory=&effect_context,.roots=roots};
    CHECK(effect_check_dependency(&build,first,second));
    effect_suspend_reset(roots);
    CHECK(effect_check_close(&build) == XR_XIR_OK);
    CHECK(roots->node[first].component == roots->node[second].component &&
        !roots->node[first].closed && !roots->node[second].closed);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
    puts("suspension reclosure rebuilds recursive components after appending an argument dependency PASS");
}

typedef struct ExecutionSiteOracle {
    uint32_t calls, captures;
} ExecutionSiteOracle;
static XrXirStatus execution_call_oracle(void *context, const XirExecutionSite *site) {
    ExecutionSiteOracle *oracle = context;
    CHECK(site->kind == XIR_EXECUTION_CALL && site->protocol == 2 && site->function == 0);
    CHECK(site->port == XIR_EXECUTION_NORMAL && oracle->calls < 2);
    CHECK(site->block == oracle->calls + 1 && site->instruction == 3 + 2 * oracle->calls);
    CHECK(site->declaration == 2 - oracle->calls);
    ++oracle->calls;
    return XR_XIR_OK;
}
static XrXirStatus execution_capture_oracle(void *context, const XirExecutionSite *site) {
    ExecutionSiteOracle *oracle = context;
    CHECK(site->kind == XIR_EXECUTION_CALL && site->protocol == 1);
    CHECK(site->instruction < 2 && site->declaration == site->instruction + 1);
    ++oracle->captures;
    return XR_XIR_OK;
}
/* Two cleanup copies follow the body, the newest first. Each is a call site of
 * its own block; the closures the body made earlier are capture sites. */
static void execution_site_order(void) {
    EffectMark baseline = effect_mark();
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode node = {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
        .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes = &node, .count = 1};
    XrXirInstruction parent[] = {
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 1},
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 2},
        {.op = XR_XIR_JUMP, .targets = {1}},
        {.op = XR_XIR_CALL, .immediate = 2},
        {.op = XR_XIR_JUMP, .targets = {2}},
        {.op = XR_XIR_CALL, .immediate = 1},
        {.op = XR_XIR_RETURN}
    };
    XrXirInstruction leaf = {.op = XR_XIR_RETURN};
    XrXirBlock blocks[] = {{.count = 3}, {.first = 3, .count = 2}, {.first = 5, .count = 2}};
    XrXirBlock leaf_block = {.count = 1};
    XrXirFunction functions[] = {
        {.instructions = parent, .instruction_count = 7, .blocks = blocks, .block_count = 3, .error_type = XR_XIR_NEVER},
        {.instructions = &leaf, .instruction_count = 1, .blocks = &leaf_block, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.instructions = &leaf, .instruction_count = 1, .blocks = &leaf_block, .block_count = 1, .error_type = XR_XIR_NEVER}
    };
    XrXirModule module = {.stage = XR_XIR_CHECKED, .types = &types, .functions = functions, .function_count = 3};
    EffectCheckedRoots *roots = NULL;
    attempts = 0;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    size_t sites = attempts;
    ExecutionSiteOracle oracle = {0};
    CHECK(xir_execution_visit_calls(roots, execution_call_oracle, &oracle) == XR_XIR_OK);
    CHECK(xir_execution_visit_captures(roots, execution_capture_oracle, &oracle) == XR_XIR_OK);
    CHECK(oracle.calls == 2 && oracle.captures == 2);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
    for (size_t point = 0; point < sites; ++point) {
        roots = NULL; attempts = 0; injected = false; fail_at = point;
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OUT_OF_MEMORY);
        CHECK(injected && !roots);
        fail_at = SIZE_MAX;
        effect_mark_check(baseline);
    }
    roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, false, NULL) == XR_XIR_OK);
    CHECK(roots->storage);
    for (uint32_t n = 0; n < roots->nodes; ++n) CHECK(roots->node[n].component == UINT32_MAX);
    oracle = (ExecutionSiteOracle){0};
    CHECK(xir_execution_visit_calls(roots, execution_call_oracle, &oracle) == XR_XIR_OK);
    CHECK(oracle.calls == 2);
    XirStorageFlowView storage = {0};
    CHECK(xir_storage_flow_seal(roots->storage, &storage) == XR_XIR_OK && storage.function_count == 3);
    EffectCheckBuild close = {.memory = &effect_context, .roots = roots};
    CHECK(effect_check_cell_roles(&close) == XR_XIR_OK && effect_check_close(&close) == XR_XIR_OK);
    for (uint32_t n = 0; n < roots->nodes; ++n) CHECK(roots->node[n].component != UINT32_MAX);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
    printf("call and capture sites keep source order, open and closed roots and %zu failure boundaries PASS\n", sites);
}

static void execution_origin_namespaces(void) {
    EffectMark baseline = effect_mark();
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE, array = XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_ARRAY, .element = XR_XIR_CONSTRUCTED_TYPE_BASE}
    };
    XrXirTypes types = {.nodes = nodes, .count = 2};
    uint32_t operands[] = {0};
    XrXirInstruction instructions[] = {
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 1},
        {.op = XR_XIR_FUNCTION_REF, .type = fn, .immediate = 2},
        {.op = XR_XIR_ARRAY_NEW, .type = array, .args = {0, 1}},
        {.op = XR_XIR_CONST_INT, .type = XR_XIR_I64},
        {.op = XR_XIR_ARRAY_GET, .type = fn, .args = {2, 3}},
        {.op = XR_XIR_CALL_INDIRECT, .immediate = 4},
        {.op = XR_XIR_RETURN}
    };
    XrXirInstruction leaf = {.op = XR_XIR_RETURN};
    XrXirFunction functions[] = {
        {.instructions = instructions, .instruction_count = 7, .operands = operands,
            .operand_count = 1, .error_type = XR_XIR_NEVER},
        {.instructions = &leaf, .instruction_count = 1, .error_type = XR_XIR_NEVER},
        {.instructions = &leaf, .instruction_count = 1, .error_type = XR_XIR_NEVER}
    };
    XrXirModule module = {.stage = XR_XIR_CHECKED, .types = &types,
        .functions = functions, .function_count = 3};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    XrXirValueFlow unrelated = {1, 9};
    XirStorageFlowFunction rows[] = {
        {.physical_values = 7, .value_count = 10, .flows = &unrelated, .flow_count = 1},
        {.physical_values = 1, .value_count = 1},
        {.physical_values = 1, .value_count = 1}
    };
    XirStorageFlowView storage = {.functions = rows, .function_count = 3};
    CHECK(execution_origins_receive(&effect_context, roots, &storage) == XR_XIR_OK);
    uint32_t captures = 0;
    bool complete = true;
    CHECK(xir_execution_visit_value_captures(roots, 0, 4,
        execution_value_oracle, &captures, &complete) == XR_XIR_OK);
    CHECK(!complete && captures == 1);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static void restriction_owner_relocation(void) {
    XrXirType parameter = XR_XIR_I64;
    XrXirInstruction code[] = {{.op = XR_XIR_COPY, .type = XR_XIR_I64}, {.op = XR_XIR_RETURN, .args = {1}}};
    XrXirBlock block = {.count = 2};
    XrXirFunction body = {.parameters = &parameter, .parameter_count = 1, .instructions = code,
        .instruction_count = 2, .blocks = &block, .block_count = 1, .result = XR_XIR_I64, .error_type = XR_XIR_NEVER};
    XrXirModule module = {.functions = &body, .function_count = 1};
    uint32_t intrinsic[] = {0, 1, 2, 3}, inputs[] = {3};
    XrXirValueFlow flow = {1, 3};
    XirRestrictionFormulaRow formulas[] = {{0}, {0}, {.constant = true, .incomplete = true}, {.count = 1}};
    XirRestrictionFunction row = {3, 4, intrinsic, &flow, 1};
    XirRestrictionPoint point = {0, 1, 1, 3, 3};
    XirRestrictionView view = {.functions=&row, .function_count=1, .formulas=formulas,
        .formula_count=4, .inputs=inputs, .input_count=1, .points=&point, .point_count=1};
    view.pending=(XrXirDiagnostic){XR_XIR_UNRESOLVED,0,UINT32_MAX,1,XR_XIR_DIAGNOSTIC_NONE,0};
    EffectMark baseline = effect_mark();
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, false, NULL) == XR_XIR_OK);
    EffectMark held = effect_mark();
    EffectCheckRestrictions copy = {0};
    attempts = 0;
    CHECK(effect_check_restrictions_copy(&effect_context, roots, &view, &copy) == XR_XIR_OK);
    size_t sites = attempts;
    effect_check_restrictions_clear(&copy);
    effect_mark_check(held);
    for (size_t i = 0; i < sites; ++i) {
        attempts = 0; injected = false; fail_at = i;
        CHECK(effect_check_restrictions_copy(&effect_context, roots, &view, &copy) == XR_XIR_OUT_OF_MEMORY);
        CHECK(injected);
        fail_at = SIZE_MAX;
        effect_check_restrictions_clear(&copy);
        effect_mark_check(held);
    }
    CHECK(effect_check_restrictions_receive(roots, &view) == XR_XIR_OK);
    CHECK(!roots->node[roots->function[0].first+2].restricted);
    CHECK(roots->restrictions.view.inputs != inputs && roots->restrictions.view.points != &point);
    CHECK(effect_check_restrictions_receive(roots, &view) == XR_XIR_BAD_STRUCTURE);
    XirStorageFlowView storage = {0};
    CHECK(xir_storage_flow_seal(roots->storage, &storage) == XR_XIR_OK);
    XrXirInstruction replacement[] = {{.op = XR_XIR_CONST_INT, .type = XR_XIR_I64}, code[0], code[1]};
    XrXirBlock replacement_block = {.count = 3};
    XrXirFunction relocated = body;
    relocated.instructions = replacement; relocated.instruction_count = 3; relocated.blocks = &replacement_block;
    uint32_t values[] = {0, 2, 3};
    XirViewNormalizedFunction map = {.instructions = replacement, .values = values, .old_instructions = 2};
    XrXirModule next = module; next.functions = &relocated;
    XirViewNormalization normalization = {.module = next, .bodies = &relocated, .functions = &map};
    EffectFinalOutcomes outcomes = {0};
    XrXirEffects effects = {.resources = effect_context.resources, .count = 1,
        .outcomes_owner = &outcomes, .checked_roots = roots};
    CHECK(xir_effects_relocate_prepared(&effect_context, &effects, &next, &normalization, NULL) == XR_XIR_OK);
    CHECK(!roots->liveness_checked);
    CHECK(xir_effects_accept_view_normalization(&effect_context, &effects, &next, &normalization, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(!roots->liveness_checked);
    const XirRestrictionView *owned = &roots->restrictions.view;
    CHECK(owned->functions[0].physical_values == 4 && owned->functions[0].value_count == 5);
    CHECK(owned->functions[0].intrinsic[2] == 1 && owned->functions[0].intrinsic[4] == 3);
    CHECK(!owned->formulas[owned->functions[0].intrinsic[1]].constant);
    CHECK(owned->inputs[0] == 4 && owned->functions[0].flows[0].source == 2 &&
        owned->functions[0].flows[0].target == 4);
    CHECK(owned->points[0].instruction == 2 && owned->points[0].value == 2 && owned->points[0].carrier == 4);
    CHECK(owned->pending.status==XR_XIR_UNRESOLVED && owned->pending.instruction==2);
    memset(&view.pending,0xCE,sizeof(view.pending));
    memset(intrinsic, 0xCE, sizeof(intrinsic)); memset(inputs, 0xCE, sizeof(inputs));
    memset(formulas, 0xCE, sizeof(formulas)); memset(&point, 0xCE, sizeof(point));
    CHECK(owned->inputs[0] == 4 && owned->formulas[2].constant && owned->formulas[2].incomplete);
    CHECK(owned->pending.status==XR_XIR_UNRESOLVED && owned->pending.function==0);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
    printf("restriction receiver: detached formulas, %zu allocation failures and numeric relocation PASS\n", sites);
}

static void c_callable_parameter_equations(void) {
    EffectMark baseline = effect_mark();
    XrXirType callable = XR_XIR_CONSTRUCTED_TYPE_BASE, cell = callable + 1;
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .result = XR_XIR_UNIT, .element = XR_XIR_NEVER,
            .flags = XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind = XR_XIR_TYPE_CELL, .element = XR_XIR_CONSTRUCTED_TYPE_BASE}
    };
    XrXirTypes types = {.nodes = nodes, .count = 2};
    XrXirInstruction ret = {.op = XR_XIR_RETURN};
    XrXirFunction functions[] = {
        {.parameters = &callable, .parameter_count = 1, .instructions = &ret, .instruction_count = 1,
            .error_type = XR_XIR_NEVER},
        {.parameters = &cell, .parameter_count = 1, .instructions = &ret, .instruction_count = 1,
            .error_type = XR_XIR_NEVER}
    };
    XrXirModule module = {.types = &types, .functions = functions, .function_count = 2};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    for (uint32_t f = 0; f < 2; ++f) {
        CHECK(!effect_check_suspend_bits(roots, roots->function[f].root)[0]);
        CHECK(!effect_check_suspend_bits(roots, roots->function[f].first)[0]);
        CHECK(!effect_check_suspend_bits(roots, roots->function[f].contents)[0]);
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static uint32_t escaping_footprint_leaf(const EffectCheckedRoots *roots) {
    XirStorageFlowView storage={0};
    CHECK(xir_storage_flow_view(roots->storage,&storage)==XR_XIR_OK);
    const XirRestrictionFunction *row=&roots->restrictions.view.functions[1];
    for (uint32_t n=0;n<storage.input_count;++n) {
        XirStorageInput input=storage.inputs[n];
        if (input.function!=1 || input.bank!=XIR_STORAGE_FOOTPRINT) continue;
        CHECK(!input.handle && input.value>=row->physical_values && input.value<row->value_count);
        XirRestrictionFormulaRow formula=roots->restrictions.view.formulas[row->intrinsic[input.value]];
        CHECK(!formula.constant && !formula.count && !formula.incomplete);
        for (uint32_t e=0;e<row->flow_count;++e)
            if (!row->flows[e].source && row->flows[e].target==input.value) return input.value;
        CHECK(false);
    }
    CHECK(false);return UINT32_MAX;
}

static XrXirStatus stored_lifetime_case(bool opaque_result,bool relocate) {
    XrXirType callable=XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,
            .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED|XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=callable,
            .flags=XR_XIR_CALLABLE_ROOT_UNRESOLVED|XR_XIR_CALLABLE_NO_SUSPEND}
    };
    XrXirTypes types={.nodes=nodes,.count=opaque_result?2u:1u};
    XrXirInstruction done={.op=XR_XIR_RETURN};
    XrXirInstruction capture[]={{.op=XR_XIR_FUNCTION_REF,.type=callable,.immediate=2,.args={0,1}},
        {.op=XR_XIR_RETURN,.args={1}}, {0}};
    XrXirInstruction invoke[]={{.op=XR_XIR_CALL_INDIRECT,.type=XR_XIR_I64,.immediate=0},
        {.op=XR_XIR_RETURN,.args={1}}};
    XrXirInstruction entry[]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},{.op=XR_XIR_RETURN,.args={0}}};
    XrXirBlock blocks[]={{.count=1},{.count=2},{.count=2},{.count=2}};
    uint32_t zero=0,argument=opaque_result?1u:0u;
    XrXirType incoming=opaque_result?callable+1:callable;
    if (opaque_result) {
        capture[0]=(XrXirInstruction){.op=XR_XIR_CALL_INDIRECT,.type=callable};
        capture[1]=(XrXirInstruction){.op=XR_XIR_FUNCTION_REF,.type=callable,.immediate=2,.args={0,1}};
        capture[2]=(XrXirInstruction){.op=XR_XIR_RETURN,.args={2}};
        blocks[1].count=3;
    }
    XrXirFunction functions[]={
        {.name="init",.name_length=4,.instructions=&done,.instruction_count=1,.blocks=blocks,.block_count=1,.error_type=XR_XIR_NEVER},
        {.name="keep",.name_length=4,.parameters=&incoming,.parameter_count=1,.result=callable,.instructions=capture,.instruction_count=blocks[1].count,
            .blocks=blocks+1,.block_count=1,.operands=&argument,.operand_count=1,.error_type=XR_XIR_NEVER,
            .escaping_parameters=&zero,.escaping_parameter_count=1},
        {.name="invoke",.name_length=6,.parameters=&callable,.parameter_count=1,.result=XR_XIR_I64,.instructions=invoke,.instruction_count=2,
            .blocks=blocks+2,.block_count=1,.error_type=XR_XIR_NEVER},
        {.name="entry",.name_length=5,.result=XR_XIR_I64,.instructions=entry,.instruction_count=2,.blocks=blocks+3,
            .block_count=1,.error_type=XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[4]={{0},{0},{.capture_owner=2,.capture_count=1,
        .promises=XR_XIR_FUNCTION_NO_SUSPEND},{0}};
    XrXirSourceModule source={.name="root",.name_length=4,.initializer=0};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=3};
    XrXirModule module={.stage=XR_XIR_BUILT,.types=&types,.functions=functions,.function_count=4,
        .declarations=&declarations};
    XrXirConstruction *construction=NULL;
    XrXirEffects *effects=NULL,*prepared=NULL;
    XrXirDiagnostic diagnostic={0};
    XrXirStatus status=xir_fixture_module_construction(&effect_context,&module,&construction);
    XirEffectInput input={&module,construction,NULL};
    if (status==XR_XIR_OK) status=xir_compile_structure_verify_input(&effect_context,input,&diagnostic);
    EffectLifetimePreparation lifetime={.failure=
        {XR_XIR_OK,UINT32_MAX,UINT32_MAX,UINT32_MAX,XR_XIR_DIAGNOSTIC_NONE,0}};
    if (status==XR_XIR_OK) status=xr_xir_escape_builder_new(&effect_context,&module,NULL,NULL,&lifetime.builder);
    XrXirRootRefiner refiner={.context=&lifetime,.observe=effect_lifetime_observe,
        .points=effect_lifetime_points,.prepare=effect_lifetime_finish};
    if (status==XR_XIR_OK) status=xir_effects_prepare_verified_input(&effect_context,input,&refiner,&prepared,&diagnostic);
    XrXirFunction replacement[4];
    XrXirInstruction rewritten[3]={{.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},capture[0],capture[1]};
    XrXirBlock rewritten_block={.count=3};
    uint32_t values[]={0,2,3};
    XirViewNormalizedFunction maps[4]={{0}};
    if (status==XR_XIR_OK && !opaque_result) {
        CHECK(!lifetime.builder);
        uint32_t leaf=escaping_footprint_leaf(prepared->checked_roots);
        if (relocate) {
            memcpy(replacement,functions,sizeof(functions));
            rewritten[2].args[0]=2;
            replacement[1].instructions=rewritten;replacement[1].instruction_count=3;
            replacement[1].blocks=&rewritten_block;
            maps[1]=(XirViewNormalizedFunction){.instructions=rewritten,.values=values,.old_instructions=2};
            module.functions=replacement;
            XirViewNormalization normalization={.module=module,.bodies=replacement,.functions=maps};
            XirStorageFlowView storage={0};
            status=xir_storage_flow_seal(prepared->checked_roots->storage,&storage);
            if (status==XR_XIR_OK) status=xir_effects_relocate_prepared(&effect_context,prepared,&module,&normalization,NULL);
            if (status==XR_XIR_OK) CHECK(escaping_footprint_leaf(prepared->checked_roots)==leaf+1);
        }
    }
    if (status==XR_XIR_OK) status=xir_effects_finish_prepared_input(&effect_context,input,&refiner,
        &prepared,&effects,&diagnostic);
    if (status!=XR_XIR_OK && fail_at==SIZE_MAX)
        fprintf(stderr,"stored fixture status %u function %u instruction %u\n",status,diagnostic.function,diagnostic.instruction);
    if (status==XR_XIR_OK) CHECK(effects);
    else CHECK(!effects);
    xr_xir_compile_effects_free(effects);
    xr_xir_compile_effects_free(prepared);
    xr_xir_escape_builder_free(lifetime.builder);
    xr_xir_compile_construction_free(construction);
    return status;
}

static XrXirStatus task_transfer_case(bool callable_element) {
    XrXirType array=XR_XIR_CONSTRUCTED_TYPE_BASE+1,task=array+1;
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=XR_XIR_CALLABLE_ROOT_NONE},
        {.kind=XR_XIR_TYPE_ARRAY,.element=callable_element?XR_XIR_CONSTRUCTED_TYPE_BASE:XR_XIR_I64},
        {.kind=XR_XIR_TYPE_TASK,.element=XR_XIR_UNIT,.result=XR_XIR_NEVER}
    };
    XrXirTypes types={.nodes=nodes,.count=3};
    XrXirInstruction done={.op=XR_XIR_RETURN};
    XrXirInstruction entry[]={{.op=XR_XIR_ARRAY_NEW,.type=array},
        {.op=XR_XIR_GO,.type=task,.args={0,1},.immediate=1},
        {.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},{.op=XR_XIR_RETURN,.args={2}}};
    XrXirBlock blocks[]={{.count=1},{.count=1},{.count=4}};
    uint32_t argument=0;
    XrXirFunction functions[]={
        {.name="init",.name_length=4,.instructions=&done,.instruction_count=1,
            .blocks=blocks,.block_count=1,.error_type=XR_XIR_NEVER},
        {.name="worker",.name_length=6,.parameters=&array,.parameter_count=1,
            .instructions=&done,.instruction_count=1,.blocks=blocks+1,.block_count=1,.error_type=XR_XIR_NEVER},
        {.name="entry",.name_length=5,.result=XR_XIR_I64,.instructions=entry,.instruction_count=4,
            .blocks=blocks+2,.block_count=1,.operands=&argument,.operand_count=1,.error_type=XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[3]={{0}};
    XrXirSourceModule source={.name="root",.name_length=4,.initializer=0};
    XrXirDeclarations declarations={.modules=&source,.module_count=1,.functions=identities,.entry_function=2};
    XrXirModule module={.stage=XR_XIR_BUILT,.types=&types,.functions=functions,.function_count=3,
        .declarations=&declarations};
    XrXirConstruction *construction=NULL;
    XrXirEffects *effects=NULL;
    XrXirDiagnostic diagnostic={0};
    XrXirStatus status=xir_fixture_module_construction(&effect_context,&module,&construction);
    XirEffectInput input={&module,construction,NULL};
    if (status==XR_XIR_OK) status=xir_compile_structure_verify_input(&effect_context,input,&diagnostic);
    if (status!=XR_XIR_OK && status!=XR_XIR_OUT_OF_MEMORY)
        fprintf(stderr,"Task prefix status %u function %u instruction %u reason %u\n",
            status,diagnostic.function,diagnostic.instruction,diagnostic.reason);
    CHECK(status==XR_XIR_OK || status==XR_XIR_OUT_OF_MEMORY);
    if (status==XR_XIR_OK) status=xir_effects_infer_lifetimes_input(&effect_context,input,&effects,&diagnostic);
    if (status==XR_XIR_BAD_TYPE) CHECK(callable_element && !effects && diagnostic.function==2 &&
        diagnostic.instruction==1 && diagnostic.reason==XR_XIR_DIAGNOSTIC_TASK_SENDABLE);
    if (status==XR_XIR_OK) CHECK(!callable_element && effects);
    xr_xir_compile_effects_free(effects);
    xr_xir_compile_construction_free(construction);
    return status;
}

static void task_transfer_ownership(void) {
    EffectMark baseline=effect_mark();
    CHECK(task_transfer_case(false)==XR_XIR_OK);
    effect_mark_check(baseline);
    attempts=0;
    CHECK(task_transfer_case(true)==XR_XIR_BAD_TYPE);
    size_t sites=attempts;
    effect_mark_check(baseline);
    for (size_t site=0;site<sites;++site) {
        attempts=0;injected=false;fail_at=site;
        CHECK(task_transfer_case(true)==XR_XIR_OUT_OF_MEMORY && injected);
        fail_at=SIZE_MAX;effect_mark_check(baseline);
    }
    printf("Task transfer: raw definition bounds, no publication and %zu allocation failures PASS\n",sites);
}

static void scoped_task_transfer_ownership(void) {
    XrXirArtifact *source=root_source("scoped_transfer.xr",XR_XIR_OK);
    const XrXirModule *original=xr_xir_compile_artifact_module(source);
    const XrXirConstruction *construction=xr_xir_compile_artifact_construction(source);
    uint32_t worker=root_find(original,"worker"),launch=root_find(original,"launch"),retained=root_find(original,"retained");
    CHECK(worker<original->function_count && launch<original->function_count && retained<original->function_count);
    XrXirType array=original->functions[retained].parameters[0];
    CHECK(xr_xir_type_is_array(original->types,array) &&
        xr_xir_type_is_callable(original->types,xr_xir_array_element(original->types,array)));
    XrXirType previous=original->functions[worker].parameters[0];
    EffectMark baseline=effect_mark();
    XrXirStatus status=XR_XIR_OK;
    XrXirFunction *functions=xir_compile_copy(&effect_context,original->functions,
        (size_t)original->function_count*sizeof(*functions),&status);
    CHECK(status==XR_XIR_OK && functions);
    XrXirInstruction *code=xir_compile_copy(&effect_context,functions[launch].instructions,
        (size_t)functions[launch].instruction_count*sizeof(*code),&status);
    CHECK(status==XR_XIR_OK && functions && code);
    functions[launch].instructions=code;
    XrXirModule module=*original;
    module.stage=XR_XIR_BUILT;module.provenance=NULL;module.functions=functions;
    XrXirArtifact *checked=NULL;
    XrXirDiagnostic diagnostic={0};
    CHECK(xr_xir_compile_check_v2(&effect_context,&module,construction,&checked,&diagnostic)==XR_XIR_OK && checked);
    xr_xir_compile_artifact_free(checked);checked=NULL;
    functions[worker].parameters=&array;
    uint32_t spawn=UINT32_MAX,empty=0;
    for (uint32_t i=0;i<functions[launch].instruction_count;++i) {
        if (code[i].op==XR_XIR_SCOPED_GO) spawn=i;
        if (code[i].type!=previous) continue;
        if (code[i].op==XR_XIR_ARRAY_NEW) {CHECK(!code[i].args[1]);++empty;}
        code[i].type=array;
    }
    CHECK(spawn!=UINT32_MAX && empty==1);
    XirEffectInput input={&module,construction,NULL};
    CHECK(xir_compile_structure_verify_input(&effect_context,input,&diagnostic)==XR_XIR_OK);
    CHECK(xr_xir_compile_check_v2(&effect_context,&module,construction,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
    CHECK(diagnostic.function==launch && diagnostic.instruction==spawn &&
        diagnostic.reason==XR_XIR_DIAGNOSTIC_TASK_SENDABLE);
    xr_compile_resources_free(code);xr_compile_resources_free(functions);
    effect_mark_check(baseline);
    effect_artifact_free(source);
    printf("Scoped Task transfer: authentic group and raw external Sendable refusal PASS\n");
}

static void stored_lifetime_ownership(void) {
    EffectMark baseline=effect_mark();
    CHECK(stored_lifetime_case(false,false)==XR_XIR_OK);
    effect_mark_check(baseline);
    attempts=0;
    CHECK(stored_lifetime_case(false,true)==XR_XIR_OK);
    size_t relocated_sites=attempts;
    effect_mark_check(baseline);
    for (size_t site=0;site<relocated_sites;++site) {
        attempts=0;injected=false;fail_at=site;
        CHECK(stored_lifetime_case(false,true)==XR_XIR_OUT_OF_MEMORY && injected);
        fail_at=SIZE_MAX;effect_mark_check(baseline);
    }
    attempts=0;
    CHECK(stored_lifetime_case(true,false)==XR_XIR_OK);
    size_t sites=attempts;
    effect_mark_check(baseline);
    for (size_t site=0;site<sites;++site) {
        attempts=0;injected=false;fail_at=site;
        CHECK(stored_lifetime_case(true,false)==XR_XIR_OUT_OF_MEMORY && injected);
        fail_at=SIZE_MAX;effect_mark_check(baseline);
    }
    printf("lifetime footprints: %zu relocated-contract and %zu opaque publication allocation failures PASS\n",
        relocated_sites,sites);
}

static XrXirStatus failing_point_request(void *context, const XirExecutionOwner *execution,
    XirStorageFlow *storage, bool final, bool *ready) {
    (void)context; (void)execution; (void)storage; (void)final;
    *ready = false;
    return XR_XIR_OUT_OF_MEMORY;
}

static void point_request_failure(void) {
    EffectMark baseline = effect_mark();
    XrXirInstruction ret = {.op = XR_XIR_RETURN};
    XrXirBlock block = {.count = 1};
    XrXirFunction function = {.instructions = &ret, .instruction_count = 1,
        .blocks = &block, .block_count = 1, .error_type = XR_XIR_NEVER};
    XrXirModule module = {.functions = &function, .function_count = 1};
    XrXirRootRefiner refiner = {.points = failing_point_request};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, &refiner, &roots, false, NULL) ==
        XR_XIR_OUT_OF_MEMORY && !roots);
    effect_mark_check(baseline);
}

static void execution_instance_parameters(void) {
    EffectMark baseline = effect_mark();
    XrXirType type_parameter = (XrXirType)XR_XIR_TYPE_PARAMETER_BASE;
    XrXirCallableParameter callback_parameter = {.type = XR_XIR_CONSTRUCTED_TYPE_BASE};
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_ARRAY, .element = type_parameter, .parameter_span = 1},
        {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER, .result = type_parameter,
            .parameters = &callback_parameter, .parameter_count = 1, .parameter_span = 1,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_CELL, .element = type_parameter, .parameter_span = 1},
        {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER, .result = XR_XIR_UNIT,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED}
    };
    XrXirTypes types = {.nodes = nodes, .count = 4};
    CHECK(xr_xir_compile_types_structure_verify(&effect_context, &types) == XR_XIR_OK);
    XrXirType parameters[] = {type_parameter, XR_XIR_CONSTRUCTED_TYPE_BASE + 1,
        XR_XIR_CONSTRUCTED_TYPE_BASE + 2, XR_XIR_CONSTRUCTED_TYPE_BASE};
    uint32_t operand = 3;
    XrXirInstruction code[] = {{.op = XR_XIR_CALL_INDIRECT, .type = type_parameter,
        .args = {0, 1}, .immediate = 1}, {.op = XR_XIR_RETURN}};
    XrXirBlock block = {.count = 2};
    XrXirFunction function = {.parameters = parameters, .parameter_count = 4, .instructions = code,
        .instruction_count = 2, .blocks = &block, .block_count = 1, .operands = &operand,
        .operand_count = 1, .error_type = XR_XIR_NEVER};
    XrXirConstraint constraint = {0};
    XrXirGeneric generic = {.constraints = &constraint, .parameter_count = 1};
    XrXirModule module = {.types = &types, .functions = &function, .function_count = 1, .generics = &generic};
    CHECK(xr_xir_compile_generics_structure_verify(&effect_context, &module) == XR_XIR_OK);
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_collect(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, false, NULL) == XR_XIR_OK);
    if (roots->terms) roots->terms->remaining = &effect_context;
    EffectCheckBuild build = {.memory = &effect_context, .module = &module, .roots = roots,
        .scratch = {.resources = effect_context.resources}};
    CHECK(effect_check_type_argument(&build, XR_XIR_CONSTRUCTED_TYPE_BASE + 3));
    uint32_t instance = effect_check_instance(&build, 0, 0, 1);
    CHECK(instance == 1 && build.status == XR_XIR_OK);
    uint32_t first = roots->arguments;
    for (uint32_t p = 0; p < 4; ++p) CHECK(effect_check_argument(&build, roots->function[0].first + p));
    CHECK(effect_check_call_record(&build, roots->function[0].root,
        (EffectCheckCall){.target = roots->function[instance].root, .first = first, .count = 4, .protocol = 2}));
    XirExecutionSite site = {0};
    CHECK(xir_execution_site(roots, XIR_EXECUTION_CALL, 0, &site) == XR_XIR_OK);
    XirExecutionParameter formal = {0};
    CHECK(xir_execution_parameter(roots, &site, 0, &formal) == XR_XIR_OK &&
        formal.type == XR_XIR_CONSTRUCTED_TYPE_BASE + 3 && formal.escaping && !formal.cell && formal.generic_storage);
    CHECK(xir_execution_parameter(roots, &site, 1, &formal) == XR_XIR_OK &&
        (uint32_t)formal.type >= (uint32_t)XR_XIR_CONSTRUCTED_TYPE_BASE + types.count && !formal.escaping && !formal.generic_storage);
    const XrXirTypes *closed = xir_execution_types(roots);
    const XrXirTypeNode *signature = xr_xir_callable_signature(closed, formal.type);
    CHECK(signature && signature->parameter_count == 1);
    const XrXirTypeNode *array = xr_xir_type_node(closed, signature->parameters[0].type);
    CHECK(array && array->kind == XR_XIR_TYPE_ARRAY && array->element == XR_XIR_CONSTRUCTED_TYPE_BASE + 3);
    CHECK(xir_execution_parameter(roots, &site, 2, &formal) == XR_XIR_OK && formal.cell &&
        xr_xir_cell_element(closed, formal.type) == XR_XIR_CONSTRUCTED_TYPE_BASE + 3);
    CHECK(effect_check_suspend_bits(roots, roots->function[instance].root)[0] == 8);
    CHECK(effect_check_suspend_bits(roots, roots->function[instance].contents + 2)[0] == 1);
    CHECK(roots->node[roots->function[instance].first + 4].storable_value);
    CHECK(roots->node[roots->function[instance].first + 4].type == XR_XIR_CONSTRUCTED_TYPE_BASE + 3);
    xr_compile_resources_free(build.instance_index);
    xir_read_scratch_free(&build.scratch);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

typedef struct ExecutionKindProbe {
    XirExecutionSiteKind kind;
    uint32_t count;
} ExecutionKindProbe;
static XrXirStatus execution_kind_oracle(void *context, const XirExecutionSite *site) {
    ExecutionKindProbe *probe = context;
    CHECK(site->kind == probe->kind);
    if (site->kind == XIR_EXECUTION_STORABLE) CHECK(!site->argument_count && site->target == UINT32_MAX);
    ++probe->count;
    return XR_XIR_OK;
}

static void execution_storable_boundaries(void) {
    EffectMark baseline = effect_mark();
    XrXirType fn = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode node = {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER,
        .result = XR_XIR_UNIT, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes = &node, .count = 1};
    uint32_t operand = 0, escaping = 0;
    XrXirInstruction caller[] = {
        {.op = XR_XIR_CALL, .type = fn, .args = {0, 1}, .immediate = 1},
        {.op = XR_XIR_FUNCTION_WEAKEN, .type = fn, .args = {0}},
        {.op = XR_XIR_COPY, .type = fn, .args = {1}},
        {.op = XR_XIR_FUNCTION_WEAKEN, .type = fn, .args = {1}},
        {.op = XR_XIR_RETURN, .args = {1}}
    };
    XrXirInstruction returned = {.op = XR_XIR_RETURN};
    XrXirBlock blocks[] = {{.count = 5}, {.count = 1}};
    XrXirFunction functions[] = {
        {.parameters = &fn, .parameter_count = 1, .result = fn, .blocks = blocks, .block_count = 1,
            .instructions = caller, .instruction_count = 5, .operands = &operand, .operand_count = 1,
            .error_type = XR_XIR_NEVER, .escaping_parameters = &escaping, .escaping_parameter_count = 1},
        {.parameters = &fn, .parameter_count = 1, .result = fn, .blocks = blocks + 1, .block_count = 1,
            .instructions = &returned, .instruction_count = 1, .error_type = XR_XIR_NEVER,
            .escaping_parameters = &escaping, .escaping_parameter_count = 1}
    };
    XrXirModule module = {.types = &types, .functions = functions, .function_count = 2};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    XirExecutionValue value = {0, 1, XIR_EXECUTION_CURRENT_ENVIRONMENT};
    ExecutionKindProbe probe = {XIR_EXECUTION_STORABLE, 0};
    bool complete = false;
    uint32_t remainder = UINT32_MAX;
    CHECK(xir_execution_visit_value_environment_in(roots, &value, execution_kind_oracle,
        &probe, &complete, &remainder) == XR_XIR_OK && complete && !remainder && probe.count == 1);
    probe.count = 0;
    CHECK(xir_execution_visit_value_captures_in(roots, &value, execution_kind_oracle,
        &probe, &complete, &remainder) == XR_XIR_OK && !complete &&
        (remainder & XIR_EXECUTION_REMAINDER_OPAQUE) && !probe.count);
    uint32_t stored_values[] = {1,3,4};
    for (uint32_t v = 0; v < 3; ++v) {
        value.value = stored_values[v]; probe.count = 0;
        CHECK(xir_execution_visit_value_footprint_in(roots,&value,execution_kind_oracle,
            &probe,&complete,&remainder) == XR_XIR_OK && !complete &&
            remainder == XIR_EXECUTION_REMAINDER_STORABLE_ENVIRONMENT && probe.count == 1);
    }
    value.value = 2; probe.kind = XIR_EXECUTION_FORMAL; probe.count = 0;
    CHECK(xir_execution_visit_value_environment_in(roots, &value, execution_kind_oracle,
        &probe, &complete, &remainder) == XR_XIR_OK && complete && !remainder && probe.count == 1);
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static void execution_cell_input_boundaries(void) {
    EffectMark baseline = effect_mark();
    XrXirType cell = XR_XIR_CONSTRUCTED_TYPE_BASE + 1;
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER, .result = XR_XIR_UNIT,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED},
        {.kind = XR_XIR_TYPE_CELL, .element = XR_XIR_CONSTRUCTED_TYPE_BASE}
    };
    XrXirTypes types = {.nodes = nodes, .count = 2};
    XrXirInstruction ret = {.op = XR_XIR_RETURN};
    XrXirBlock block = {.count = 1};
    XrXirFunction functions[] = {
        {.parameters = &cell, .parameter_count = 1, .instructions = &ret, .instruction_count = 1,
            .blocks = &block, .block_count = 1, .error_type = XR_XIR_NEVER},
        {.parameters = &cell, .parameter_count = 1, .instructions = &ret, .instruction_count = 1,
            .blocks = &block, .block_count = 1, .error_type = XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[] = {{0}, {.capture_owner = 1, .capture_count = 1}};
    XrXirSourceModule source_module = {0};
    XrXirDeclarations declarations = {.functions = identities, .modules = &source_module, .module_count = 1};
    XrXirModule module = {.types = &types, .functions = functions, .function_count = 2,
        .declarations = &declarations};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_collect(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    XirStorageFlowView storage = {0};
    CHECK(xir_storage_flow_view(roots->storage, &storage) == XR_XIR_OK && storage.input_count == 2);
    for (uint32_t i = 0; i < storage.input_count; ++i) {
        XirStorageInput input = storage.inputs[i];
        CHECK(input.bank == XIR_STORAGE_CONTENTS && !input.handle);
        XirExecutionValue value = {input.function, input.value, XIR_EXECUTION_CURRENT_ENVIRONMENT};
        ExecutionKindProbe probe = {XIR_EXECUTION_STORABLE, 0};
        bool complete = false;
        uint32_t remainder = UINT32_MAX;
        CHECK(xir_execution_visit_value_environment_in(roots, &value, execution_kind_oracle,
            &probe, &complete, &remainder) == XR_XIR_OK);
        CHECK(input.function ? (!complete && remainder == XIR_EXECUTION_REMAINDER_OPAQUE && !probe.count) :
            (complete && !remainder && probe.count == 1));
        probe.count = 0;
        CHECK(xir_execution_visit_value_captures_in(roots, &value, execution_kind_oracle,
            &probe, &complete, &remainder) == XR_XIR_OK && !complete &&
            remainder == XIR_EXECUTION_REMAINDER_OPAQUE && !probe.count);
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

typedef struct ExecutionInputProbe {
    const XirExecutionOwner *owner;
    uint32_t function, count;
} ExecutionInputProbe;

static XrXirStatus execution_input_oracle(void *context, const XirExecutionSite *site) {
    ExecutionInputProbe *probe = context;
    CHECK(site->kind == (probe->function ? XIR_EXECUTION_CAPTURE_INPUT : XIR_EXECUTION_FORMAL));
    CHECK(site->argument_count == 1 && site->target == UINT32_MAX && site->receiver_function == probe->function);
    XirExecutionArgument actual = {0};
    XirExecutionParameter formal = {0};
    CHECK(xir_execution_argument(probe->owner, site, 0, &actual) == XR_XIR_OK &&
        actual.function == probe->function && !actual.value && actual.type == XR_XIR_CONSTRUCTED_TYPE_BASE);
    CHECK(xir_execution_parameter(probe->owner, site, 0, &formal) == XR_XIR_OK &&
        formal.hidden == (probe->function != 0) && formal.type == actual.type);
    XirExecutionSite forged = *site;
    forged.kind = probe->function ? XIR_EXECUTION_FORMAL : XIR_EXECUTION_CAPTURE_INPUT;
    CHECK(xir_execution_argument(probe->owner, &forged, 0, &actual) == XR_XIR_BAD_STRUCTURE);
    CHECK(xir_execution_parameter(probe->owner, &forged, 0, &formal) == XR_XIR_BAD_STRUCTURE);
    ++probe->count;
    return XR_XIR_OK;
}

static void execution_symbolic_environment_inputs(void) {
    EffectMark baseline = effect_mark();
    XrXirType callable = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode node = {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER,
        .result = XR_XIR_UNIT, .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED};
    XrXirTypes types = {.nodes = &node, .count = 1};
    XrXirInstruction ret = {.op = XR_XIR_RETURN};
    XrXirFunction functions[] = {
        {.parameters = &callable, .parameter_count = 1, .instructions = &ret,
            .instruction_count = 1, .error_type = XR_XIR_NEVER},
        {.parameters = &callable, .parameter_count = 1, .instructions = &ret,
            .instruction_count = 1, .error_type = XR_XIR_NEVER}
    };
    XrXirFunctionIdentity identities[] = {{0}, {.capture_owner = 1, .capture_count = 1}};
    XrXirSourceModule source_module = {0};
    XrXirDeclarations declarations = {.functions = identities, .modules = &source_module, .module_count = 1};
    XrXirModule module = {.types = &types, .functions = functions, .function_count = 2,
        .declarations = &declarations};
    EffectCheckedRoots *roots = NULL;
    CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, NULL, NULL, &roots, true, NULL) == XR_XIR_OK);
    for (uint32_t f = 0; f < 2; ++f) {
        XirExecutionValue value = {f, 0, XIR_EXECUTION_CURRENT_ENVIRONMENT};
        ExecutionInputProbe probe = {roots, f, 0};
        bool complete = false;
        uint32_t remainder = UINT32_MAX;
        CHECK(xir_execution_visit_value_environment_inputs_in(roots, &value, execution_input_oracle,
            &probe, &complete, &remainder) == XR_XIR_OK && complete && !remainder && probe.count == 1);
        probe.count = 0;
        CHECK(xir_execution_visit_value_environment_in(roots, &value, execution_input_oracle,
            &probe, &complete, &remainder) == XR_XIR_OK);
        CHECK(f ? (!complete && remainder == XIR_EXECUTION_REMAINDER_PARAMETER && !probe.count) :
            (complete && !remainder && probe.count == 1));
    }
    effect_checked_roots_free(roots);
    effect_mark_check(baseline);
}

static void execution_callable_result_upper(void) {
    EffectMark baseline = effect_mark();
    XrXirType returned = XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirType factory = returned + 1;
    XrXirTypeNode nodes[] = {
        {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER, .result = XR_XIR_I64,
            .flags = XR_XIR_CALLABLE_ROOT_UNRESOLVED | XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind = XR_XIR_TYPE_CALLABLE, .element = XR_XIR_NEVER, .result = returned,
            .flags = XR_XIR_CALLABLE_ROOT_NONE | XR_XIR_CALLABLE_NO_SUSPEND}
    };
    XrXirTypes types = {.nodes = nodes, .count = 2};
    XrXirInstruction code[] = {
        {.op = XR_XIR_CALL_INDIRECT, .type = returned},
        {.op = XR_XIR_CALL_INDIRECT, .type = XR_XIR_I64, .immediate = 1},
        {.op = XR_XIR_RETURN, .args = {2}}
    };
    XrXirFunction function = {.parameters = &factory, .parameter_count = 1,
        .instructions = code, .instruction_count = 3, .result = XR_XIR_I64, .error_type = XR_XIR_NEVER};
    XrXirModule module = {.types = &types, .functions = &function, .function_count = 1};
    XrXirEffectParameter parameter = {.kind = XR_XIR_EFFECT_PARAMETER_VARIABLE};
    XrXirFunctionEffectContract contract = {.parameters = &parameter, .parameter_count = 1};
    for (uint32_t bounded = 0; bounded < 2; ++bounded) {
        nodes[0].flags = (bounded ? XR_XIR_CALLABLE_ROOT_NONE : XR_XIR_CALLABLE_ROOT_UNRESOLVED) |
            XR_XIR_CALLABLE_NO_SUSPEND;
        EffectCheckedRoots *roots = NULL;
        CHECK(effect_checked_roots_build(&effect_context, (XirEffectInput){&module, NULL, NULL}, &contract, NULL, &roots, true, NULL) == XR_XIR_OK);
        uint32_t pure_factory = 0, mask = UINT32_MAX;
        CHECK(effect_checked_root_mask(roots, roots->function[0].root, &pure_factory, 1, &mask) == XR_XIR_OK);
        CHECK(mask == (bounded ? 0 : XR_XIR_CALLABLE_ROOT_UNRESOLVED));
        effect_checked_roots_free(roots);
        effect_mark_check(baseline);
    }
}

#include "xir_storage_environment_cases.h"
#include "xir_task_binding_cases.h"
#include "xir_view_loan_transport_cases.h"

static void root_unbound_contents_causes(void) {
    uint64_t callee_bits[7 * 2] = {0}, caller_bits[5 * 2] = {0}, other_bits[7 * 2] = {0};
    EffectCheckFunction functions[] = {
        {.first=0, .values=2, .contents=2, .parameters=1, .stride=2,
            .result_contents=4, .root=5, .result=6, .last=6, .declaration=0, .bits=callee_bits},
        {.first=7, .values=1, .contents=8, .stride=2,
            .result_contents=9, .root=10, .result=11, .last=11, .declaration=1, .bits=caller_bits},
        {.first=12, .values=2, .contents=14, .parameters=1, .stride=2,
            .result_contents=16, .root=17, .result=18, .last=18, .declaration=2, .bits=other_bits}
    };
    EffectCheckNode nodes[19] = {0};
    EffectRootWitnesses root_witnesses[19] = {0};
    for (uint32_t n = 0; n < 19; ++n) {
        nodes[n].function = n < 7 ? 0 : n < 12 ? 1 : 2;
        nodes[n].aliases = nodes[n].calls = nodes[n].bindings = nodes[n].captured_writes = UINT32_MAX;
        for (uint32_t bit = 0; bit < EFFECT_ROOT_FACTS; ++bit) nodes[n].reason[bit] = UINT32_MAX;
    }
    EffectCheckedRoots roots = {.resources=effect_context.resources, .functions=3, .nodes=19,
        .function=functions, .node=nodes, .root_witnesses=root_witnesses};
    const EffectCheckFunction *callee = &functions[0], *caller = &functions[1];
    EffectCheckCall call = {.target=callee->root, .protocol=1, .instruction=0};
    effect_check_bits(&roots, callee->root)[0] = UINT64_C(1) << (EFFECT_ROOT_FACTS + 2u * callee->parameters);
    EffectCheckCall other = {.target=functions[2].root, .protocol=1, .instruction=0};
    effect_check_bits(&roots, other.target)[0] = UINT64_C(1) << (EFFECT_ROOT_FACTS + 2u * functions[2].parameters);
    for (uint32_t bound = 1; bound <= 3; ++bound) {
        nodes[callee->contents].bound = (uint8_t)bound;
        nodes[functions[2].contents].bound = (uint8_t)bound;
        nodes[caller->root].closed = 0;
        for (uint32_t bit = 0; bit < EFFECT_ROOT_FACTS; ++bit) nodes[caller->root].reason[bit] = UINT32_MAX;
        effect_check_bits(&roots, caller->root)[0] = 0;
        uint8_t closed = 0;
        CHECK(effect_check_apply(&roots, caller->root, &call, &closed));
        CHECK(closed == bound);
        CHECK(!effect_check_apply(&roots, caller->root, &other, &closed));
        CHECK(!nodes[caller->root].root_seed);
        CHECK(effect_check_evaluate(&roots, caller->root));
        CHECK(nodes[caller->root].closed == bound);
        for (uint32_t bit = 0; bit < 2; ++bit) {
            if (!(bound & (1u << bit))) continue;
            EffectCheckCause cause = {0};
            CHECK(nodes[caller->root].reason[bit] == caller->root);
            CHECK(effect_checked_first_cause(&roots, caller->root, NULL, 0, bit != 0, &cause) == XR_XIR_OK);
            CHECK(cause.function == caller->declaration && cause.witness.cause == XR_XIR_ROOT_CAUSE_INDIRECT);
            CHECK(cause.witness.callee == callee->declaration && cause.witness.slot == 0);
        }
    }
}

#include "xir_callback_entry_cases.h"
#include "xir_effect_conversion_cases.h"
#include "xir_storage_workspace_cases.h"

/* A valid parallel callback must not hide an already deferred lifetime
 * diagnostic when declaration checks run before publication. */
static void parallel_pending_declaration(void) {
    EffectMark before = effect_mark();
    XrCompilerSession *session = NULL;
    CHECK(xr_compile_session_new(effect_context.resources, &session) == XR_COMPILE_RESOURCE_OK);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, XR_ROOT_EFFECT_FIXTURES};
    XrXirSourceRequest request = {session, XR_ROOT_EFFECT_FIXTURES "/parallel_view.xr",
        &authority, &effect_context, XR_ROOT_EFFECT_STDLIB, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    XrXirSourceResult source = {0};
    XrXirSourceDiagnostic problem = {0};
    XrXirStatus admission = xr_xir_compile_source_check(&request, &source, &problem, NULL);
    if (admission != XR_XIR_OK) fprintf(stderr, "parallel source %u: %s\n", (unsigned)admission, problem.message);
    CHECK(admission == XR_XIR_OK);
    XirEffectInput input = {&source.checked->module, source.checked->construction, NULL};
    XrXirEffects *pending = NULL, *output = NULL;
    XrXirDiagnostic location = {0};
    EffectLifetimePreparation prepare = {0};
    CHECK(xr_xir_escape_builder_new(&effect_context, input.module, NULL, NULL, &prepare.builder) == XR_XIR_OK);
    XrXirRootRefiner refiner = {.context = &prepare, .observe = effect_lifetime_observe,
        .points = effect_lifetime_points, .prepare = effect_lifetime_finish};
    CHECK(xir_effects_prepare_verified_input(&effect_context, input, &refiner, &pending, &location) == XR_XIR_OK);
    XrXirDiagnostic deferred = {XR_XIR_UNRESOLVED, root_find(input.module, "main"), 0, 0,
        XR_XIR_DIAGNOSTIC_VIEW_NO_SOURCE, 0};
    CHECK(xir_effects_defer_lifetime(&effect_context, pending, &deferred) == XR_XIR_OK);
    XrXirStatus status = xir_effects_finish_prepared_input(&effect_context, input, &refiner, &pending, &output, &location);
    xr_xir_escape_builder_free(prepare.builder);
    if (status != XR_XIR_UNRESOLVED) fprintf(stderr, "parallel pending status=%u reason=%u f=%u i=%u\n",
        (unsigned)status, (unsigned)location.reason, location.function, location.instruction);
    CHECK(status == XR_XIR_UNRESOLVED && !pending && !output);
    CHECK(location.status == deferred.status && location.reason == deferred.reason &&
        location.function == deferred.function && location.instruction == deferred.instruction);
    xr_xir_compile_source_result_free(&source);
    xr_compile_session_free(session);
    effect_mark_check(before);
}

/* With the same result type a factory checks its own error bound and a
 * generator checks the bound of the Iterator it advances. */
static void declared_body_errors(void) {
    EffectMark baseline = effect_mark();
    XrXirType parameter = XR_XIR_ERROR;
    XrXirTypeNode iterator = {.kind = XR_XIR_TYPE_ITERATOR, .element = XR_XIR_I64, .result = XR_XIR_ERROR};
    XrXirTypes types = {.nodes = &iterator, .count = 1};
    XrXirInstruction raise_error = {.op = XR_XIR_THROW, .args = {0}};
    XrXirBlock block = {.count = 1};
    XrXirFunction body = {.parameters = &parameter, .parameter_count = 1,
        .result = XR_XIR_CONSTRUCTED_TYPE_BASE, .error_type = XR_XIR_NEVER,
        .blocks = &block, .block_count = 1, .instructions = &raise_error, .instruction_count = 1};
    XrXirFunctionIdentity identity = {0};
    XrXirDeclarations declarations = {.functions = &identity};
    XrXirModule module = {.stage = XR_XIR_BUILT, .functions = &body, .function_count = 1,
        .declarations = &declarations, .types = &types};
    CHECK(xir_compile_local_errors_verify(&effect_context, &module, NULL) == XR_XIR_BAD_TYPE);
    identity.promises = XR_XIR_FUNCTION_GENERATOR;
    CHECK(xir_compile_local_errors_verify(&effect_context, &module, NULL) == XR_XIR_OK);
    iterator.result = XR_XIR_NEVER;
    CHECK(xir_compile_local_errors_verify(&effect_context, &module, NULL) == XR_XIR_BAD_TYPE);
    body.result = XR_XIR_I64;
    CHECK(xir_compile_local_errors_verify(&effect_context, &module, NULL) == XR_XIR_BAD_TYPE);
    identity.promises = 0;
    body.error_type = XR_XIR_ERROR;
    CHECK(xir_compile_local_errors_verify(&effect_context, &module, NULL) == XR_XIR_OK);
    effect_mark_check(baseline);
}

static void control_summary_kernel(void) {
    const uint32_t count = 8193;
    XrXirFunction *functions = xr_calloc(count, sizeof(*functions));
    XrXirInstruction (*rows)[2] = xr_calloc(count, sizeof(*rows));
    XrXirBlock *blocks = xr_calloc(count, sizeof(*blocks));
    CHECK(functions && rows && blocks);
    for (uint32_t f = 0; f < count; ++f) {
        rows[f][0] = (XrXirInstruction){.op = XR_XIR_CALL, .immediate = f + 1};
        rows[f][1] = (XrXirInstruction){.op = XR_XIR_RETURN};
        blocks[f] = (XrXirBlock){.count = 2};
        functions[f] = (XrXirFunction){.name = "f", .name_length = 1, .error_type = XR_XIR_NEVER,
            .blocks = &blocks[f], .block_count = 1, .instructions = rows[f], .instruction_count = 2};
    }
    rows[count - 1][0] = (XrXirInstruction){.op = XR_XIR_TASK_YIELD};
    XrXirModule module = {.stage = XR_XIR_BUILT, .functions = functions, .function_count = count};
    EffectControlSummary *summary = NULL;
    EffectMark baseline = effect_mark();
    CHECK(root_control_summary_build(&effect_context, &module, NULL, &summary) == XR_XIR_OK);
    for (uint32_t f = 0; f < count; ++f) {
        CHECK(effect_control_rows(summary)[f].facts.suspend == XR_XIR_EFFECT_MAY);
        CHECK(module.functions[f].error_type == XR_XIR_NEVER);
        CHECK(!effect_control_rows(summary)[f].facts.suspend_conditional);
        CHECK(effect_control_rows(summary)[f].witness.distance == count - f - 1);
    }
    EffectControlSummary *occupied = summary;
    size_t before = attempts;
    CHECK(root_control_summary_build(&effect_context, &module, NULL, &occupied) == XR_XIR_BAD_STRUCTURE);
    CHECK(occupied == summary && attempts == before);
    xr_compile_resources_free(summary);
    effect_mark_check(baseline);

    module.function_count = 4;
    rows[2][0].immediate = 0;
    rows[3][0].immediate = 3;
    summary = NULL;
    CHECK(root_control_summary_build(&effect_context, &module, NULL, &summary) == XR_XIR_OK);
    for (uint32_t f = 0; f < 4; ++f) CHECK(effect_control_rows(summary)[f].facts.suspend == XR_XIR_EFFECT_NONE);
    xr_compile_resources_free(summary);

    XrXirInstruction terminal[3] = {
        {.op = XR_XIR_CALL}, {.op = XR_XIR_TASK_YIELD}, {.op = XR_XIR_RETURN}
    };
    functions[2].instructions = terminal;
    functions[2].instruction_count = blocks[2].count = 3;
    summary = NULL;
    attempts = 0;
    CHECK(root_control_summary_build(&effect_context, &module, NULL, &summary) == XR_XIR_OK);
    size_t sites = attempts;
    for (uint32_t f = 0; f < 4; ++f)
        CHECK(effect_control_rows(summary)[f].facts.suspend == (f < 3 ? XR_XIR_EFFECT_MAY : XR_XIR_EFFECT_NONE));
    CHECK(effect_control_rows(summary)[0].witness.callee == 1 && effect_control_rows(summary)[0].witness.distance == 2);
    xr_compile_resources_free(summary);
    effect_mark_check(baseline);
    for (size_t point = 0; point < sites; ++point) {
        summary = NULL;
        attempts = 0;
        injected = false;
        fail_at = point;
        CHECK(root_control_summary_build(&effect_context, &module, NULL, &summary) == XR_XIR_OUT_OF_MEMORY);
        CHECK(injected && !summary);
        fail_at = SIZE_MAX;
        effect_mark_check(baseline);
    }
    XrXirCompileContext finite = effect_owner_new((XrCompileResourceLimits){XR_COMPILE_MEMORY_FINITE, 128, true});
    uint64_t held = effect_stats(&finite).held_bytes;
    summary = NULL;
    CHECK(root_control_summary_build(&finite, &module, NULL, &summary) == XR_XIR_MEMORY_LIMIT && !summary);
    effect_owner_free(&finite, held);
    effect_mark_check(baseline);

    summary = NULL;
    CHECK(root_control_summary_build(&effect_context, &module, NULL, &summary) == XR_XIR_OK);
    memset(functions, 0xCE, count * sizeof(*functions));
    memset(rows, 0xCE, count * sizeof(*rows));
    memset(terminal, 0xCE, sizeof(terminal));
    xr_free(functions);
    xr_free(rows);
    xr_free(blocks);
    CHECK(effect_control_rows(summary)[0].facts.suspend == XR_XIR_EFFECT_MAY && effect_control_rows(summary)[0].witness.callee == 1);
    xr_compile_resources_free(summary);
    effect_mark_check(baseline);
    printf("control summaries: iterative long chain, seeded/unseeded SCC, %zu allocation failures and detached owner PASS\n", sites);
}

int main(int argc, char **argv) {
    CHECK(argc == 1 || (argc == 2 && (!strcmp(argv[1], "--control-summary") ||
        !strcmp(argv[1], "--source-storage") || !strcmp(argv[1], "--lifetimes") || !strcmp(argv[1], "--cleanup-flow") ||
        !strcmp(argv[1], "--conversion") ||
        !strcmp(argv[1], "--module-borrows") || !strcmp(argv[1], "--module-export") ||
        !strcmp(argv[1], "--preparation-locations") || !strcmp(argv[1], "--entry-footprint") ||
        !strcmp(argv[1], "--indirect-bindings"))));
    effect_case_begin();
    if (argc==2 && !strcmp(argv[1],"--indirect-bindings")) {
        indirect_callable_binding_cases(); effect_case_end(); return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--preparation-locations")) {
        preparation_failure_locations(); effect_case_end(); return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--module-export")) {
        module_effect_export_cases(); effect_case_end(); return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--module-borrows")) {
        module_borrow_owner_cases(); effect_case_end(); return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--conversion")) {
        conversion_owner_cases(); effect_case_end(); return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--lifetimes")) {
        root_lifetime_classes();
        closure_placement_ownership(); effect_case_end(); return 0;
    }
    if (argc==2 && !strcmp(argv[1],"--cleanup-flow")) {
        cleanup_flow_cases(); effect_case_end(); return 0;
    }
    /* The aggregate preserves its original order. Each selected process owns
     * its own ledger and retains every probe's complete failure replay. */
    static const struct {
        void (*run)(void);
        bool control;
    } probes[] = {
        {preparation_failure_locations,false},
        {module_effect_export_cases,false},
        {cleanup_flow_cases,false},
        {closure_placement_ownership,false},
        {root_lifetime_classes,false},
        {module_interface_lifetime,false},
        {direct_root_equations,true},
        {generic_resource_failures,false},
        {storage_workspace_ownership,false},
        {storage_anchor_cases,false},
        {captured_cell_bound_types,false},
        {stored_environment_ownership,false},
        {entry_footprint_ownership,false},
        {result_environment_ownership,false},
        {conversion_owner_cases,false},
        {callback_entry_owner_cases,false},
        {callback_receiver_owner_cases,false},
        {root_unbound_contents_causes,false},
        {view_loan_transport_cases,false},
        {checkpoint_cases,true},
        {control_summary_detached,true},
        {control_modules_close_in_dependency_order,true},
        {deferred_formula_projection,true},
        {module_selected_call_cause,true},
        {module_selected_parameter_cause,true},
        {module_search_workspace,true},
        {module_search_siblings,true},
        {module_interleaved_call_sites,true},
        {module_argument_call_sites,true},
        {module_resume_arguments,true},
        {suspension_call_edges,true},
        {suspension_parameter_equations,true},
        {suspension_wide_terms,true},
        {iterator_plan_owners,true},
        {suspension_last_cell,true},
        {suspension_reason_order,true},
        {suspension_dependency_reclosure,true},
        {execution_site_order,false},
        {execution_origin_namespaces,false},
        {restriction_owner_relocation,false},
        {stored_lifetime_ownership,false},
        {task_transfer_ownership,false},
        {scoped_task_transfer_ownership,false},
        {task_binding_exits,false},
        {c_callable_parameter_equations,true},
        {point_request_failure,false},
        {execution_instance_parameters,false},
        {execution_storable_boundaries,false},
        {execution_cell_input_boundaries,false},
        {execution_symbolic_environment_inputs,false},
        {execution_callable_result_upper,false},
        {signal_escaping_contracts,false},
        {storage_environment_guard_cases,false},
        {declared_body_errors,true},
        {parallel_pending_declaration,true},
        {control_summary_kernel,true},
        {local_error_atom_cases,true},
        {indirect_callable_binding_cases,false},
    };
    bool control_only = argc==2 && !strcmp(argv[1],"--control-summary");
    bool entry_only = argc==2 && !strcmp(argv[1],"--entry-footprint");
    bool storage_only = argc==2 && !strcmp(argv[1],"--source-storage");
    const char *progress_setting=getenv("XR_TEST_PROGRESS");
    bool progress=progress_setting && !strcmp(progress_setting,"1");
    for (size_t p=0;p<sizeof(probes)/sizeof(probes[0]);++p)
        if (entry_only ? probes[p].run==entry_footprint_ownership :
            (argc==1 || probes[p].control==control_only) &&
            (!storage_only || (probes[p].run!=entry_footprint_ownership &&
                probes[p].run!=indirect_callable_binding_cases))) {
            clock_t started=0;
            if (progress) {
                started=clock();
                fprintf(stderr,"[xir-test] probe[%zu/%zu] BEGIN control=%u ticks=%lld clock_rate=%lld\n",p,
                    sizeof(probes)/sizeof(probes[0]),(unsigned)probes[p].control,
                    (long long)started,(long long)CLOCKS_PER_SEC);
                fflush(stderr);
            }
            probes[p].run();
            if (progress) {
                clock_t finished=clock();
                long long elapsed=started!=(clock_t)-1 && finished!=(clock_t)-1 && finished>=started ?
                    (long long)(finished-started) : -1;
                fprintf(stderr,"[xir-test] probe[%zu/%zu] END control=%u ticks=%lld elapsed_ticks=%lld\n",p,
                    sizeof(probes)/sizeof(probes[0]),(unsigned)probes[p].control,(long long)finished,elapsed);
                fflush(stderr);
            }
        }
    effect_case_end();
    return 0;
}
