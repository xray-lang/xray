/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_callable_root_bounds.c - Literal contracts, true bodies and resources
 */
#include "xir/xxir_checked.h"
#include "xir/xxir_effects.h"
#include "types/xty_pool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1); } } while(0)
#include "xir_callable_root_owner.h"
#include "xir/xxir_effects.c"
#include "xir_callable_root_fixture.h"
#include "xir_callable_root_interfaces.h"
#include "xir_callable_root_packet.h"
_Static_assert(XR_XIR_CALLABLE_NO_SUSPEND==1 && XR_XIR_CALLABLE_ROOT_NONE==2 &&
    XR_XIR_CALLABLE_ROOT_REQUIRED==4 && XR_XIR_CALLABLE_ROOT_UNRESOLVED==8 &&
    XR_XIR_CALLABLE_ROOT_PINNED==64 && XR_XIR_CALLABLE_ROOT_MASK==78,
    "The closed bound bit assignments are one contract");

static void bound_matrix(void) {
    /* Root bounds in the order none, root, unresolved, root and unresolved,
     * pinned, pinned and unresolved. A receiver accepts anything once it is
     * unresolved, and otherwise a known bound whose thread requirement is no
     * higher than its own: none, then a pinned thread, then the root. */
    static const uint32_t admitted_flags[]={2,3,4,5,8,9,12,13,64,65,72,73};
    static const uint32_t root[]={2,4,8,12,64,72};
    static const bool compatible[6][6]={
        {true,true,true,true,true,true},{false,true,true,true,false,true},
        {false,false,true,true,false,true},{false,false,true,true,false,true},
        {false,true,true,true,true,true},{false,false,true,true,false,true}};
    static const uint32_t joins[6][6]={
        {2,4,8,12,64,72},{4,4,12,12,4,12},{8,12,8,12,72,72},
        {12,12,12,12,12,12},{64,4,72,12,64,72},{72,12,72,12,72,72}};
    uint32_t accepted=0, rejected=0;
    XrXirCompileContext context=bound_owner(bound_caps());
    for(uint32_t flags=0;flags<128;++flags) {
        if (flags & (XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI)) continue;
        bool admitted=false;
        for (size_t i=0;i<sizeof(admitted_flags)/sizeof(admitted_flags[0]);++i) admitted|=admitted_flags[i]==flags;
        XrXirTypeNode node={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=flags};
        XrXirTypes types={&node,1,NULL,NULL};
        CHECK(xr_xir_callable_flags_valid(flags)==admitted);
        CHECK(xr_xir_compile_types_structure_verify(&context,&types)==(admitted?XR_XIR_OK:XR_XIR_BAD_TYPE));
    }
    for(uint32_t a=0;a<6;++a)for(uint32_t b=0;b<6;++b)for(uint32_t sn=0;sn<2;++sn)for(uint32_t tn=0;tn<2;++tn) {
        uint32_t source=root[a]|sn,target=root[b]|tn;
        bool allowed=compatible[a][b] && (!tn || sn);
        CHECK(xr_xir_callable_flags_compatible(source,target)==allowed);
        XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=source},
            {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=target}};
        XrXirTypes types={nodes,source==target?1u:2u,NULL,NULL};
        CHECK(xr_xir_compile_types_structure_verify(&context,&types)==XR_XIR_OK);
        XrXirType receive=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+(source==target?0:1));
        CHECK(xr_xir_compile_callable_weakening(&context,&types,XR_XIR_CONSTRUCTED_TYPE_BASE,receive)==
            (allowed?XR_XIR_OK:XR_XIR_BAD_TYPE));
        if (allowed) ++accepted; else ++rejected;
        uint32_t joined=UINT32_MAX;
        CHECK(xr_xir_callable_flags_join(source,target,&joined));
        CHECK(joined==(joins[a][b]|(sn&tn)));
        CHECK(xr_xir_callable_thread_accepts(source & XR_XIR_CALLABLE_ROOT_FACTS, target) == compatible[a][b]);
    }
    CHECK(accepted==72 && rejected==72);
    /* A body can require both main and pinned, and still lack a proof.
     * A signature stores the stronger level and the proof independently. */
    static const uint32_t facts[] = {0, 4, 8, 12, 64, 72, 68, 76};
    static const uint32_t row[] = {0, 1, 2, 3, 4, 5, 1, 3};
    for (uint32_t flags = 0; flags < 256; ++flags) {
        uint32_t target = 0;
        while (target < 6 && (flags & XR_XIR_CALLABLE_ROOT_MASK) != root[target]) ++target;
        bool valid = target < 6 && (!(flags & XR_XIR_CALLABLE_SENDABLE) || !target) &&
            (!(flags & XR_XIR_CALLABLE_C_ABI) || ((flags & XR_XIR_CALLABLE_NO_SUSPEND) &&
                !(flags & XR_XIR_CALLABLE_REST)));
        CHECK(xr_xir_callable_flags_valid(flags) == valid);
        for (size_t i = 0; i < sizeof(facts) / sizeof(*facts); ++i) {
            CHECK(xr_xir_callable_thread_bound(facts[i]) == root[row[i]]);
            CHECK(xr_xir_callable_thread_accepts(facts[i], flags) ==
                (valid && compatible[row[i]][target]));
        }
        /* A descriptor marker or an unrelated bit is not a body proof. */
        const uint32_t invalid[] = {XR_XIR_CALLABLE_ROOT_NONE, XR_XIR_CALLABLE_SENDABLE, UINT32_MAX};
        for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
            CHECK(!xr_xir_callable_thread_accepts(invalid[i], flags));
    }
    uint32_t transferable = XR_XIR_CALLABLE_ROOT_NONE | XR_XIR_CALLABLE_SENDABLE;
    CHECK(xr_xir_callable_flags_valid(transferable));
    CHECK(!xr_xir_callable_flags_valid(XR_XIR_CALLABLE_ROOT_REQUIRED | XR_XIR_CALLABLE_SENDABLE));
    CHECK(!xr_xir_callable_flags_valid(XR_XIR_CALLABLE_ROOT_UNRESOLVED | XR_XIR_CALLABLE_SENDABLE));
    CHECK(xr_xir_callable_flags_compatible(transferable, XR_XIR_CALLABLE_ROOT_NONE));
    CHECK(!xr_xir_callable_flags_compatible(XR_XIR_CALLABLE_ROOT_NONE, transferable));
    uint32_t common;
    CHECK(xr_xir_callable_flags_join(transferable, transferable, &common) && common == transferable);
    CHECK(xr_xir_callable_flags_join(transferable, XR_XIR_CALLABLE_ROOT_NONE, &common) &&
        common == XR_XIR_CALLABLE_ROOT_NONE);
    uint32_t untouched=71;
    CHECK(!xr_xir_callable_flags_valid(34));
    CHECK(!xr_xir_callable_flags_join(0,2,&untouched) && untouched==71);
    CHECK(!xr_xir_callable_flags_join(2,1,&untouched) && untouched==71);
    CHECK(!xr_xir_callable_flags_join(2,2,NULL));
    CHECK(xr_xir_compile_callable_weakening(NULL,NULL,XR_XIR_UNIT,XR_XIR_UNIT)==XR_XIR_BAD_STRUCTURE);
    bound_owner_free(&context);
}
static void bound_nested(void) {
    XrXirCompileContext context=bound_owner(bound_caps());
    XrXirCallableParameter parameters[]={{XR_XIR_CONSTRUCTED_TYPE_BASE,0,0},
        {(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1),0,0}};
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=2},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=4},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.parameters=&parameters[0],.parameter_count=1,.result=XR_XIR_I64,.flags=3},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.parameters=&parameters[1],.parameter_count=1,.result=XR_XIR_I64,.flags=8}};
    XrXirTypes types={nodes,4,NULL,NULL};
    CHECK(xr_xir_compile_types_structure_verify(&context,&types)==XR_XIR_OK);
    CHECK(xr_xir_compile_callable_weakening(&context,&types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+2),
        (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+3))==XR_XIR_BAD_TYPE);
    nodes[3].parameters=&parameters[0];nodes[3].result=XR_XIR_BOOL;
    CHECK(xr_xir_compile_callable_weakening(&context,&types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+2),
        (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+3))==XR_XIR_BAD_TYPE);
    nodes[3].result=XR_XIR_I64;parameters[1].type=parameters[0].type;parameters[1].mode=1;nodes[3].parameters=&parameters[1];
    CHECK(xr_xir_compile_callable_weakening(&context,&types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+2),
        (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+3))==XR_XIR_BAD_TYPE);
    bound_owner_free(&context);
}
static void bound_c_callable_types(void) {
    XrXirCompileContext context = bound_owner(bound_caps());
    const uint32_t ordinary = XR_XIR_CALLABLE_NO_SUSPEND | XR_XIR_CALLABLE_ROOT_NONE;
    const uint32_t callback = ordinary | XR_XIR_CALLABLE_C_ABI;
    XrXirTypeNode nodes[] = {
        {.kind=XR_XIR_TYPE_CALLABLE, .element=XR_XIR_NEVER, .result=XR_XIR_I64, .flags=ordinary},
        {.kind=XR_XIR_TYPE_CALLABLE, .element=XR_XIR_NEVER, .result=XR_XIR_I64, .flags=callback}
    };
    XrXirTypes types = {nodes, 2, NULL, NULL};
    CHECK(xr_xir_compile_types_structure_verify(&context, &types) == XR_XIR_OK);
    CHECK(!xr_xir_type_is_c_callable(&types, XR_XIR_CONSTRUCTED_TYPE_BASE));
    CHECK(xr_xir_type_is_c_callable(&types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + 1)));
    CHECK(!xr_xir_type_is_c_callable(&types, XR_XIR_I64));
    CHECK(!xr_xir_callable_flags_compatible(ordinary, callback));
    CHECK(!xr_xir_callable_flags_compatible(callback, ordinary));
    CHECK(xr_xir_callable_thread_accepts(0, callback));
    CHECK(!xr_xir_callable_thread_accepts(XR_XIR_CALLABLE_ROOT_REQUIRED, callback));
    CHECK(!xr_xir_callable_thread_accepts(XR_XIR_CALLABLE_ROOT_PINNED, callback));
    uint32_t joined = 71;
    CHECK(!xr_xir_callable_flags_join(ordinary, callback, &joined) && joined == 71);
    CHECK(xr_xir_callable_flags_join(callback, callback, &joined) && joined == callback);
    nodes[1].element = XR_XIR_ERROR;
    CHECK(xr_xir_compile_types_structure_verify(&context, &types) == XR_XIR_BAD_TYPE);
    nodes[1].element = XR_XIR_NEVER;
    nodes[1].flags = callback & ~XR_XIR_CALLABLE_NO_SUSPEND;
    CHECK(xr_xir_compile_types_structure_verify(&context, &types) == XR_XIR_BAD_TYPE);
    CHECK(!xr_xir_callable_flags_valid(callback | XR_XIR_CALLABLE_REST));
    bound_owner_free(&context);
}
static void bound_c_callable_packet(bool transferable) {
    XrXirCompileContext context = bound_owner(bound_caps());
    XrXirInstruction unit = {.op=XR_XIR_RETURN};
    XrXirInstruction pure[] = {
        {.op=XR_XIR_CONST_INT, .type=XR_XIR_I64, .immediate=3},
        {.op=XR_XIR_RETURN, .args={0, 0}}
    };
    XrXirInstruction reference[] = {
        {.op=XR_XIR_FUNCTION_REF, .type=XR_XIR_CONSTRUCTED_TYPE_BASE, .immediate=2},
        {.op=XR_XIR_CONST_INT, .type=XR_XIR_I64},
        {.op=XR_XIR_RETURN, .args={1, 0}}
    };
    XrXirBlock one = {.count=1}, two = {.count=2}, three = {.count=3};
    XrXirFunction functions[] = {
        {.name="init", .name_length=4, .result=XR_XIR_UNIT, .blocks=&one, .block_count=1,
         .instructions=&unit, .instruction_count=1, .error_type=XR_XIR_NEVER},
        {.name="main", .name_length=4, .result=XR_XIR_I64, .blocks=&three, .block_count=1,
         .instructions=reference, .instruction_count=3, .error_type=XR_XIR_NEVER},
        {.name="leaf", .name_length=4, .result=XR_XIR_I64, .blocks=&two, .block_count=1,
         .instructions=pure, .instruction_count=2, .error_type=XR_XIR_NEVER}
    };
    XrXirTypeNode node = {.kind=XR_XIR_TYPE_CALLABLE, .element=XR_XIR_NEVER, .result=XR_XIR_I64,
        .flags=XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_NO_SUSPEND | XR_XIR_CALLABLE_ROOT_NONE};
    if (transferable) node.flags |= XR_XIR_CALLABLE_SENDABLE;
    XrXirTypes types = {&node, 1, NULL, NULL};
    XrXirFunctionIdentity identities[3] = {{0}};
    identities[2].promises = XR_XIR_FUNCTION_NO_SUSPEND;
    XrXirSourceModule source = {.name="cfn", .name_length=3};
    XrXirDeclarations declarations = {.modules=&source, .module_count=1, .functions=identities,
        .entry_function=1};
    XrXirModule built = {XR_XIR_BUILT, functions, 3, &declarations, NULL, &types, NULL, XR_XIR_PROGRAM, NULL};
    XrXirArtifact *checked = NULL, *decoded = NULL;
    XrXirDiagnostic diagnostic = {0};
    XrXirStatus status = xir_fixture_check(&context, &built, &checked, &diagnostic);
    if (status != XR_XIR_OK)
        fprintf(stderr, "C callback fixture status%u f%u b%u i%u\n", status,
            diagnostic.function, diagnostic.block, diagnostic.instruction);
    CHECK(status == XR_XIR_OK && checked);
    XrXirCheckedPacket packet = {0};
    CHECK(xr_xir_compile_checked_write(checked, &packet, &diagnostic) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_read(&context, packet.bytes, packet.length, &decoded, &diagnostic) == XR_XIR_OK);
    const XrXirModule *received = xr_xir_compile_artifact_module(decoded);
    CHECK(received && xr_xir_type_is_c_callable(received->types, XR_XIR_CONSTRUCTED_TYPE_BASE));
    CHECK(xr_xir_callable_signature(received->types, XR_XIR_CONSTRUCTED_TYPE_BASE)->flags == node.flags);
    xr_xir_compile_artifact_free(decoded);
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_artifact_free(checked);
    bound_owner_free(&context);
}
static void bound_facts(void) {
    static const bool expected[13][2]={{true,false},{false,false},{true,false},{false,false},
        {false,false},{false,false},{false,false},{true,false},{false,true},{true,true},
        {true,true},{false,true},{false,true}};
    XrXirCompileContext context=bound_owner(bound_caps());XrXirArtifact *checked=NULL;XrXirDiagnostic diagnostic={0};
    XrXirStatus status=bound_fixture(&context,0,3,&checked,&diagnostic);
    if(status!=XR_XIR_OK)fprintf(stderr,"bound fixture status%u f%u b%u i%u\n",status,diagnostic.function,diagnostic.block,diagnostic.instruction);
    CHECK(status==XR_XIR_OK && checked);
    XrXirEffects *effects=NULL;CHECK(xr_xir_compile_effects_analyze(checked,&effects)==XR_XIR_OK && effects);
    for(uint32_t f=0;f<13;++f) {
        XrXirEffectFacts actual_read=xr_xir_effects_read(effects,f);
        const EffectCheckNode *body = effect_declaration_body(&context, effects, f, NULL);
        CHECK(actual_read.status == XR_XIR_OK && body);
        CHECK(!!(body->closed & EFFECT_ROOT_REQUIRED) == expected[f][0] &&
            !!(body->closed & EFFECT_ROOT_UNRESOLVED) == expected[f][1]);
        XrXirRootCauseTrace *origins = NULL;
        CHECK(xr_xir_compile_root_cause_trace_copy(&context, effects, f, &origins) == XR_XIR_OK && origins);
        for (unsigned c = 0; c < 2; ++c) {
            uint32_t count = UINT32_MAX;
            const XrXirRootCauseStep *steps = xr_xir_root_cause_trace_steps(origins, (XrXirRootChain)c, &count);
            CHECK((steps != NULL) == expected[f][c] && (count != 0) == expected[f][c]);
            if (f == 9) CHECK(count == 1 && steps[0].cause == XR_XIR_ROOT_CAUSE_INDIRECT &&
                steps[0].function == f && steps[0].instruction == 0 && !steps[0].distance);
        }
        xr_xir_compile_root_cause_trace_free(origins);
    }
    CHECK(xr_xir_effects_read(effects,12).control.suspend==XR_XIR_EFFECT_NONE);
    size_t first = bound_attempts;
    XrXirRootCauseTrace *trace = NULL;
    uint64_t start_bytes = bound_stats(&context).allocated_bytes;
    CHECK(xr_xir_compile_root_cause_trace_copy(&context, effects, 10, &trace) == XR_XIR_OK && trace);
    printf("relay diagnostic: %u nodes, %llu bytes allocated\n", effects->checked_roots->nodes,
        (unsigned long long)(bound_stats(&context).allocated_bytes - start_bytes));
    size_t sites = bound_attempts - first;
    CHECK(sites);
    BoundMark mark = bound_mark();
    XrCompileResourceStats before=bound_stats(&context);
    CHECK(xr_xir_compile_root_cause_trace_copy(&context, effects, 10, &trace) == XR_XIR_BAD_STRUCTURE);
    CHECK(xr_xir_compile_effects_analyze(checked,&effects)==XR_XIR_BAD_STRUCTURE);
    XrCompileResourceStats after=bound_stats(&context);CHECK(before.allocation_count==after.allocation_count && before.allocated_bytes==after.allocated_bytes);
    for (size_t site = 0; site < sites; ++site) {
        XrXirRootCauseTrace *failed = NULL;
        bound_injected = false;
        bound_fail_at = bound_attempts + site;
        status = xr_xir_compile_root_cause_trace_copy(&context, effects, 10, &failed);
        bound_fail_at = SIZE_MAX;
        CHECK(status == XR_XIR_OUT_OF_MEMORY && bound_injected && !failed);
        bound_balanced(mark);
        CHECK(bound_stats(&context).held_bytes == before.held_bytes);
    }
    /* The first chain is valid. A cycle in the second one must still
     * leave the receiver empty and release the traversal workspace. */
    EffectCheckedRoots *roots = effects->checked_roots;
    uint32_t inner = roots->function[9].root;
    uint32_t saved = roots->node[inner].reason[XR_XIR_ROOT_CHAIN_UNRESOLVED];
    roots->node[inner].reason[XR_XIR_ROOT_CHAIN_UNRESOLVED] = roots->function[10].root;
    XrXirRootCauseTrace *cycle = NULL;
    CHECK(xr_xir_compile_root_cause_trace_copy(&context, effects, 10, &cycle) == XR_XIR_BAD_STRUCTURE);
    CHECK(!cycle && bound_stats(&context).held_bytes == before.held_bytes);
    bound_balanced(mark);
    roots->node[inner].reason[XR_XIR_ROOT_CHAIN_UNRESOLVED] = saved;
    xr_xir_compile_effects_free(effects);xr_xir_compile_artifact_free(checked);
    xr_compile_resources_release(context.resources);context=(XrXirCompileContext){0};
    uint32_t absent = UINT32_MAX;
    CHECK(!xr_xir_root_cause_trace_steps(NULL, XR_XIR_ROOT_CHAIN_ROOT, &absent) && absent == UINT32_MAX);
    CHECK(!xr_xir_root_cause_trace_steps(trace, (XrXirRootChain)3, &absent) && absent == UINT32_MAX);
    CHECK(!xr_xir_root_cause_trace_steps(trace, XR_XIR_ROOT_CHAIN_PINNED, &absent) && !absent);
    for(uint32_t chain=0;chain<2;++chain) {
        uint32_t count=0;const XrXirRootCauseStep *steps=xr_xir_root_cause_trace_steps(trace,chain!=0,&count);
        CHECK(steps && count==2 && steps[0].function==10 && steps[0].instruction==0 && steps[0].callee==9 && steps[0].distance==1);
        CHECK(steps[0].cause==XR_XIR_ROOT_CAUSE_CALL && steps[1].function==9 && steps[1].instruction==0 && steps[1].distance==0);
        CHECK(steps[1].cause==XR_XIR_ROOT_CAUSE_INDIRECT && steps[1].callee==UINT32_MAX && steps[1].slot==UINT32_MAX);
    }
    xr_xir_compile_root_cause_trace_free(trace);
}
static void bound_false_advertisements(void) {
    XrXirCompileContext context=bound_owner(bound_caps());XrXirArtifact *checked=NULL;XrXirDiagnostic diagnostic={0};
    CHECK(bound_fixture(&context,0,2,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
    CHECK(diagnostic.function==4 && diagnostic.instruction==0);
    CHECK(bound_fixture(&context,1,11,&checked,&diagnostic)==XR_XIR_BAD_TYPE && !checked);
    CHECK(diagnostic.function==4 && diagnostic.instruction==0);
    CHECK(bound_fixture(&context,2,2,&checked,&diagnostic)==XR_XIR_OK && checked);
    xr_xir_compile_artifact_free(checked);bound_owner_free(&context);
}
static XrXirStatus bound_physical_call(void *context,const XirExecutionSite *site) {
    uint32_t *count=context;
    if (site->function==11 && site->instruction==2 && site->declaration==2 &&
        site->protocol==2 && !site->unresolved) ++*count;
    return XR_XIR_OK;
}
static void bound_weak_execution(void) {
    XrXirCompileContext context=bound_owner(bound_caps());XrXirArtifact *checked=NULL;
    XrXirDiagnostic diagnostic={0};
    CHECK(bound_fixture_build(&context,0,3,true,&checked,&diagnostic)==XR_XIR_OK && checked);
    XrXirEffects *effects=NULL;CHECK(xr_xir_compile_effects_analyze(checked,&effects)==XR_XIR_OK);
    XrXirEffectFacts facts=xr_xir_effects_read(effects,11);
    const EffectCheckNode *body = effect_declaration_body(&context, effects, 11, NULL);
    CHECK(facts.status == XR_XIR_OK && body && !(body->closed & EFFECT_ROOT_REQUIRED) &&
        (body->closed & EFFECT_ROOT_UNRESOLVED));
    CHECK(facts.control.suspend==XR_XIR_EFFECT_UNKNOWN);
    uint32_t calls=0;
    CHECK(xir_execution_visit_calls(effects->checked_roots,bound_physical_call,&calls)==XR_XIR_OK && calls==1);
    xr_xir_compile_effects_free(effects);xr_xir_compile_artifact_free(checked);bound_owner_free(&context);
}
typedef struct BoundPoll { size_t count, stop; } BoundPoll;
static bool bound_cancel(const void *opaque) {
    BoundPoll *poll=(BoundPoll *)opaque;
    return ++poll->count==poll->stop;
}
static void bound_reference_pass(void) {
    XrXirCompileContext context=bound_owner(bound_caps());
    XrXirArtifact *cases[2]={0};
    XrXirDiagnostic diagnostic={0};
    CHECK(bound_fixture(&context,0,3,&cases[0],&diagnostic)==XR_XIR_OK);
    CHECK(bound_implementation(&context,XR_XIR_CALLABLE_ROOT_NONE,false,&cases[1],&diagnostic)==XR_XIR_OK);
    /* The second module has only an implementation binding. Both kinds of
     * reads must admit the correct construction and be interruptible. */
    for (size_t i=0;i<2;++i) {
        XrXirArtifact *artifact=cases[i];
        XrXirEffects *effects=NULL;
        CHECK(xr_xir_compile_effects_analyze(artifact,&effects)==XR_XIR_OK);
        XirEffectInput input={&artifact->module,cases[1-i]->construction,NULL};
        CHECK(xir_effects_verify_callable_roots_input(input,effects,&context,&diagnostic)!=XR_XIR_OK);
        input.construction=artifact->construction;
        BoundMark mark=bound_mark();
        size_t polls=0;
        for (size_t stop=0;stop<=polls;++stop) {
            BoundPoll poll={0,stop};
            XrCompileRequestControl control={0};
            XrCompileRequestOptions options={.cancel_poll=bound_cancel,.cancel_context=&poll};
            CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
            input.control=&control;
            XrXirStatus status=xir_effects_verify_callable_roots_input(input,effects,&context,&diagnostic);
            if (!stop) { CHECK(status==XR_XIR_OK && poll.count>=2);polls=poll.count; }
            else CHECK(status==XR_XIR_CANCELLED);
            bound_balanced(mark);
        }
        input.control=NULL;
        CHECK(xir_effects_verify_callable_roots_input(input,effects,&context,&diagnostic)==XR_XIR_OK);
        xr_xir_compile_effects_free(effects);
    }
    xr_xir_compile_artifact_free(cases[0]);xr_xir_compile_artifact_free(cases[1]);
    bound_owner_free(&context);
}
/* The two causes in relay each have two steps. Unrelated equations need
 * visit marks but must not reserve three diagnostic records apiece. */
static void bound_short_trace(uint64_t fixture_peak) {
    XrCompileResourceLimits caps = {XR_COMPILE_MEMORY_FINITE, fixture_peak + 1024, true};
    XrXirCompileContext context = bound_owner(caps);
    XrXirArtifact *checked = NULL;
    XrXirDiagnostic diagnostic = {0};
    CHECK(bound_fixture(&context, 0, 3, &checked, &diagnostic) == XR_XIR_OK);
    const XrXirEffects *effects = checked->checked_effects;
    CHECK(effects && effects->checked_roots);
    uint64_t allowance = effects->checked_roots->nodes + UINT64_C(1024);
    uint64_t remaining = caps.memory_limit - bound_stats(&context).held_bytes;
    void *occupied = NULL;
    if (remaining > allowance)
        CHECK(xr_compile_resources_alloc(context.resources, (size_t)(remaining - allowance), &occupied) ==
            XR_COMPILE_RESOURCE_OK);
    BoundMark mark = bound_mark();
    XrXirRootCauseTrace *trace = NULL;
    XrXirStatus status = xr_xir_compile_root_cause_trace_copy(&context, effects, 10, &trace);
    if (status != XR_XIR_OK)
        fprintf(stderr, "relay diagnostic with %llu bytes remaining: %s\n",
            (unsigned long long)(caps.memory_limit - bound_stats(&context).held_bytes),
            status == XR_XIR_MEMORY_LIMIT ? "memory limit" : "trace failed");
    CHECK(status == XR_XIR_OK && trace);
    for (unsigned bit = 0; bit < 2; ++bit) {
        uint32_t count = 0;
        const XrXirRootCauseStep *steps = xr_xir_root_cause_trace_steps(trace, (XrXirRootChain)bit, &count);
        CHECK(steps && count == 2 && steps[0].function == 10 && steps[1].function == 9);
    }
    xr_xir_compile_root_cause_trace_free(trace);
    bound_balanced(mark);
    xr_compile_resources_free(occupied);
    xr_xir_compile_artifact_free(checked);
    bound_owner_free(&context);
}
static void bound_resource_gates(void) {
    BoundMark mark=bound_mark();XrXirCompileContext context=bound_owner(bound_caps());
    size_t first=bound_attempts;XrXirArtifact *checked=NULL;XrXirDiagnostic diagnostic={0};
    CHECK(bound_fixture(&context,0,3,&checked,&diagnostic)==XR_XIR_OK && checked);
    size_t sites=bound_attempts-first;XrCompileResourceStats required=bound_stats(&context);
    xr_xir_compile_artifact_free(checked);bound_owner_free(&context);bound_balanced(mark);CHECK(sites>0);
    for(size_t site=0;site<sites;++site) {
        context=bound_owner(bound_caps());BoundMark owner_mark=bound_mark();
        bound_injected=false;bound_fail_at=bound_attempts+site;checked=NULL;
        CHECK(bound_fixture(&context,0,3,&checked,&diagnostic)==XR_XIR_OUT_OF_MEMORY && !checked && bound_injected);
        bound_fail_at=SIZE_MAX;bound_balanced(owner_mark);CHECK(bound_stats(&context).held_bytes==bound_creation.held_bytes);
        XrCompileResourceStats paid=bound_stats(&context);
        CHECK(bound_fixture(&context,0,3,&checked,&diagnostic)==XR_XIR_OK && checked);
        CHECK(bound_stats(&context).allocation_count>paid.allocation_count && bound_stats(&context).allocated_bytes>paid.allocated_bytes);
        xr_xir_compile_artifact_free(checked);bound_owner_free(&context);bound_balanced(mark);
    }
    for(uint32_t shortfall=0;shortfall<2;++shortfall) {
        XrCompileResourceLimits caps={XR_COMPILE_MEMORY_FINITE,required.peak_bytes-shortfall,true};
        context=bound_owner(caps);checked=NULL;
        CHECK(bound_fixture(&context,0,3,&checked,&diagnostic)==(shortfall?XR_XIR_MEMORY_LIMIT:XR_XIR_OK));
        CHECK(shortfall?checked==NULL:checked!=NULL);
        xr_xir_compile_artifact_free(checked);bound_owner_free(&context);bound_balanced(mark);
    }
    bound_short_trace(required.peak_bytes);
    printf("callable bounds %zu actual OOM sites, held-memory exact/minus1, physical0\n",sites);
}
#include "xir_callable_equal_barrier_cases.h"
int main(void) {
    BoundMark mark=bound_mark();bound_matrix();bound_balanced(mark);bound_nested();bound_balanced(mark);
    bound_c_callable_types();bound_balanced(mark);
    bound_c_callable_packet(false);bound_balanced(mark);
    bound_c_callable_packet(true);bound_balanced(mark);
    bound_equal_barrier_cases();bound_balanced(mark);
    bound_facts();bound_balanced(mark);bound_false_advertisements();bound_balanced(mark);
    bound_weak_execution();bound_balanced(mark);
    bound_reference_pass();bound_balanced(mark);
    bound_interfaces();bound_balanced(mark);bound_packets();bound_balanced(mark);
    bound_resource_gates();bound_balanced(mark);puts("closed callable roots: independent flags, target checks and owned witnesses");return 0;
}
