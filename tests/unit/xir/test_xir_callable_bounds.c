/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_callable_bounds.c - What function types promise, by table and through real bodies
 */
#include "xir/xxir_checked.h"
#include "xir_effect_fixture.h"
#include "xir/xxir_effects.h"
#include "types/xty_pool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if(!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1); } } while(0)
#include "xir_callable_bound_owner.h"
#include "xir/xxir_effects.c"
/* A function type says two things on its own: whether a call waits, and which
 * threads it is made for. */
enum { WAIT_OPEN, WAIT_NEVER, WAIT_DECLARED, WAITS };
enum { THREAD_PLAIN, THREAD_SENDABLE, THREAD_MAIN, THREAD_PINNED, THREADS, BOUND_FLAGS=WAITS*THREADS };
static const uint32_t wait_flags[WAITS]={0,XR_XIR_CALLABLE_NO_SUSPEND,XR_XIR_CALLABLE_SUSPENDS};
static const uint32_t thread_flags[THREADS]={0,XR_XIR_CALLABLE_SENDABLE,XR_XIR_CALLABLE_MAIN,XR_XIR_CALLABLE_PINNED};
static uint32_t bound_flags(uint32_t n) { return wait_flags[n/THREADS]|thread_flags[n%THREADS]; }

#include "xir_callable_bound_fixture.h"
#include "xir_callable_bound_interfaces.h"
#include "xir_callable_bound_packet.h"
_Static_assert(XR_XIR_CALLABLE_NO_SUSPEND==1 && XR_XIR_CALLABLE_SENDABLE==2 &&
    XR_XIR_CALLABLE_MAIN==4 && XR_XIR_CALLABLE_PINNED==8 && XR_XIR_CALLABLE_THREAD==12 &&
    XR_XIR_CALLABLE_REST==16 && XR_XIR_CALLABLE_C_ABI==32 && XR_XIR_CALLABLE_SUSPENDS==64,
    "The flags of a function type are one stored contract");

static void bound_matrix(void) {
    /* A row can stand where the column is asked for. A type that leaves its
     * waiting open belongs to a known function, and the effects answer for it.
     * The check of the program tree compares the thread. */
    static const bool waits[WAITS][WAITS]={{true,true,true},{true,true,true},{true,false,true}};
    static const bool threads[THREADS][THREADS]={
        {true,false,true,true},{true,true,true,true},{true,false,true,true},{true,false,true,true}};
    static const uint32_t level[THREADS]={0,0,2,1};
    static const uint32_t c_flags[]={33,35,37,41};
    uint32_t accepted=0, rejected=0, admitted=0;
    XrXirCompileContext context=bound_owner(bound_caps());
    for(uint32_t flags=0;flags<512;++flags) {
        bool ordinary=false, valid=false;
        for(uint32_t i=0;i<BOUND_FLAGS;++i) {
            ordinary|=bound_flags(i)==flags;
            valid|=(bound_flags(i)|XR_XIR_CALLABLE_REST)==flags;
        }
        for(uint32_t i=0;i<sizeof(c_flags)/sizeof(c_flags[0]);++i) valid|=c_flags[i]==flags;
        /* Only the reference that a dispatching call makes for itself lends its receiver. */
        if(flags & XR_XIR_CALLABLE_LENDS_RECEIVER)valid=!(flags & (XR_XIR_CALLABLE_SENDABLE|XR_XIR_CALLABLE_C_ABI)) &&
            xr_xir_callable_flags_valid(flags & ~XR_XIR_CALLABLE_LENDS_RECEIVER);
        valid|=ordinary;admitted+=valid;
        CHECK(xr_xir_callable_flags_valid(flags)==valid);
        if(valid && !ordinary)continue; /* Those two ask for a signature of their own. */
        XrXirTypeNode node={.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=flags};
        XrXirTypes types={&node,1,NULL,NULL};
        CHECK(xr_xir_compile_types_structure_verify(&context,&types)==(valid?XR_XIR_OK:XR_XIR_BAD_TYPE));
    }
    CHECK(admitted==2*BOUND_FLAGS+4+2*WAITS*(THREADS-1));
    for(uint32_t a=0;a<BOUND_FLAGS;++a)for(uint32_t b=0;b<BOUND_FLAGS;++b) {
        const uint32_t source=bound_flags(a),target=bound_flags(b);
        const bool allowed=waits[a/THREADS][b/THREADS] && threads[a%THREADS][b%THREADS];
        CHECK(xr_xir_callable_flags_compatible(source,target)==allowed);
        XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=source},
            {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,.flags=target}};
        XrXirTypes types={nodes,source==target?1u:2u,NULL,NULL};
        CHECK(xr_xir_compile_types_structure_verify(&context,&types)==XR_XIR_OK);
        XrXirType receive=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+(source==target?0:1));
        CHECK(xr_xir_compile_callable_weakening(&context,&types,XR_XIR_CONSTRUCTED_TYPE_BASE,receive)==
            (allowed?XR_XIR_OK:XR_XIR_BAD_TYPE));
        if (allowed) ++accepted; else ++rejected;
        /* A rest parameter and the calling convention have to be the same. */
        CHECK(xr_xir_callable_flags_compatible(source|XR_XIR_CALLABLE_REST,target|XR_XIR_CALLABLE_REST)==allowed);
        CHECK(!xr_xir_callable_flags_compatible(source|XR_XIR_CALLABLE_REST,target));
        CHECK(!xr_xir_callable_flags_compatible(source,target|XR_XIR_CALLABLE_REST));
    }
    CHECK(accepted==8*13 && rejected==9*16-8*13);
    for(uint32_t i=0;i<BOUND_FLAGS;++i)CHECK(xr_xir_callable_thread_level(bound_flags(i))==level[i%THREADS]);
    CHECK(!xr_xir_callable_flags_compatible(12,4) && !xr_xir_callable_flags_compatible(4,12));
    CHECK(!xr_xir_callable_flags_compatible(65,1) && !xr_xir_callable_flags_compatible(1,65));
    CHECK(xr_xir_compile_callable_weakening(NULL,NULL,XR_XIR_UNIT,XR_XIR_UNIT)==XR_XIR_BAD_STRUCTURE);
    bound_owner_free(&context);
}
/* What a function takes is compared exactly: neither the promises nor the
 * thread of a callback may change, and neither may the result or a mode. */
static void bound_nested(void) {
    XrXirCompileContext context=bound_owner(bound_caps());
    XrXirCallableParameter parameters[]={{XR_XIR_CONSTRUCTED_TYPE_BASE,0,0},
        {(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1),0,0}};
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,
            .flags=XR_XIR_CALLABLE_NO_SUSPEND|XR_XIR_CALLABLE_SENDABLE},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64,
            .flags=XR_XIR_CALLABLE_NO_SUSPEND|XR_XIR_CALLABLE_MAIN},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.parameters=&parameters[0],.parameter_count=1,.result=XR_XIR_I64,.flags=3},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.parameters=&parameters[1],.parameter_count=1,.result=XR_XIR_I64,.flags=0}};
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
    const uint32_t ordinary = XR_XIR_CALLABLE_NO_SUSPEND;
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
        .flags=XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_NO_SUSPEND};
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
    XrXirCompileContext context=bound_owner(bound_caps());XrXirArtifact *checked=NULL;XrXirDiagnostic diagnostic={0};
    XrXirStatus status=bound_fixture(&context,0,3,&checked,&diagnostic);
    if(status!=XR_XIR_OK)fprintf(stderr,"bound fixture status%u f%u b%u i%u\n",status,diagnostic.function,diagnostic.block,diagnostic.instruction);
    CHECK(status==XR_XIR_OK && checked);
    XrXirEffects *effects=NULL;CHECK(xir_fixture_effects(checked,&effects)==XR_XIR_OK && effects);
    /* A call of a parameter waits when the caller gives a function that does,
     * unless the type of the parameter settles it. The thread says nothing. */
    for(uint32_t f=0;f<15;++f) {
        XirEffectRead read=xir_fixture_effect_read(&context, effects,f);
        const bool follows=f>=7 && f<11, waits=follows || f>=13;
        if(read.status!=XR_XIR_OK || read.control.may_suspend!=waits || read.control.suspend_conditional!=follows)
            fprintf(stderr,"bound facts f%u status%u suspend%d conditional%d\n",f,read.status,
                read.control.may_suspend,read.control.suspend_conditional);
        CHECK(read.status==XR_XIR_OK && read.control.may_suspend==waits && read.control.suspend_conditional==follows);
    }
    XrCompileResourceStats before=bound_stats(&context);
    CHECK(xir_fixture_effects(checked,&effects)==XR_XIR_BAD_STRUCTURE);
    XrCompileResourceStats after=bound_stats(&context);CHECK(before.allocation_count==after.allocation_count && before.allocated_bytes==after.allocated_bytes);
    xr_xir_compile_effects_free(effects);xr_xir_compile_artifact_free(checked);bound_owner_free(&context);
}
/* A reference states a type for a real function. The body answers for the
 * promise not to wait, and the captured values for a sendable type. */
static void bound_references(void) {
    XrXirCompileContext context=bound_owner(bound_caps());XrXirDiagnostic diagnostic={0};
    static const struct { uint32_t advertised, referenced; bool allowed; } cases[]={
        {0,3,true},{1,3,true},{2,3,true},{3,3,true},{2,11,true},{4,11,true},{5,14,true},{4,14,false}};
    for(size_t n=0;n<sizeof(cases)/sizeof(cases[0]);++n) {
        XrXirArtifact *checked=NULL;
        XrXirStatus status=bound_fixture(&context,cases[n].advertised,cases[n].referenced,&checked,&diagnostic);
        if((status==XR_XIR_OK)!=cases[n].allowed)
            fprintf(stderr,"reference case%zu status%u f%u i%u\n",n,status,diagnostic.function,diagnostic.instruction);
        CHECK(status==(cases[n].allowed?XR_XIR_OK:XR_XIR_BAD_TYPE) && (checked!=NULL)==cases[n].allowed);
        if(!cases[n].allowed)CHECK(diagnostic.function==4 && diagnostic.instruction==0);
        xr_xir_compile_artifact_free(checked);
    }
    for(uint32_t closure=0;closure<2;++closure)for(uint32_t captured=0;captured<2;++captured) {
        XrXirArtifact *checked=NULL;const bool allowed=!closure || captured;
        XrXirStatus status=bound_capture(&context,closure,captured,&checked,&diagnostic);
        if((status==XR_XIR_OK)!=allowed)
            fprintf(stderr,"capture closure%u captured%u status%u f%u i%u\n",closure,captured,status,diagnostic.function,diagnostic.instruction);
        CHECK(status==(allowed?XR_XIR_OK:XR_XIR_BAD_TYPE) && (checked!=NULL)==allowed);
        if(!allowed)CHECK(diagnostic.function==3 && diagnostic.instruction==0 &&
            diagnostic.reason==XR_XIR_DIAGNOSTIC_CALLABLE_CAPTURE);
        xr_xir_compile_artifact_free(checked);
    }
    bound_owner_free(&context);
}
static XrXirStatus bound_physical_call(void *context,const XirExecutionSite *site) {
    uint32_t *count=context;
    if (site->function==11 && site->instruction==2 && site->declaration==2 &&
        site->protocol==2 && !site->unresolved) ++*count;
    return XR_XIR_OK;
}
/* A conversion forgets what the type says, not the function behind the value. */
static void bound_weak_execution(void) {
    XrXirCompileContext context=bound_owner(bound_caps());XrXirArtifact *checked=NULL;
    XrXirDiagnostic diagnostic={0};
    CHECK(bound_fixture_build(&context,0,3,true,&checked,&diagnostic)==XR_XIR_OK && checked);
    XrXirEffects *effects=NULL;CHECK(xir_fixture_effects(checked,&effects)==XR_XIR_OK);
    XirEffectRead facts=xir_fixture_effect_read(&context, effects,11);
    CHECK(facts.status==XR_XIR_OK && !facts.control.may_suspend);
    uint32_t calls=0;
    CHECK(xir_execution_visit_calls(effects->checked_roots,bound_physical_call,&calls)==XR_XIR_OK && calls==1);
    xr_xir_compile_effects_free(effects);xr_xir_compile_artifact_free(checked);bound_owner_free(&context);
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
    printf("callable bounds %zu actual OOM sites, held-memory exact/minus1, physical0\n",sites);
}
#include "xir_callable_equal_barrier_cases.h"
int main(void) {
    BoundMark mark=bound_mark();bound_matrix();bound_balanced(mark);bound_nested();bound_balanced(mark);
    bound_c_callable_types();bound_balanced(mark);
    bound_c_callable_packet(false);bound_balanced(mark);
    bound_c_callable_packet(true);bound_balanced(mark);
    bound_equal_barrier_cases();bound_balanced(mark);
    bound_facts();bound_balanced(mark);bound_references();bound_balanced(mark);
    bound_weak_execution();bound_balanced(mark);
    bound_interfaces();bound_balanced(mark);bound_packets();bound_balanced(mark);
    bound_resource_gates();bound_balanced(mark);puts("function types: flag tables, references, captures, requirements and packets PASS");return 0;
}
