/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "../fault_points.h"
#include "types/xcompile_memory.h"
#include "xir/xxir_checked.h"
#include "xir/xxir_ctfe.h"
#include "xir/xxir_fixed_array.h"
#include "base/xsha256.h"
#include "xir/xxir_class_method_internal.h"
#include "xir/xxir_comptime_pending_internal.h"
#include "xir/xxir_construction_internal.h"
#include "xir/xxir_effects.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_internal.h"
#include "xir/xxir_implementation_verify.h"
#include "xir/xxir_source_generation.h"
#include "xir/xxir_source_query_internal.h"
#include "types/xty_pool.h"
#include "xir/xxir_view_types_internal.h"
#include "xir/xxir_view_roots_internal.h"
#include "xir/xxir_view_may_owned_internal.h"
#include "xir/xxir_view_access_internal.h"
#include "base/xmalloc.h"
#include "toolchain/xcompiler_session.h"
#include "../test_win_compat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%d: %s\n", __LINE__, #c); exit(1); } } while (0)
#include "xir_source_compile_owner.h"

static const char entry_text[] = "export fn unsaved(value:i64)->i64 { return value }\n";
static XrCompileResourceStats text_stats;
static XrCompileResourceLimits text_limits(void) {
    return (XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true};
}
/* This wraps the real resource/session/source calls. No result is fabricated. */
static XrXirStatus text_check_control(const XrXirSourceRequest *input, const char *logical,
    const char *text, size_t length, XrCompileResourceLimits limits, XrXirSourceResult *output,
    XrCompileRequestControl *control) {
    XrXirCompileContext context = {0}; XrCompilerSession *session = NULL;
    XrCompileResourceStatus created = xr_compile_resources_new(&limits, &context.resources);
    if (created != XR_COMPILE_RESOURCE_OK)
        return xir_compile_resource_status(created);
    context.limits = xr_xir_compile_default_limits();
    XrCompileResourceStatus made = xr_compile_session_new(context.resources, &session);
    if (made == XR_COMPILE_RESOURCE_OK && control) made = xr_compile_session_bind_request(session, control);
    XrXirStatus status = xir_compile_resource_status(made);
    if (status == XR_XIR_OK) {
        XrXirSourceRequest request = *input; request.context = &context; request.session = session;
        XrXirSourceDiagnostic diagnostic = {0};
        status = xr_xir_compile_source_check_text(&request, &(XrXirSourceText){logical, text, length}, output, &diagnostic, NULL);
        CHECK(diagnostic.status == status);
    }
    xr_compile_session_free(session);
    CHECK(xr_compile_resources_stats(context.resources, &text_stats) == XR_COMPILE_RESOURCE_OK);
    xr_compile_resources_release(context.resources);
    return status;
}
static XrXirStatus text_check(const XrXirSourceRequest *input, const char *logical,
    const char *text, size_t length, XrCompileResourceLimits limits, XrXirSourceResult *output) {
    return text_check_control(input, logical, text, length, limits, output, NULL);
}
static void text_physical_zero(void) {
    CHECK(!source_fixture_compile_live && !source_fixture_compile_bytes);
}
typedef struct TextCancel { size_t polls, trigger; } TextCancel;
static bool text_cancel_poll(const void *opaque) {
    TextCancel *state = (TextCancel *)opaque;
    ++state->polls;
    return state->trigger && state->polls >= state->trigger;
}
static void text_view_leaf_flags(void) {
    XrCompileResourceLimits limits=text_limits();
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    XrXirCallableParameter fields[]={ {(XrXirType)256,0,0}, {(XrXirType)257,0,0} };
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_SLICE,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_MUT_SLICE,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_TUPLE,.parameters=fields,.parameter_count=2},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)258},
        {.kind=XR_XIR_TYPE_PTR,.element=XR_XIR_U8}
    };
    XrXirTypes types={nodes,5,NULL,NULL};
    CHECK(xr_xir_compile_types_structure_verify(&context,&types)==XR_XIR_OK);
    uint8_t *packed=NULL;
    CHECK(xir_compile_view_flags_new(&context,&types,&packed)==XR_XIR_OK && packed);
    CHECK(packed[0]==(XR_XIR_VIEW_SHARED|4u) && packed[1]==(XR_XIR_VIEW_MUTABLE|4u));
    CHECK(packed[2]==(XR_XIR_VIEW_SHARED|XR_XIR_VIEW_MUTABLE|8u) && packed[3]==packed[2] && !packed[4]);
    xr_compile_resources_free(packed);
    packed=NULL;
    CHECK(xir_compile_view_static_flags_new(&context,&types,&packed)==XR_XIR_OK && packed);
    CHECK(packed[4]==(XR_XIR_VIEW_SHARED|4u));
    xr_compile_resources_free(packed);
    uint32_t flags=99;
    context.limits.frame_bytes=types.count-1;
    CHECK(xr_xir_compile_view_type_flags(&context,&types,(XrXirType)256,&flags)==XR_XIR_BUDGET && flags==99);
    context.limits.frame_bytes=types.count;
    source_fixture_compile_injected=false;
    source_fixture_compile_fail_at=source_fixture_compile_attempts;
    for (unsigned i=0;i<128;++i) {
        CHECK(xr_xir_compile_view_type_flags(&context,&types,(XrXirType)256,&flags)==XR_XIR_OK && flags==XR_XIR_VIEW_SHARED);
        CHECK(xr_xir_compile_view_type_flags(&context,&types,(XrXirType)257,&flags)==XR_XIR_OK && flags==XR_XIR_VIEW_MUTABLE);
        CHECK(xr_xir_compile_view_type_flags(&context,&types,(XrXirType)260,&flags)==XR_XIR_OK && flags==0);
    }
    CHECK(source_fixture_compile_attempts==source_fixture_compile_fail_at && !source_fixture_compile_injected);
    flags=99;
    CHECK(xr_xir_compile_view_type_flags(&context,&types,(XrXirType)259,&flags)==XR_XIR_OUT_OF_MEMORY);
    CHECK(source_fixture_compile_injected && flags==99);
    source_fixture_compile_fail_at=SIZE_MAX;
    source_fixture_compile_injected=false;
    CHECK(xr_xir_compile_view_type_flags(&context,&types,(XrXirType)259,&flags)==XR_XIR_OK &&
        flags==(XR_XIR_VIEW_SHARED|XR_XIR_VIEW_MUTABLE));
    xr_compile_resources_release(context.resources);
    text_physical_zero();
}
/* Scoped replay borrows exactly one live flag table. An equivalent-looking
 * module or even a context copy with the same ledger is not its owner. */
static void text_access_scope(const XrXirCompileContext *context,XirEffectInput input) {
    const XrXirModule *module=input.module;
    XirViewRootResolver *resolver=NULL;
    CHECK(xir_compile_view_root_resolver_new(context,input,&resolver,NULL)==XR_XIR_OK);
    XrXirCompileContext copy=*context;
    XrXirModule other=*module;
    const uint8_t *flags=NULL;uint64_t reserved=0;
    size_t first=source_fixture_compile_attempts;
    CHECK(xir_compile_view_may_owned_function_scoped(&copy,module,resolver,0,NULL,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(xir_compile_view_may_owned_function_scoped(context,&other,resolver,0,NULL,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(xir_compile_view_may_owned_function_scoped(context,module,NULL,0,NULL,NULL,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(xir_compile_view_root_resolver_scope(resolver,context,module,&flags,&reserved)==XR_XIR_OK);
    CHECK(flags && reserved>module->types->count && reserved<=context->limits.frame_bytes);
    CHECK(source_fixture_compile_attempts==first);
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    for (uint32_t f=0;f<module->function_count;++f) {
        CHECK(xir_compile_view_may_owned_function_scoped(context,module,resolver,f,NULL,NULL,NULL)==XR_XIR_OK);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    size_t scoped=source_fixture_compile_attempts-first;
    first=source_fixture_compile_attempts;
    CHECK(xir_compile_view_may_owned_verified(context,module,NULL,NULL,NULL)==XR_XIR_OK);
    CHECK(source_fixture_compile_attempts-first==scoped+1);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    xir_compile_view_root_resolver_free(resolver);
}
/* Access must borrow the same ledger as the checked effects. Replay all
 * failures across concrete verification and the symbolic query lifetime. */
static void text_access_graph(const XrXirCompileContext *context,XirEffectInput input,
    const XrXirEffects *effects) {
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    XrCompileRequestControl control={0};
    TextCancel state={0,SIZE_MAX};
    XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&state};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    input.control=&control;
    size_t first=source_fixture_compile_attempts;
    CHECK(xir_compile_view_cell_access_verified_input(context,input,effects,NULL)==XR_XIR_OK);
    size_t allocations=source_fixture_compile_attempts-first,polls=state.polls;
    CHECK(allocations>0 && polls>0);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    printf("View access graph allocations=%zu polls=%zu\n",allocations,polls);
    for(size_t i=0;i<allocations;i=fault_point_next(i,allocations)) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+i;
        CHECK(xir_compile_view_cell_access_verified_input(context,input,effects,NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
        source_fixture_compile_fail_at=SIZE_MAX;
    }
    source_fixture_compile_injected=false;
    for(size_t i=1;i<=polls;i=fault_point_next(i,polls+1)) {
        state=(TextCancel){0,i};
        control=(XrCompileRequestControl){0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xir_compile_view_cell_access_verified_input(context,input,effects,NULL)==XR_XIR_CANCELLED);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    input.control=NULL;
    XrXirCompileContext bounded=*context;
    uint64_t low=1,high=context->limits.frame_bytes;
    while(low<high) {
        bounded.limits.frame_bytes=low+(high-low)/2;
        XrXirStatus status=xir_compile_view_cell_access_verified_input(&bounded,input,effects,NULL);
        CHECK(status==XR_XIR_OK || status==XR_XIR_BUDGET);
        if(status==XR_XIR_OK)high=bounded.limits.frame_bytes;
        else low=bounded.limits.frame_bytes+1;
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    CHECK(low>1);
    bounded.limits.frame_bytes=low-1;
    CHECK(xir_compile_view_cell_access_verified_input(&bounded,input,effects,NULL)==XR_XIR_BUDGET);
    bounded.limits.frame_bytes=low;
    CHECK(xir_compile_view_cell_access_verified_input(&bounded,input,effects,NULL)==XR_XIR_OK);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    printf("View access graph frame=%llu\n",(unsigned long long)low);
    text_access_scope(context,input);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
}
/* A pointer producer needs a graph but no concrete slice scratch. Compare
 * the exact graph admission boundary with the independent resolver. */
static void text_pointer_graph_budget(const XrXirSourceRequest *request) {
    static const char source[]="fn use()->MutPtr<u8> {return MutPtr<u8>.null()}\nprint(1)\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    XrXirCompileContext context=*xr_xir_compile_artifact_context(result.checked);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    XirEffectInput input={module,NULL,NULL};
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    uint64_t low=1,high=context.limits.frame_bytes;
    while (low<high) {
        context.limits.frame_bytes=low+(high-low)/2;
        XirViewRootResolver *resolver=NULL;
        XrXirStatus status=xir_compile_view_root_resolver_new(&context,input,&resolver,NULL);
        CHECK(status==XR_XIR_OK || status==XR_XIR_BUDGET);
        if (status==XR_XIR_OK) high=context.limits.frame_bytes;
        else low=context.limits.frame_bytes+1;
        xir_compile_view_root_resolver_free(resolver);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    CHECK(low>1);
    context.limits.frame_bytes=low-1;
    XrXirDiagnostic diagnostic={0};
    CHECK(xir_compile_view_access_verified(&context,module,&diagnostic)==XR_XIR_BUDGET);
    CHECK(diagnostic.status==XR_XIR_BUDGET && diagnostic.function==UINT32_MAX &&
        diagnostic.block==UINT32_MAX && diagnostic.instruction==UINT32_MAX &&
        diagnostic.reason==XR_XIR_DIAGNOSTIC_NONE);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
/* A checked module can lend its static view flags to the root replay
 * performed inside the same boundary check. Independent queries each
 * retain their own construction and verification responsibilities. */
static void text_view_boundary(const XrXirSourceRequest *request,const char *source) {
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,strlen(source),text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    XirEffectInput input={module,xr_xir_compile_artifact_construction(result.checked),NULL};
    CHECK(input.construction && module->types && module->types->count);
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits=text_limits();
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats before={0},separate={0},combined={0};
    CHECK(xr_compile_resources_stats(context.resources,&before)==XR_COMPILE_RESOURCE_OK);
    CHECK(xir_compile_view_return_origins_verified(&context,input,NULL)==XR_XIR_OK);
    CHECK(xir_compile_view_roots_verified(&context,input,NULL,NULL,NULL)==XR_XIR_OK);
    CHECK(xr_compile_resources_stats(context.resources,&separate)==XR_COMPILE_RESOURCE_OK);
    size_t first=source_fixture_compile_attempts;
    CHECK(xir_compile_view_module_boundary_input(&context,input,NULL)==XR_XIR_OK);
    size_t attempts=source_fixture_compile_attempts-first;
    CHECK(xr_compile_resources_stats(context.resources,&combined)==XR_COMPILE_RESOURCE_OK);
    CHECK(combined.held_bytes==before.held_bytes && separate.held_bytes==before.held_bytes);
    printf("View boundary allocations separate=%llu combined=%llu types=%u saved=%llu physical=%zu\n",
        (unsigned long long)(separate.allocation_count-before.allocation_count),
        (unsigned long long)(combined.allocation_count-separate.allocation_count),module->types->count,
        (unsigned long long)((separate.allocated_bytes-before.allocated_bytes)-(combined.allocated_bytes-separate.allocated_bytes)),attempts);
    CHECK(combined.allocation_count-separate.allocation_count < separate.allocation_count-before.allocation_count);
    CHECK(combined.allocated_bytes-separate.allocated_bytes < separate.allocated_bytes-before.allocated_bytes);
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    CHECK(attempts>0);
    for(size_t i=0;i<attempts;i=fault_point_next(i,attempts)) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+i;
        CHECK(xir_compile_view_module_boundary_input(&context,input,NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
        source_fixture_compile_fail_at=SIZE_MAX;
    }
    source_fixture_compile_injected=false;
    TextCancel state={0,1};
    XrCompileRequestControl control={0};
    XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&state};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    input.control=&control;
    CHECK(xir_compile_view_module_boundary_input(&context,input,NULL)==XR_XIR_CANCELLED);
    CHECK(xir_compile_view_roots_verified(&context,input,NULL,NULL,NULL)==XR_XIR_CANCELLED);
    CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    input.control=NULL;
    XrXirCompileContext tiny=context;
    tiny.limits.frame_bytes=module->types->count-1;
    CHECK(xir_compile_view_module_boundary_input(&tiny,input,NULL)==XR_XIR_BUDGET);
    text_access_graph(xr_xir_compile_artifact_context(result.checked),input,result.checked->checked_effects);
    CHECK(xir_compile_view_module_boundary_input(&context,input,NULL)==XR_XIR_OK);
    xr_compile_resources_release(context.resources);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
/* A module without views reaches the end of the demand scan. Cancellation
 * must be observable after entry even when no root graph will be built. */
static void text_view_scan(const XrXirSourceRequest *request) {
    static const char source[] =
        "fn sample(n:i64)->i64 {var v=n\n"
        "v+=1;v+=2;v+=3;v+=4;v+=5;v+=6;v+=7;v+=8;\n"
        "v+=1;v+=2;v+=3;v+=4;v+=5;v+=6;v+=7;v+=8;\n"
        "v+=1;v+=2;v+=3;v+=4;v+=5;v+=6;v+=7;v+=8; return v}\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits=text_limits();
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    size_t rows=module->function_count;
    for(uint32_t f=0;f<module->function_count;++f)rows+=module->functions[f].instruction_count;
    CHECK(rows>=64);
    for(unsigned mode=0;mode<3;++mode) {
        TextCancel state={0,mode==0?2u:0u};
        XrCompileRequestControl control={0};
        XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&state};
        if(mode==1)options.deadline_mode=XR_COMPILE_DEADLINE_AFTER;
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        XirEffectInput input={module,xr_xir_compile_artifact_construction(result.checked),&control};
        XrXirStatus status=xir_compile_view_roots_verified(&context,input,NULL,NULL,NULL);
        if(mode==0)CHECK(status==XR_XIR_CANCELLED && state.polls==2);
        if(mode==1)CHECK(status==XR_XIR_DEADLINE);
        if(mode==2)CHECK(status==XR_XIR_OK && state.polls==1+rows/64);
    }
    xr_compile_resources_release(context.resources);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
/* Capturing a runtime value in a default or a body keeps its declaration
 * position, even when its type or an earlier constant is inferred. */
static void script_slot_order(const XrXirSourceResult *result, const char *path) {
    (void)path;
    const XrXirModule *module = xr_xir_compile_artifact_module(result->checked);
    CHECK(module->declarations && module->declarations->slot_count == 7);
    const XrXirSlot *slots = module->declarations->slots;
    CHECK(slots[0].type == XR_XIR_STRING && !slots[0].mutable);
    CHECK(slots[1].type == XR_XIR_STRING && !slots[1].mutable);
    CHECK(slots[2].type == XR_XIR_I64 && slots[2].mutable);
    CHECK(slots[3].type == slots[4].type && !slots[3].mutable && !slots[4].mutable);
    CHECK(slots[5].type != slots[4].type && !slots[5].mutable);
    CHECK(slots[6].type == XR_XIR_BOOL && slots[6].mutable);
    static const char *const names[] = {"text", "saved", "count", "items", "alias", "choice", "ready"};
    const XrXirSlotFacts *facts = xr_xir_compile_construction_slots(xr_xir_compile_artifact_construction(result->checked));
    CHECK(facts && facts->count == sizeof(names) / sizeof(names[0]));
    for (uint32_t i = 0; i < facts->count; ++i) {
        const XrXirSlotFact *row = &facts->rows[i];
        CHECK(row->slot == i && row->name_length == strlen(names[i]));
        CHECK(!memcmp(row->name, names[i], row->name_length));
    }
}

/* Roots belong to the history. Only a real accessor grants a later
 * input permission to read mutable storage in the birth module. */
static void generation_binding_lifetime(bool readers) {
    XrXirCompileContext context = {.limits = xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = text_limits();
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirSourceGenerationConfig config = {.context = context, .namespace_id = "binding-lifetime"};
    XrXirSourceGenerations *history = NULL;
    CHECK(xr_xir_compile_source_generations_new(&config, &history) == XR_XIR_OK);
    static const char first[] = "const folded=4\nvar count=1\nconst alias=folded\n"
        "const width:i8=2\nvar narrow:i16=3\nvar ratio:f64=1.25\nvar letter:rune='A'\n"
        "var pair:[i64;2]=[2,3]\nvar choice:string|i64=1\n"
        "const flag=Atomic(true)\nconst ratioBox=Atomic(1.25)\n"
        "fn word()->string{return \"ready\"}\nfn valid()->bool{return true}\n"
        "const ticket=go word()\nconst other=go valid()\n"
        "struct Item{label:string}\nvar records:[Item;2]=[Item{label:\"a\"},Item{label:\"b\"}]\n"
        "fn read()->i64{return folded}\nprint(read())\n";
    static const char later[] = "print(folded,read(),alias,width)\n";
    static const char dynamic[] = "print(folded,read(),count,alias)\n"
        "fn nested()->fn()->i16{return () => narrow}\n"
        "narrow=5\nratio=3.5\nletter='界'\npair=[5,6]\nchoice=\"changed\"\n"
        "print(nested()(),ratio,letter,pair[1],choice is string)\n"
        "const savedFlag:Atomic<bool> = flag\nconst savedRatio:Atomic<f64> = ratioBox\n"
        "print(await ticket,await other,records[0].label)\n";
    XrXirSourceDiagnostic diagnostic = {0};
    uint64_t birth = 0, serial = 0;
    XrXirSourceText input = {NULL, first, sizeof(first) - 1};
    XrXirStatus (*prepare)(XrXirSourceGenerations *, const XrXirSourceText *, uint64_t *, XrXirSourceDiagnostic *) =
        readers ? xr_xir_compile_source_generation_prepare_bindings : xr_xir_compile_source_generation_prepare;
    CHECK(prepare(history, &input, &birth, &diagnostic) == XR_XIR_OK);
    CHECK(xr_xir_compile_source_generation_publish(history, birth) == XR_XIR_OK);
    input = readers ? (XrXirSourceText){NULL, dynamic, sizeof(dynamic) - 1} :
        (XrXirSourceText){NULL, later, sizeof(later) - 1};
    CHECK(prepare(history, &input, &serial, &diagnostic) == XR_XIR_OK);
    CHECK(xr_xir_compile_source_generation_publish(history, serial) == XR_XIR_OK);
    if (!readers) {
        input = (XrXirSourceText){NULL, dynamic, sizeof(dynamic) - 1};
        serial = 0;
        CHECK(prepare(history, &input, &serial, &diagnostic) == XR_XIR_BAD_TYPE);
        CHECK(!serial && strstr(diagnostic.message, "foreign binding accessor"));
    }
    /* A failed transfer cannot publish an uninitialized module slot. */
    static const char moved[] = "var text=\"value\"\nfn take(s:move string){}\ntake(move text)\n";
    input = (XrXirSourceText){NULL, moved, sizeof(moved) - 1};
    serial = 0;
    CHECK(prepare(history, &input, &serial, &diagnostic) == XR_XIR_BAD_TYPE);
    CHECK(!serial && strstr(diagnostic.message, "E0397"));
    XrXirSourceGenerationBinding missing = {0};
    CHECK(xr_xir_compile_source_generation_lookup(history, "text", &missing) == XR_XIR_BAD_STRUCTURE);
    static const char *const names[] = {"folded", "count", "alias"};
    for (uint32_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        XrXirSourceGenerationBinding binding = {0};
        CHECK(xr_xir_compile_source_generation_lookup(history, names[i], &binding) == XR_XIR_OK);
        CHECK(binding.generation == birth);
        XrXirSourceGenerationDefinition definition = {0};
        CHECK(xr_xir_compile_source_generation_definition(history, binding.generation, names[i], &definition) == XR_XIR_OK);
        CHECK(definition.kind == XR_XIR_SOURCE_DEFINITION_BINDING && definition.ordinal == i);
        CHECK(definition.logical_type == XR_XIR_I64 && definition.mutable == (i == 1));
        CHECK((definition.reader != UINT32_MAX) == readers);
        CHECK((definition.writer != UINT32_MAX) == (readers && definition.mutable));
    }
    xr_xir_compile_source_generations_free(history);
    xr_compile_resources_release(context.resources);
    text_physical_zero();
}

/* A native parameter can name a prelude declaration the reader never spells.
 * Reusing that declaration does not let a later input redeclare it. */
static void generation_native_receiver(void) {
    XrXirCompileContext context = {.limits = xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits = text_limits();
    CHECK(xr_compile_resources_new(&limits, &context.resources) == XR_COMPILE_RESOURCE_OK);
    XrXirSourceGenerationConfig config = {.context = context, .namespace_id = "native-receiver"};
    XrXirSourceGenerations *history = NULL;
    CHECK(xr_xir_compile_source_generations_new(&config, &history) == XR_XIR_OK);
    static const struct {
        const char *source;
        XrXirStatus status;
        const char *message;
    } steps[] = {
        {"const count=Atomic(1)\nvar flag=Atomic(true)\n", XR_XIR_OK, NULL},
        {"const saved=count\nprint(flag.load())\n", XR_XIR_OK, NULL},
        {"fn nested()->fn()->i64{return ()=>saved.load()}\nprint(nested()())\n", XR_XIR_OK, NULL},
        {"enum Ordering { SeqCst }\n", XR_XIR_BAD_STRUCTURE, "E0350"},
        {"struct Utf8Error {x:i64}\n", XR_XIR_BAD_STRUCTURE, "E0350"},
        {"print(count.load(Ordering.Release))\n", XR_XIR_BAD_TYPE, "ordering that releases"},
        {"print(flag.load(true))\n", XR_XIR_BAD_TYPE, "E0352"},
        {"print(count.toggle())\n", XR_XIR_BAD_TYPE, "definition-context constraint"},
        {"flag.add(true)\n", XR_XIR_BAD_TYPE, "definition-context constraint"},
        {"print(saved.swap(2),flag.toggle())\n", XR_XIR_OK, NULL},
        {"const count=Atomic(1.25)\n", XR_XIR_OK, NULL},
        {"print(count.load()+2.0,saved.load(Ordering.SeqCst))\n", XR_XIR_OK, NULL}
    };
    uint64_t parent = 0;
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        XrXirSourceText input = {NULL, steps[i].source, strlen(steps[i].source)};
        XrXirSourceDiagnostic diagnostic = {0};
        uint64_t serial = 0;
        CHECK(xr_xir_compile_source_generation_prepare_bindings(history, &input, &serial, &diagnostic) == steps[i].status);
        if (steps[i].message) {
            CHECK(!serial && diagnostic.line == 1 && strstr(diagnostic.message, steps[i].message));
            continue;
        }
        XrXirSourceGenerationView view = {0};
        CHECK(xr_xir_compile_source_generation_view(history, serial, &view) == XR_XIR_OK && view.parent == parent);
        CHECK(xr_xir_compile_source_generation_publish(history, serial) == XR_XIR_OK);
        parent = serial;
    }
    xr_xir_compile_source_generations_free(history);
    xr_compile_resources_release(context.resources);
    text_physical_zero();
}

/* Only the runtime binding belongs to the published slot table. */
static void default_constant_slots(const XrXirSourceRequest *request) {
    static const char source[] =
        "fn make()->string{return \"abc\"}\n"
        "fn take(x:move string)->i64{return len(x)}\n"
        "const text=comptime make()\nconst label=text+\"!\"\nvar count=2\n"
        "fn read(x:string=label,y:string=text)->i64{return len(x)+len(y)+count}\n"
        "print(take(move label),take(move text),read())\n";
    XrXirSourceResult result = {0};
    CHECK(text_check(request, "root.xr", source, sizeof(source) - 1, text_limits(), &result) == XR_XIR_OK);
    CHECK(result.checked && result.snapshot);
    const XrXirModule *module = xr_xir_compile_artifact_module(result.checked);
    CHECK(module->declarations && module->declarations->slot_count == 1);
    CHECK(module->defaults && module->defaults->count == 2);
    for (uint32_t i = 0; i < module->defaults->count; ++i) {
        uint32_t helper = module->defaults->records[i].function;
        CHECK(helper < module->function_count && !module->functions[helper].parameter_count);
        CHECK(module->functions[helper].result == XR_XIR_STRING);
    }
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}

/* Finding the path to the premature read is still part of the request.
 * Resource failures must not turn into a shorter source diagnostic. */
static void text_capture_refusal(const XrXirSourceRequest *request) {
    static const char source[] = "fn add(x:i64=state)->i64{return x}\n"
        "fn call()->i64{return add()}\nprint(call())\nvar state=2\n";
    size_t allocations = 0, polls = 0;
    for (size_t i = 0; i <= allocations + polls; i = fault_point_next(i, allocations + polls + 1)) {
        const size_t first = source_fixture_compile_attempts;
        TextCancel state = {0, i > allocations ? i - allocations : 0};
        XrCompileRequestControl control = {0};
        XrCompileRequestOptions options = {.cancel_poll=text_cancel_poll, .cancel_context=&state};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        source_fixture_compile_injected = false;
        source_fixture_compile_fail_at = i && i <= allocations ? first + i - 1 : SIZE_MAX;
        XrXirSourceResult result = {0};
        XrXirStatus status = text_check_control(request, NULL, source, sizeof(source)-1, text_limits(), &result, &control);
        source_fixture_compile_fail_at = SIZE_MAX;
        if (!i) {
            CHECK(status == XR_XIR_BAD_VALUE);
            allocations = source_fixture_compile_attempts - first;
            polls = state.polls;
            CHECK(allocations && polls);
        } else if (i <= allocations) {
            CHECK(source_fixture_compile_injected && status == XR_XIR_OUT_OF_MEMORY);
        } else CHECK(status == XR_XIR_CANCELLED);
        CHECK(!result.checked && !result.snapshot);
        text_physical_zero();
    }
}

static void private_literal_types(const XrXirSourceRequest *request) {
    static const char source[] =
        "struct Inner {private value:Array<string>;static inner()->Inner{return Inner{value:[\"a\",\"b\"]}};"
        "get()->i64{return len(this.value)}}\n"
        "fn read()->i64{const value=comptime Inner.inner();return value.get()}\n"
        "print(read())\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirArtifact *checked=result.checked;
    CHECK(checked && checked->construction && checked->construction->materialization_count==1);
    const XrXirCompileContext *context=xr_xir_compile_artifact_context(checked);
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    uint32_t helper=checked->construction->materializations[0].function;
    bool literal=true;
    source_fixture_compile_injected=false;
    source_fixture_compile_fail_at=source_fixture_compile_attempts;
    CHECK(xir_literal_type_names(context,&checked->module,checked->construction,helper,&literal)==XR_XIR_OUT_OF_MEMORY);
    CHECK(source_fixture_compile_injected && !literal && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    source_fixture_compile_fail_at=SIZE_MAX;
    source_fixture_compile_injected=false;
    size_t begin=source_fixture_compile_attempts;
    CHECK(xir_literal_type_names(context,&checked->module,checked->construction,helper,&literal)==XR_XIR_OK && literal);
    CHECK(source_fixture_compile_attempts-begin==1 && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    begin=source_fixture_compile_attempts;
    XrCompileResourceStats before={0},after={0};
    CHECK(xr_compile_resources_stats(context->resources,&before)==XR_COMPILE_RESOURCE_OK);
    CHECK(xir_materialization_verify(context,&checked->module,checked->construction)==XR_XIR_OK);
    CHECK(xr_compile_resources_stats(context->resources,&after)==XR_COMPILE_RESOURCE_OK);
    printf("Private array verification allocations=%llu bytes=%llu\n",
        (unsigned long long)(after.allocation_count-before.allocation_count),
        (unsigned long long)(after.allocated_bytes-before.allocated_bytes));
    /* Coverage, result type graph and call graph. */
    CHECK(after.held_bytes==before.held_bytes && after.allocation_count-before.allocation_count<=3);
    size_t attempts=source_fixture_compile_attempts-begin;
    CHECK(attempts && attempts==after.allocation_count-before.allocation_count);
    for(size_t n=0;n<attempts;n=fault_point_next(n,attempts)) {
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+n;
        CHECK(xir_materialization_verify(context,&checked->module,checked->construction)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
        source_fixture_compile_fail_at=SIZE_MAX;
        source_fixture_compile_injected=false;
        CHECK(xir_materialization_verify(context,&checked->module,checked->construction)==XR_XIR_OK);
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
#include "xir_dependency_snapshot_cases.h"
#include "xir_library_admission_cases.h"
#include "xir_debug_snapshot_cases.h"
static void text_cancellation(const XrXirSourceRequest *request, const char *source, size_t length,
    const char *label) {
    size_t polls = 0;
    for (size_t trigger = 0; trigger <= polls; trigger = fault_point_next(trigger, polls + 1)) {
        TextCancel state = {0, trigger};
        XrCompileRequestControl control = {0};
        XrCompileRequestOptions options = {.cancel_poll=text_cancel_poll,.cancel_context=&state};
        CHECK(xr_compile_request_control_init(&options, &control) == XR_COMPILE_RESOURCE_OK);
        XrXirSourceResult result = {0};
        XrXirStatus status = text_check_control(request, NULL, source, length, text_limits(), &result, &control);
        if (!trigger) {
            CHECK(status == XR_XIR_OK && result.checked && result.snapshot && state.polls);
            polls = state.polls;
        } else CHECK(status == XR_XIR_CANCELLED && !result.checked && !result.snapshot);
        xr_xir_compile_source_result_free(&result);
        text_physical_zero();
    }
    printf("%s cancellation prefixes=%zu physical=0/0\n", label, polls);
}
static void constructor_cancellation(const XrXirSourceRequest *request) {
    static const char source[] =
        "class Parcel { id:i64; init(id:i64) { this.id=id; this.id+=1 } }\n"
        "fn make(n:i64) -> i64 { return Parcel(n).id }\n";
    text_cancellation(request,source,sizeof(source)-1,"Constructor");
}
static void repeated_argument_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path&&module&&result->snapshot);
    uint32_t calls=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *fn=&module->functions[f];
        for(uint32_t i=0;i<fn->instruction_count;++i) {
            const XrXirInstruction *op=&fn->instructions[i];
            if(op->op!=XR_XIR_CALL||op->args[1]!=6)continue;
            CHECK(fn->parameter_count==1&&op->args[0]<=fn->operand_count&&fn->operand_count-op->args[0]>=6);
            for(uint32_t a=0;a<6;++a)CHECK(fn->operands[op->args[0]+a]==0);
            ++calls;
        }
    }
    CHECK(calls==1);
}
static void callable_query_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result->snapshot);
    CHECK(path && view && view->complete && view->types);
    const char *names[]={"before","nested","inside","after"};
    XrXirType types[4]={0};
    for (uint32_t i=0;i<view->declaration_count;++i) {
        const XrXirSourceDeclaration *decl=&view->declarations[i];
        for (unsigned j=0;j<4;++j) {
            if (!decl->name || strcmp(decl->name,names[j])) continue;
            CHECK(!types[j] && decl->kind==XR_XIR_SOURCE_BINDING && decl->type.known);
            types[j]=decl->type.type;
            const XrXirTypeNode *node=xr_xir_type_node(view->types,types[j]);
            CHECK(node && node->kind==XR_XIR_TYPE_CALLABLE);
            CHECK((node->flags&XR_XIR_CALLABLE_THREAD)==0);
            CHECK(node->parameter_count==(j==1 || j==2 ? 1u : 0u));
            CHECK(node->result==(j==2 ? XR_XIR_BOOL : XR_XIR_I64));
        }
    }
    CHECK(types[0] && types[0]==types[3] && types[1] && types[2]);
    unsigned occurrences[3]={0};
    bool early=false,late=false;
    for (uint32_t i=0;i<view->expression_count;++i) {
        const XrXirSourceExpression *expr=&view->expressions[i];
        XrXirSourceType type=expr->type;
        /* The outer body seals after the first table growth. Its saved
         * indices must refine both the original seed and the later read. */
        if (type.known && type.type==types[0]) {
            if (i<16 && expr->range.line==4 && expr->range.column==15) early=true;
            if (i>=16 && expr->range.line==11 && expr->range.column==16) late=true;
        }
        for (unsigned j=0;j<3;++j)
            if (type.known && type.type==types[j]) ++occurrences[j];
    }
    CHECK(early && late);
    CHECK(occurrences[0]==4 && occurrences[1]==2 && occurrences[2]==2);
}
static void core_expression_snapshot(const XrXirSourceRequest *request) {
    /* The intrinsic defaults straddle the first growth. The outer function
     * queries a callable on each side of the nested core producer. */
    char source[] = "fn seed()->i64{return 3}\nfn probe() throws(TestFailure)->i64{\n const before=seed\n"
        " const pad=1+2+3+4+5\n expect(pad==15)\n return before()+pad\n}\nprint(try! probe())\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    memset(source,'?',sizeof(source));
    xr_xir_compile_artifact_free(result.checked);result.checked=NULL;
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result.snapshot);
    CHECK(view && view->complete && view->module_count>1 && view->expression_count>16);
    bool early=false,late=false;
    unsigned defaults=0;
    for (uint32_t i=0;i<view->expression_count;++i) {
        const XrXirSourceExpression *expr=&view->expressions[i];
        if (expr->range.module) {
            if (i!=15 && i!=16) continue;
            CHECK(expr->type.known && (expr->type.type==XR_XIR_STRING || expr->type.type==XR_XIR_I64));
            ++defaults;
            continue;
        }
        const XrXirTypeNode *type=xr_xir_type_node(view->types,expr->type.type);
        if (!type || type->kind!=XR_XIR_TYPE_CALLABLE) continue;
        CHECK(expr->range.module==0 && expr->type.known && type->result==XR_XIR_I64);
        CHECK((type->flags&XR_XIR_CALLABLE_THREAD)==0);
        if (i<16 && expr->range.line==3) early=true;
        if (i>=16 && expr->range.line==6) late=true;
    }
    CHECK(defaults==2 && early && late);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
static void reference_growth_snapshot(const XrXirSourceRequest *request) {
    /* A constraint, ordinary reads and selected calls share reference
     * ordinals with syntax selections across the first growth. */
    char source[] =
        "interface Echo { echo(v:i64)->i64 }\n"
        "fn invoke<T:Echo>(value:T)->i64{return value.echo(1)}\n"
        "fn ping(v:i64)->i64{return v}\nfn probe(n:i64)->i64{\n"
        " const total=ping(n)+ping(n)+ping(n)+ping(n)+ping(n)+ping(n)+ping(n)+ping(n)+ping(n)\n"
        " assert(total>0)\n return total\n}\nprint(probe(3))\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    memset(source,'?',sizeof(source));
    xr_xir_compile_artifact_free(result.checked);result.checked=NULL;
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result.snapshot);
    const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(result.snapshot);
    CHECK(view && view->complete && syntax && view->reference_count==syntax->reference_count);
    unsigned constraints=0,calls=0,reads=0;
    bool early=false,late=false;
    for (uint32_t i=0;i<view->reference_count;++i) {
        const XrXirSourceReference *ref=&view->references[i];
        XrXirSourceRange token=syntax->references[i];
        CHECK(ref->target && ref->target<=view->declaration_count && token.module==ref->range.module);
        /* The library modules carry their own references. */
        if (token.module) continue;
        const char *name=view->declarations[ref->target-1].name;
        CHECK(name && ref->declaration==ref->target);
        if (ref->access==XR_XIR_SOURCE_TYPE_USE) {
            CHECK(!strcmp(name,"Echo") && token.line==2 && token.column==13 && token.end_column==17);
            ++constraints;
        }
        if (token.line!=5) continue;
        CHECK(token.end_line==5);
        if (ref->access==XR_XIR_SOURCE_CALL) {
            CHECK(!strcmp(name,"ping") && calls<9 && token.column==14+(int)calls*8);
            CHECK(token.end_column==token.column+4);
            if (i<16) early=true;
            else late=true;
            ++calls;
        } else {
            CHECK(ref->access==XR_XIR_SOURCE_READ && !strcmp(name,"n") && reads<9);
            CHECK(token.column==19+(int)reads*8 && token.end_column==token.column+1);
            ++reads;
        }
    }
    CHECK(constraints==1 && calls==9 && reads==9 && early && late);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
/* A protected member has one declaration, whichever class uses it, so an
 * editor that follows or renames it finds the uses in every derived class. */
static void inherited_member_references(const XrXirSourceRequest *request) {
    static const char source[] =
        "class Base {\n"
        "    private kept: i64 = 1\n"
        "    protected tag: i64 = 2\n"
        "    init() {}\n"
        "    protected step() -> i64 { return this.tag + this.kept }\n"
        "}\n"
        "class Middle extends Base {\n"
        "    private own: i64 = 3\n"
        "    init() { super() }\n"
        "}\n"
        "class Leaf extends Middle {\n"
        "    init() { super() }\n"
        "    use() -> i64 {\n"
        "        this.tag += 1\n"
        "        return this.tag + this.step()\n"
        "    }\n"
        "}\n"
        "print(Leaf().use())\n";
    static const struct { const char *name; int line, column; XrXirSourceAccess access; } uses[] = {
        {"tag", 5, 43, XR_XIR_SOURCE_READ}, {"kept", 5, 54, XR_XIR_SOURCE_READ},
        {"tag", 14, 14, XR_XIR_SOURCE_READ_WRITE}, {"tag", 15, 21, XR_XIR_SOURCE_READ},
        /* A call through the class of the object also takes the method. */
        {"step", 15, 32, XR_XIR_SOURCE_FUNCTION_VALUE}, {"step", 15, 32, XR_XIR_SOURCE_CALL},
    };
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result.snapshot);
    const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(result.snapshot);
    CHECK(view && view->complete && syntax && view->reference_count==syntax->reference_count);
    unsigned found=0;
    for (uint32_t i=0;i<view->reference_count;++i) {
        const XrXirSourceReference *ref=&view->references[i];
        XrXirSourceRange token=syntax->references[i];
        if (token.module) continue;
        const XrXirSourceDeclaration *member=&view->declarations[ref->target-1];
        if (strcmp(member->name,"tag") && strcmp(member->name,"kept") && strcmp(member->name,"step")) continue;
        CHECK(found<sizeof(uses)/sizeof(*uses) && !strcmp(member->name,uses[found].name));
        CHECK(token.line==uses[found].line && token.column==uses[found].column);
        CHECK(ref->access==uses[found].access);
        CHECK(member->parent && !strcmp(view->declarations[member->parent-1].name,"Base"));
        CHECK(syntax->declarations[ref->target-1].name.line==(member->name[0]=='t' ? 3 : member->name[0]=='k' ? 2 : 5));
        ++found;
    }
    CHECK(found==sizeof(uses)/sizeof(*uses));
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
static void text_facts(const XrXirSourceResult *result, const char *path) {
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(result->snapshot);
    CHECK(view && view->complete && view->diagnostic.status == XR_XIR_OK);
    const XrXirSourceDeclaration *function = NULL, *parameter = NULL;
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *decl = &view->declarations[i];
        if (!strcmp(decl->name, "unsaved")) { CHECK(!function); function = decl; }
    }
    CHECK(function);
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *decl = &view->declarations[i];
        if (decl->parent == function->id && !strcmp(decl->name, "value")) { CHECK(!parameter); parameter = decl; }
    }
    CHECK(parameter && function->kind == XR_XIR_SOURCE_FUNCTION);
    CHECK(function->exported && !function->parent && function->type.known && function->type.type == XR_XIR_I64);
    CHECK(function->parameter_count == 1 && function->parameters[0].known && function->parameters[0].type == XR_XIR_I64);
    CHECK(parameter->parent == function->id && parameter->kind == XR_XIR_SOURCE_PARAMETER);
    CHECK(parameter->type.known && parameter->type.type == XR_XIR_I64);
    CHECK(parameter->range.line == 1 && parameter->range.column == 19 && parameter->range.end_column == 24);
    CHECK(parameter->range.module == function->range.module && function->range.module < view->module_count);
    const XrXirSourceQueryModule *module = &view->modules[function->range.module];
    CHECK(module->identity && module->identity[0]);
    CHECK(path ? module->path && !strcmp(module->path, path) : !module->path);
    unsigned references = 0;
    for (uint32_t i = 0; i < view->reference_count; ++i) {
        const XrXirSourceReference *reference = &view->references[i];
        if (reference->declaration != parameter->id) continue;
        CHECK(reference->target == parameter->id && reference->access == XR_XIR_SOURCE_READ);
        if (reference->range.line!=1 || reference->range.column!=44 || reference->range.end_column!=49)
            fprintf(stderr,"entry reference expected 1:44-49, actual %d:%d-%d\n",reference->range.line,reference->range.column,reference->range.end_column);
        CHECK(reference->range.line == 1 && reference->range.column == 44 && reference->range.end_column == 49);
        ++references;
    }
    CHECK(references == 1);
}
static void text_static_string_conversions(XrXirSourceRequest request) {
    static const char text[] =
        "var bytes: Array<u8> = [65]\n"
        "print(string.fromRune(value: 'A'))\n"
        "print(string.fromUtf8(bytes[:]))\n"
        "print(string.fromUtf8Lossy(bytes[:]))\n"
        "print(string.fromRune('B'))\n"
        "print(string.fromUtf8Lossy(bytes[:]))\n"
        "print(string.fromUtf8(bytes[:]))\n";
    static const char *const names[] = {"fromUtf8", "fromUtf8Lossy", "fromRune"};
    static const uint32_t order[] = {3, 1, 2, 3, 2, 1};
    uint32_t owner = 0, ids[3] = {0}, seen = 0;
    request.stdlib_path = XR_SOURCE_TEXT_STDLIB;
    XrXirSourceResult result = {0};
    CHECK(text_check(&request, NULL, text, sizeof(text) - 1, text_limits(), &result) == XR_XIR_OK);
    const XrXirSourceView *view = xr_xir_compile_source_snapshot_view(result.snapshot);
    CHECK(view && view->complete);
    for (uint32_t i = 0; i < view->declaration_count; ++i) {
        const XrXirSourceDeclaration *d = &view->declarations[i];
        if (d->kind != XR_XIR_SOURCE_MEMBER) continue;
        for (unsigned n = 0; n < 3; ++n) {
            if (strcmp(d->name, names[n])) continue;
            CHECK(!ids[n] && d->native_identity == n + 1 && d->parent && d->parent <= view->declaration_count);
            CHECK(!owner || owner == d->parent);
            owner = d->parent;
            ids[n] = d->id;
            CHECK(d->type.known && d->type.type == XR_XIR_STRING);
            CHECK(d->parameter_count == 1 && d->parameters[0].known);
            CHECK((d->parameters[0].type == XR_XIR_RUNE) == (n == 2));
        }
    }
    CHECK(owner && !strcmp(view->declarations[owner - 1].name, "string") && ids[0] && ids[1] && ids[2]);
    for (uint32_t i = 0; i < view->reference_count; ++i) {
        const XrXirSourceReference *r = &view->references[i];
        if (r->access != XR_XIR_SOURCE_CALL || (r->target != ids[0] && r->target != ids[1] && r->target != ids[2])) continue;
        CHECK(seen < 6 && r->target == ids[order[seen] - 1] && r->range.line == (int)seen + 2);
        ++seen;
    }
    CHECK(seen == 6);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}
static void text_rejections(const XrXirSourceRequest *request) {
    const char embedded[] = {'x', '\0', 'x'};
    for (unsigned mode = 0; mode < 8; ++mode) {
        XrXirSourceRequest changed = *request; XrModuleIdentityAuthority authority = *request->authority;
        changed.authority = &authority;
        const char *logical = "root.xr", *text = entry_text; size_t length = sizeof(entry_text)-1;
        if (mode == 0) text = NULL;
        if (mode == 1) { text = embedded; length = sizeof(embedded); }
        if (mode == 2) logical = "other.xr";
        if (mode == 3) logical = "../root.xr";
        if (mode == 4) changed.entry_path = NULL;
        if (mode == 5) changed.authority = NULL;
        if (mode == 6) logical = NULL;
        if (mode == 7) length = SIZE_MAX;
        XrXirSourceResult result = {0};
        CHECK(text_check(&changed, logical, text, length, text_limits(), &result) ==
            (mode == 7 ? XR_XIR_BUDGET : XR_XIR_BAD_STRUCTURE));
        CHECK(!result.checked && !result.snapshot); text_physical_zero();
    }
}
static void fixed_receiving(const XrXirSourceRequest *request) {
    static const char text[] =
        "fn table()->[i64;3]{return [-9223372036854775808,-1,7]}\n"
        "fn keep(a:[i64;3])->[i64;3]{return a}\n"
        "fn unsignedTable(a:[u64;3])->[u64;3]{return a}\n"
        "fn shorter(a:[i64;2])->[i64;2]{return a}\n"
        "print(keep(table())[0])\nprint(unsignedTable([1;3])[0])\nprint(shorter([1;2])[0])\n";
    XrXirSourceResult source={0};
    CHECK(text_check(request,"root.xr",text,sizeof(text)-1,text_limits(),&source)==XR_XIR_OK);
    XrXirArtifact *closed=NULL,*lowered=NULL;
    CHECK(xr_xir_compile_specialize(source.checked,&closed,NULL,NULL)==XR_XIR_OK);
    xr_xir_compile_source_result_free(&source);
    XrXirCheckedPacket packet={0};
    CHECK(xr_xir_compile_checked_write(closed,&packet,NULL)==XR_XIR_OK);
    XrXirCtfeCallRequest call={.evaluation={.target=XR_XIR_HOST_TARGET,
        .limits={XR_XIR_CTFE_MAX_STEPS,XR_XIR_CTFE_MAX_FRAME_BYTES,23}},.call_depth=XR_XIR_CTFE_MAX_CALL_DEPTH};
    xr_sha256(packet.bytes,packet.length,call.evaluation.checked_identity);
    xr_xir_compile_checked_packet_free(&packet);
    CHECK(xr_xir_compile_lower(closed,&call.evaluation.target,NULL,&lowered,NULL)==XR_XIR_OK);
    xr_xir_compile_artifact_free(closed);
    call.evaluation.artifact=lowered;
    const XrXirModule *module=xr_xir_compile_artifact_module(lowered);
    const char *names[]={"table","keep","unsignedTable","shorter"};
    XrXirValue table={0},received={0};
    for (unsigned i=0;i<4;++i) {
        uint32_t f=0;
        for (;f<module->function_count;++f)
            if (module->functions[f].name_length==strlen(names[i]) &&
                !memcmp(module->functions[f].name,names[i],strlen(names[i]))) break;
        CHECK(f<module->function_count);
        call.evaluation.function=f;
        if (!i) {
            CHECK(xr_xir_compile_ctfe_calls(&call,&table)==XR_XIR_CTFE_OUTPUT_LIMIT && !table.type && !table.payload);
            call.evaluation.limits.output_bytes=24;
            CHECK(xr_xir_compile_ctfe_calls(&call,&table)==XR_XIR_CTFE_OK);
            call.evaluation.arguments=&table;call.evaluation.argument_count=1;
        } else if (i==1) {
            CHECK(xr_xir_compile_ctfe_calls(&call,&received)==XR_XIR_CTFE_OK);
            CHECK(received.payload!=table.payload && xr_xir_value_arena(&received)!=xr_xir_value_arena(&table));
        } else {
            XrXirValue invalid={0};
            CHECK(xr_xir_compile_ctfe_calls(&call,&invalid)==XR_XIR_CTFE_BAD_ARGUMENT && !invalid.type && !invalid.payload);
        }
    }
    xr_xir_value_drop(&table);
    xr_xir_compile_artifact_free(lowered);
    XrXirValue lane={0};
    CHECK(xr_xir_fixed_array_get(&received,0,&lane,NULL)==XR_XIR_VALUE_OK &&
        lane.type==XR_XIR_I64 && lane.payload==INT64_MIN);
    xr_xir_value_drop(&lane);xr_xir_value_drop(&received);text_physical_zero();
}
static void fixed_facts(const XrXirSourceResult *result, const char *path) {
    CHECK(path && result->checked && result->snapshot);
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(module);
    unsigned folded=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        for (uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if (op->op==XR_XIR_CONST_INT && op->type==XR_XIR_I64 && op->immediate==-24) ++folded;
        }
    }
    CHECK(folded==1);
}
static void array_capacity_context_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result->snapshot);
    const XrXirSourceSyntaxView *syntax=xr_xir_compile_source_snapshot_syntax(result->snapshot);
    CHECK(path && module && view && view->complete && syntax && syntax->reference_count==view->reference_count);
    uint32_t owner=0,member=0,calls=0,receivers=0,operations=0;
    for (uint32_t i=0;i<view->declaration_count;++i) {
        const XrXirSourceDeclaration *d=&view->declarations[i];
        if (d->kind!=XR_XIR_SOURCE_MEMBER || strcmp(d->name,"withCapacity")) continue;
        CHECK(!member && d->native_identity && d->parent && d->parent<=view->declaration_count);
        CHECK(d->generic_parent==d->parent && d->generic_parent_count==1);
        CHECK(d->parameter_count==1 && d->parameters[0].known && d->parameters[0].type==XR_XIR_I64);
        member=d->id;
        owner=d->parent;
    }
    CHECK(member && view->declarations[owner-1].native_identity && !strcmp(view->declarations[owner-1].name,"Array"));
    for (uint32_t i=0;i<view->reference_count;++i) {
        const XrXirSourceReference *r=&view->references[i];
        const XrXirSourceRange *token=&syntax->references[i];
        if (r->target==member) {
            CHECK(r->access==XR_XIR_SOURCE_CALL && token->line==(int)calls+2);
            CHECK(token->end_column-token->column==12);
            ++calls;
        }
        if (r->target==owner && token->line==3) {
            CHECK(r->access==XR_XIR_SOURCE_TYPE_USE && token->column==8 && token->end_column==13);
            ++receivers;
        }
    }
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        for (uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if (op->op!=XR_XIR_ARRAY_WITH_CAPACITY) continue;
            CHECK(op->type==body->result && xr_xir_array_element(module->types,op->type)==XR_XIR_U8);
            ++operations;
        }
    }
    CHECK(calls==2 && receivers==1 && operations==2);
}
static void fixed_field_receivers(const XrXirSourceRequest *request) {
    /* A ref struct receiver has a writable place, and so has a field that the
     * constructor has given a value. A read receiver may not acquire one by
     * grouping the field. */
    static const char *const cases[]={
        "struct Row { items:[u8;2]\nref edit(){((this.items))[0]=7} }\n",
        "struct Row { items:[u8;2]\ninit(){this.items=[1,2];(this.items)[0]=7} }\n",
        "struct Row { items:[u8;2]\nedit(){((this.items))[0]=7} }\n"
    };
    for (size_t i=0;i<sizeof(cases)/sizeof(*cases);++i) {
        XrXirSourceResult result={0};
        CHECK(text_check(request,"root.xr",cases[i],strlen(cases[i]),text_limits(),&result)==
            (i<2 ? XR_XIR_OK : XR_XIR_BAD_TYPE));
        if (i<2) CHECK(result.checked && result.snapshot);
        else CHECK(!result.checked && !result.snapshot);
        xr_xir_compile_source_result_free(&result);text_physical_zero();
    }
}
static void fixed_field_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    unsigned publications=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        if (body->name_length!=4 || memcmp(body->name,"edit",4)) continue;
        uint32_t place=UINT32_MAX,read=UINT32_MAX,updated=UINT32_MAX;
        for (uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if (op->op==XR_XIR_PLACE_READ) {
                CHECK(read==UINT32_MAX);
                place=op->args[0];
                read=body->parameter_count+i;
            } else if (op->op==XR_XIR_FIXED_ARRAY_UPDATE) {
                CHECK(read!=UINT32_MAX && updated==UINT32_MAX && op->args[1]==3);
                CHECK(op->args[0]<body->operand_count && body->operands[op->args[0]]==read);
                updated=body->parameter_count+i;
            } else if (op->op==XR_XIR_PLACE_WRITE) {
                CHECK(updated!=UINT32_MAX && op->args[0]==place && op->args[1]==updated);
                ++publications;
            }
        }
    }
    CHECK(publications==1);
}
/* The caller of `sort` lends the array to a library function. The order of runes
 * is the one written for them, which compares code points. */
static void rune_sort_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    unsigned calls=0,keys=0,writes=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        bool order=body->name_length==5 && !memcmp(body->name,"order",5);
        bool before=body->name_length==10 && !memcmp(body->name,"runeBefore",10);
        for (uint32_t i=0;(order || before) && i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            calls+=order && op->op==XR_XIR_CALL;
            writes+=order && (op->op==XR_XIR_ARRAY_SET || op->op==XR_XIR_PLACE_WRITE);
            keys+=before && op->op==XR_XIR_RUNE_TO_INTEGER && op->type==XR_XIR_I64;
        }
    }
    CHECK(calls==1 && keys==2 && !writes);
}
/* The caller of `join` hands the receiver to a library function. That one makes
 * the text of an element first and appends it and the separator in place. */
static void enum_join_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    unsigned calls=0,renders=0,texts=0,appends=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        bool render=body->name_length==6 && !memcmp(body->name,"render",6);
        if (!render && (body->name_length!=4 || memcmp(body->name,"join",4))) continue;
        renders+=render;
        for (uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if (op->op==XR_XIR_CALL && op->type==XR_XIR_STRING) ++*(render ? &calls : &texts);
            if (op->op==XR_XIR_STRING_APPEND) { CHECK(!render); ++appends; }
        }
    }
    CHECK(renders==1 && calls==1 && texts==1 && appends==2);
}
static void map_capture_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    unsigned bindings=0,views=0,queries=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        for (uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if (op->op==XR_XIR_RANGE_BORROW) ++views;
            if (op->op!=XR_XIR_FUNCTION_REF || !op->args[1]) continue;
            CHECK(op->args[1]==1 && op->args[0]<body->operand_count && (uint64_t)op->immediate<module->function_count);
            uint32_t cell=body->operands[op->args[0]];
            CHECK(cell>=body->parameter_count && cell-body->parameter_count<body->instruction_count);
            /* The closure holds a reference to the binding. */
            CHECK(body->instructions[cell-body->parameter_count].op==XR_XIR_PLACE_BORROW);
            uint32_t binding=body->instructions[cell-body->parameter_count].args[0];
            CHECK(binding>=body->parameter_count && binding-body->parameter_count<body->instruction_count);
            CHECK(body->instructions[binding-body->parameter_count].op==XR_XIR_LOCAL_NEW);
            ++bindings;
            const XrXirFunction *target=&module->functions[op->immediate];
            for (uint32_t n=0;n<target->instruction_count;++n) {
                const XrXirInstruction *use=&target->instructions[n];
                if (use->op!=XR_XIR_HASH_LEN) continue;
                uint32_t read=use->args[0]-target->parameter_count;
                CHECK(read<target->instruction_count && target->instructions[read].op==XR_XIR_PLACE_READ);
                CHECK(target->instructions[read].args[0]==0);
                ++queries;
            }
        }
    }
    CHECK(bindings==1 && views==1 && queries==1);
}
/* Every way out of the loop runs its own close, and no path runs two. */
static void iterator_closed_once(const XrXirFunction *body) {
    uint32_t closed[64]={0},queue[64],head=0,tail=0;
    CHECK(body->block_count && body->block_count<=64);
    /* A row holds one plus the closes in front of its block. */
    closed[0]=1;queue[tail++]=0;
    while(head<tail) {
        uint32_t b=queue[head++],count=closed[b];
        const XrXirBlock *block=&body->blocks[b];
        for(uint32_t i=block->first;i<block->first+block->count;++i)
            if(body->instructions[i].op==XR_XIR_ITERATOR_CLOSE) ++count;
        const XrXirInstruction *end=&body->instructions[block->first+block->count-1];
        if(end->op==XR_XIR_RETURN || end->op==XR_XIR_THROW || end->op==XR_XIR_UNWIND) CHECK(count==2);
        /* No block that can wait closes the iterator itself. */
        CHECK(!block->unwind || count==closed[b]);
        uint32_t targets[]={end->targets[0],end->targets[1],block->unwind?block->unwind-1:0};
        for(uint32_t e=0;e<3;++e) {
            uint32_t target=targets[e];
            if(!target) continue;
            CHECK(target<body->block_count && (!closed[target] || closed[target]==count));
            if(!closed[target]) {closed[target]=count;queue[tail++]=target;}
        }
    }
    CHECK(tail==body->block_count);
}
static void string_iteration_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result->snapshot);
    CHECK(path && module && view);
    unsigned created=0,pulled=0,results=0,closed=0,references=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        for(uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if(op->op==XR_XIR_STRING_RUNES) {++created;iterator_closed_once(body);}
            if(op->op==XR_XIR_ITERATOR_NEXT) ++pulled;
            if(op->op==XR_XIR_INVOKE_RESULT && op->type==XR_XIR_RUNE) {
                CHECK((uint64_t)op->immediate<i && body->instructions[op->immediate].op==XR_XIR_ITERATOR_NEXT);
                ++results;
            }
            if(op->op==XR_XIR_ITERATOR_CLOSE) ++closed;
            CHECK(op->op!=XR_XIR_ITERATOR_NTH);
        }
    }
    for(uint32_t i=0;i<view->reference_count;++i) {
        const XrXirSourceReference *r=&view->references[i];
        if(r->access!=XR_XIR_SOURCE_CALL) continue;
        CHECK(r->target && r->target<=view->declaration_count);
        const XrXirSourceDeclaration *d=&view->declarations[r->target-1];
        if(d->kind!=XR_XIR_SOURCE_MEMBER || strcmp(d->name,"runes")) continue;
        CHECK(d->native_identity && d->parent && d->parent<=view->declaration_count);
        CHECK(!strcmp(view->declarations[d->parent-1].name,"string"));
        CHECK(r->range.line==2 && r->range.column==1 && r->range.end_column==4);
        ++references;
    }
    CHECK(created==1);
    CHECK(pulled==1 && results==1);
    /* The loop exit, the error edges of HAS_NEXT and NEXT, and a cancelled wait. */
    CHECK(closed==4);
    CHECK(references==1);
}
static void class_array_view_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    unsigned arrays=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        for (uint32_t i=0;i<body->instruction_count;++i) {
            const XrXirInstruction *op=&body->instructions[i];
            if (op->op!=XR_XIR_ARRAY_NEW) continue;
            XrXirType element=xr_xir_array_element(module->types,op->type);
            CHECK(xr_xir_type_is_class(module->types,element) && op->args[1]==2);
            CHECK(op->args[0]<=body->operand_count && body->operand_count-op->args[0]>=2);
            for (uint32_t p=0;p<2;++p)
                CHECK(xr_xir_operand_type(body,body->operands[op->args[0]+p])==element);
            ++arrays;
        }
    }
    CHECK(arrays==1);
}
static void text_effect_node_cancellation(const XrXirArtifact *checked) {
    /* Reuse the admitted body for every prefix, including a cancellation
     * inside the effect node span. The final retry must own a fresh result. */
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes,polls=0;
    for(size_t stop=0;stop<=polls;stop=fault_point_next(stop,polls+1)) {
        TextCancel state={0,stop};
        XrCompileRequestControl control={0};
        XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&state};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        XirEffectInput input={&checked->module,checked->construction,&control};
        XrXirEffects *pending=NULL;
        XrXirStatus status=xir_effects_prepare_verified_input(&checked->context,input,NULL,&pending,NULL);
        if(!stop) {
            CHECK(status==XR_XIR_OK&&pending&&state.polls);
            polls=state.polls;
        } else CHECK(status==XR_XIR_CANCELLED&&!pending);
        xr_xir_compile_effects_free(pending);
        CHECK(source_fixture_compile_live==live&&source_fixture_compile_bytes==bytes);
    }
    XirEffectInput input={&checked->module,checked->construction,NULL};
    XrXirEffects *pending=NULL;
    CHECK(xir_effects_prepare_verified_input(&checked->context,input,NULL,&pending,NULL)==XR_XIR_OK&&pending);
    xr_xir_compile_effects_free(pending);
    CHECK(source_fixture_compile_live==live&&source_fixture_compile_bytes==bytes);
    printf("Effect nodes cancellation prefixes=%zu balanced\n",polls);
}
static void text_binary_rewind(const XrXirSourceRequest *request) {
    /* A discarded multiplication precedes a live addition. The return then
     * crosses an expression block while earlier operators await operands. */
    static const char source[] =
        "fn mix(n:i64)->i64 {\n"
        " for(var i=0;i<n;n*99){break}\n"
        " const x=n+1\n"
        " return x-2+3-4+5-6+7-8+9-10+11-12+13-14+15-16+17-18+19-20\n"
        "}\n"
        "print(mix(52))\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,"root.xr",source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    CHECK(module&&result.snapshot);
    uint32_t arithmetic=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *fn=&module->functions[f];
        if(fn->name_length!=3||memcmp(fn->name,"mix",3))continue;
        for(uint32_t i=0;i<fn->instruction_count;++i) {
            const XrXirInstruction *op=&fn->instructions[i];
            CHECK(op->op!=XR_XIR_MUL_INT);
            if(op->op!=XR_XIR_ADD_INT&&op->op!=XR_XIR_SUB_INT)continue;
            CHECK(op->op==(arithmetic%2 ? XR_XIR_SUB_INT : XR_XIR_ADD_INT));
            ++arithmetic;
        }
    }
    CHECK(arithmetic==20);
    text_effect_node_cancellation(result.checked);
    xr_xir_compile_source_result_free(&result);text_physical_zero();
}
static void text_expression_nesting(const XrXirSourceRequest *request) {
    /* The callback is four full expressions deep. The conditional return
     * leaves the surrounding arms, while the other path finishes normally. */
    static const char source[] =
        "fn seed()->i64{return 7}\nfn pick(cb:fn()->i64,n:i64)->i64{\n"
        " const a=match(n){\n  0=>{\n   const b=match(n){\n    0=>{\n"
        "     const c=match(n){0=>{const d=cb();d+1},_=>0}\n"
        "     if(c==8){return c+2}\n     c\n    },_=>0}\n   b+1\n"
        "  },_=>1}\n return a\n}\nprint(pick(seed,0))\nprint(pick(seed,1))\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,"root.xr",source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    CHECK(module&&result.snapshot);
    uint32_t calls=0,returns=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *fn=&module->functions[f];
        if(fn->name_length!=4||memcmp(fn->name,"pick",4))continue;
        for(uint32_t i=0;i<fn->instruction_count;++i) {
            if(fn->instructions[i].op==XR_XIR_CALL_INDIRECT)++calls;
            if(fn->instructions[i].op==XR_XIR_RETURN)++returns;
        }
    }
    CHECK(calls==1&&returns==2);
    xr_xir_compile_source_result_free(&result);text_physical_zero();
}
static void text_step_rewind(const XrXirSourceRequest *request) {
    /* A discarded step must not split the later statements or add an
     * extra temporary. The final print spans an allocation boundary. */
    static const char source[] =
        "fn seed()->i64{return 7}\nfn invoke(cb:fn()->i64,n:i64)->i64{\n const saved=cb\n"
        " for(var i=0;i<n;saved()){break}\n print(saved())\n print(saved())\n"
        " print(saved())\n print(saved())\n return saved()+n\n}\nprint(invoke(seed,3))\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,"root.xr",source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    CHECK(module&&result.snapshot);
    uint32_t found=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *fn=&module->functions[f];
        if(fn->name_length!=6||memcmp(fn->name,"invoke",6))continue;
        uint32_t calls=0;
        for(uint32_t i=0;i<fn->instruction_count;++i)calls+=fn->instructions[i].op==XR_XIR_CALL_INDIRECT;
        CHECK(calls==5);
        ++found;
    }
    CHECK(found==1);
    xr_xir_compile_source_result_free(&result);text_physical_zero();
}
static void match_payload_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    unsigned found=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        if (body->name_length!=4 || memcmp(body->name,"pick",4)) continue;
        const XrXirInstruction *test=NULL;
        for (uint32_t i=0;i<body->instruction_count;++i)
            if (body->instructions[i].op==XR_XIR_BRANCH) { CHECK(!test);test=&body->instructions[i]; }
        CHECK(test && test->targets[0]!=test->targets[1]);
        for (uint32_t arm=0;arm<2;++arm) {
            uint32_t fields=0;
            CHECK(test->targets[arm]<body->block_count);
            const XrXirBlock *block=&body->blocks[test->targets[arm]];
            for (uint32_t i=block->first;i<block->first+block->count;++i) {
                const XrXirInstruction *get=&body->instructions[i];
                if (get->op!=XR_XIR_ENUM_GET) continue;
                CHECK(get->immediate==arm && get->args[1]==fields);
                ++fields;
            }
            CHECK(fields==2);
        }
        ++found;
    }
    CHECK(found==1);
}

static void text_match_complex_arms(const XrXirSourceRequest *request) {
    static const char source[] =
        "enum Kind{A,B}\n"
        "fn guarded(x:Kind,cb:fn()->bool)->i64{return match(x){"
        "Kind.A if (cb())=>1,Kind.A=>2,Kind.B=>3}}\n"
        "fn block(x:Kind,cb:fn()->bool){match(x){Kind.A=>{print(cb())},Kind.B=>{print(false)}}}\n"
        "type Fn=fn()->i64\n"
        "fn make(n:i64)->Fn{return fn()->i64{return n}}\n"
        "fn nested(x:Kind)->Fn{return match(x){Kind.A=>match(x){Kind.A=>make(1),Kind.B=>make(2)},Kind.B=>make(3)}}\n"
        "fn wrapped(x:Kind)->Fn?{return match(x){Kind.A=>make(1),Kind.B=>make(2)}}\n"
        "fn pair(x:Kind)->(Fn,i64){return match(x){Kind.A=>(make(1),1),Kind.B=>(make(2),2)}}\n"
        "enum Action{Run{cb:Fn}}\n"
        "fn bound(x:Action)->i64{return match(x){Action.Run{cb}=>cb()}}\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,"root.xr",source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    CHECK(module && result.snapshot);
    static const char *const names[]={"guarded","block","nested","wrapped","pair","bound"};
    unsigned found=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        for (unsigned n=0;n<sizeof(names)/sizeof(names[0]);++n) {
            if (body->name_length!=strlen(names[n]) || memcmp(body->name,names[n],body->name_length)) continue;
            found|=1u<<n;
        }
    }
    CHECK(found==(1u<<(sizeof(names)/sizeof(names[0])))-1);
    xr_xir_compile_source_result_free(&result);text_physical_zero();
}

static void scalar_and_callable_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirModule *module=xr_xir_compile_artifact_module(result->checked);
    CHECK(path && module && result->snapshot);
    /* An assignment stores the callable itself, without a copy of its own, and
     * the write ends the one that it replaces. Only the last one is left to
     * end with the function. */
    unsigned found=0;
    for (uint32_t f=0;f<module->function_count;++f) {
        const XrXirFunction *body=&module->functions[f];
        bool keep=body->name_length==4 && !memcmp(body->name,"keep",4);
        if (!keep && (body->name_length!=6 || memcmp(body->name,"scalar",6))) continue;
        uint32_t locals=0,releases=0;
        for (uint32_t i=0;i<body->instruction_count;++i) {
            locals+=body->instructions[i].op==XR_XIR_LOCAL_NEW;
            releases+=body->instructions[i].op==XR_XIR_RELEASE;
        }
        CHECK(locals==1 && releases==(keep ? 1u : 0u));
        ++found;
    }
    CHECK(found==2);
}
/* Function, parameters and locals cross the first four name blocks. The
 * outer binding remains visible after the nested return and scope exit. */
static const char scoped_names[] =
    "fn choose(n:i64,flag:bool)->i64 {\n"
    " var value=n\n if(flag) {\n  var value=n+1\n  var inside=value\n  return inside\n }\n"
    " var after=value\n return after\n}\n";
static void scoped_name_facts(const XrXirSourceResult *result,const char *path) {
    const XrXirSourceView *view=xr_xir_compile_source_snapshot_view(result->snapshot);
    CHECK(path && result->checked && view && view->complete);
    uint32_t outer=0,inner=0;
    for (uint32_t i=0;i<view->declaration_count;++i) {
        const XrXirSourceDeclaration *decl=&view->declarations[i];
        if (strcmp(decl->name,"value")) continue;
        CHECK(decl->kind==XR_XIR_SOURCE_BINDING && decl->type.known && decl->type.type==XR_XIR_I64);
        if (decl->range.line==2) { CHECK(!outer);outer=decl->id; }
        else { CHECK(!inner && decl->range.line==4);inner=decl->id; }
    }
    CHECK(outer && inner && outer!=inner);
    unsigned reads=0;
    for (uint32_t i=0;i<view->reference_count;++i) {
        const XrXirSourceReference *ref=&view->references[i];
        if (ref->declaration!=inner && ref->declaration!=outer) continue;
        CHECK(ref->access==XR_XIR_SOURCE_READ && ref->target==ref->declaration);
        CHECK(ref->range.line==(ref->declaration==inner ? 5 : 8));
        reads|=ref->declaration==inner ? 1u : 2u;
    }
    CHECK(reads==3);
}
static void text_allocations(const XrXirSourceRequest *request,const char *source,size_t length,
    void (*facts)(const XrXirSourceResult *,const char *)) {
    size_t sites = 0; XrCompileResourceStats required = {0};
    for (size_t probe = 0; probe <= sites; probe = fault_point_next(probe, sites + 1)) {
        source_fixture_compile_attempts = 0;
        source_fixture_compile_fail_at = probe ? probe-1 : SIZE_MAX;
        source_fixture_compile_injected = false;
        XrXirSourceResult result = {0};
        XrXirStatus status = text_check(request, "root.xr", source, length, text_limits(), &result);
        if (!probe) {
            CHECK(status == XR_XIR_OK && result.checked && result.snapshot);
            sites = source_fixture_compile_attempts; required = text_stats; CHECK(sites);
            facts(&result, request->entry_path);
        } else {
            CHECK(status == XR_XIR_OUT_OF_MEMORY && source_fixture_compile_injected);
            CHECK(source_fixture_compile_attempts > source_fixture_compile_fail_at);
            CHECK(!result.checked && !result.snapshot);
        }
        xr_xir_compile_source_result_free(&result); text_physical_zero();
    }
    source_fixture_compile_fail_at = SIZE_MAX; source_fixture_compile_injected = false;
    for (int delta = -1; delta <= 1; ++delta) {
        CHECK(required.peak_bytes > 1 && required.peak_bytes < INT64_MAX);
        XrCompileResourceLimits limits = {XR_COMPILE_MEMORY_FINITE,
            (uint64_t)((int64_t)required.peak_bytes + delta),true};
        XrXirSourceResult result = {0};
        CHECK(text_check(request, "root.xr", source, length, limits, &result) ==
            (delta < 0 ? XR_XIR_MEMORY_LIMIT : XR_XIR_OK));
        if (delta < 0) CHECK(!result.checked && !result.snapshot); else facts(&result, request->entry_path);
        xr_xir_compile_source_result_free(&result); text_physical_zero();
    }
    printf("Entry text fresh allocation sites=%zu; held-memory exact/minus1/plus1; physical=0/0\n", sites);
}
static void text_null_descriptor(const XrXirSourceRequest *prototype) {
    XrCompileResourceLimits limits=text_limits();XrXirCompileContext context={0};XrCompilerSession *session=NULL;
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    context.limits=xr_xir_compile_default_limits();CHECK(xr_compile_session_new(context.resources,&session)==XR_COMPILE_RESOURCE_OK);
    XrXirSourceRequest request=*prototype;request.context=&context;request.session=session;
    XrXirSourceResult result={0};XrXirSourceDiagnostic diagnostic={0};XrXirSourceFailure failure={0};
    size_t attempts=source_fixture_compile_attempts,live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    CHECK(xr_xir_compile_source_check_text(&request,NULL,&result,&diagnostic,&failure)==XR_XIR_BAD_STRUCTURE);
    CHECK(diagnostic.status==XR_XIR_BAD_STRUCTURE&&!result.checked&&!result.snapshot&&!failure.path);
    CHECK(source_fixture_compile_attempts==attempts&&source_fixture_compile_live==live&&source_fixture_compile_bytes==bytes);
    xr_compile_session_free(session);xr_compile_resources_release(context.resources);text_physical_zero();
}

static XrXirStatus prepare_methods(const XrXirArtifact *artifact, XirClassMethodIndex *index) {
    return xir_compile_class_method_index_prepare(xr_xir_compile_artifact_context(artifact),
        xr_xir_compile_artifact_module(artifact), index, NULL);
}

static void class_method_index_allocations(const XrXirArtifact *closed) {
    size_t live = source_fixture_compile_live, bytes = source_fixture_compile_bytes;
    size_t before = source_fixture_compile_attempts;
    XirClassMethodIndex index = {0};
    CHECK(prepare_methods(closed, &index) == XR_XIR_OK && index.functions);
    size_t attempts = source_fixture_compile_attempts - before;
    CHECK(prepare_methods(closed, &index) == XR_XIR_OK && source_fixture_compile_attempts == before + attempts);
    xir_compile_class_method_index_free(&index);
    CHECK(attempts && source_fixture_compile_live == live && source_fixture_compile_bytes == bytes);
    for (size_t n = 0; n < attempts; n = fault_point_next(n, attempts)) {
        source_fixture_compile_injected = false;
        source_fixture_compile_fail_at = source_fixture_compile_attempts + n;
        CHECK(prepare_methods(closed, &index) == XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && !index.functions && !index.slots);
        CHECK(source_fixture_compile_live == live && source_fixture_compile_bytes == bytes);
    }
    source_fixture_compile_fail_at = SIZE_MAX;
    source_fixture_compile_injected = false;
}

typedef struct MethodVisits {
    XirClassMethodTarget rows[2];
    uint32_t count;
    bool stop;
} MethodVisits;

static XrXirStatus record_method_visit(void *owner,const XirClassMethodTarget *target) {
    MethodVisits *visits=owner;
    CHECK(visits->count<2);
    visits->rows[visits->count++]=*target;
    return visits->stop ? XR_XIR_BUDGET : XR_XIR_OK;
}

/* A library has to prepare for children it cannot see yet. A complete
 * program with the same leaves need not materialize these transactions. */
static void class_leaf_stages(XrXirSourceRequest request) {
    static const char text[] =
        "export open class Automatic { value: i64 = 7 }\n"
        "export open class Manual { value: i64; init(n: i64) { this.value = n } }\n"
        "export class Local { private init() {} }\n";
    for (unsigned library = 0; library < 2; ++library) {
        request.linkage_kind = library ? XR_XIR_LIBRARY : XR_XIR_PROGRAM;
        XrXirSourceResult source = {0};
        CHECK(text_check(&request, NULL, text, sizeof(text) - 1, text_limits(), &source) == XR_XIR_OK);
        XirClassMethodIndex index = {0};
        CHECK(prepare_methods(source.checked, &index) == XR_XIR_OK);
        const XrXirNominalTable *table = xr_xir_compile_artifact_module(source.checked)->types->nominals;
        CHECK(table && table->declarations && table->count == 3);
        unsigned open_count = 0;
        for (uint32_t n = 0; n < table->count; ++n) {
            bool is_open = (table->declarations[n].flags & XR_XIR_NOMINAL_OPEN) != 0;
            if (is_open) ++open_count;
            CHECK(index.constructors[n] && !index.has_child[n]);
            CHECK((index.field_helpers[n] != 0) == (library && is_open));
        }
        CHECK(open_count == 2);
        xir_compile_class_method_index_free(&index);
        xr_xir_compile_source_result_free(&source);
        text_physical_zero();
    }
}

/* Keep the entry point that commits the fields separate from their computation. */
static void computed_class_fields(XrXirSourceRequest request) {
    static const char text[] =
        "class Values { counts: Map<string, i64>; init(n: i64) { this.counts = {\"one\": n, \"two\": n + 1} } }\n"
        "class Forward { value: i64; index: i64; init(n: i64) { this.value = n; this.index = 0 } }\n"
        "class Empty { data: Array<u8>; init() { this.data = Array<u8>() } }\n";
    request.linkage_kind = XR_XIR_PROGRAM;
    XrXirSourceResult source = {0};
    CHECK(text_check(&request, NULL, text, sizeof(text) - 1, text_limits(), &source) == XR_XIR_OK);
    XirClassMethodIndex index = {0};
    CHECK(prepare_methods(source.checked, &index) == XR_XIR_OK);
    const XrXirNominalTable *table = xr_xir_compile_artifact_module(source.checked)->types->nominals;
    CHECK(table && table->declarations && table->count == 3);
    for (uint32_t n = 0; n < table->count; ++n) {
        XrXirLiteral name = table->declarations[n].name;
        bool computed = name.length == 6 && !memcmp(name.bytes, "Values", 6);
        CHECK(index.constructors[n] && !index.has_child[n]);
        CHECK((index.field_helpers[n] != 0) == computed);
    }
    xir_compile_class_method_index_free(&index);
    xr_xir_compile_source_result_free(&source);
    text_physical_zero();
}

static void class_method_index_program(const XrXirSourceRequest *request, uint32_t child) {
    static const char definitions[] =
        "export open class Box { value:i64; init(value:i64){this.value=value}\n"
        " first()->i64{return this.value} second()->i64{return 1} }\n"
        "class Other { value:i64; init(value:i64){this.value=value}\n"
        " first()->i64{return this.value} }\n"
        "fn run(value:Box)->i64{return value.first()+value.second()}\n";
    static const char subclass[] = "class Child extends Box { init(value:i64){super(value)} }\n";
    static const char override_child[] =
        "class Child extends Box { init(value:i64){super(value)}\n"
        " override first()->i64{return 42} }\n";
    char text[sizeof(definitions) + sizeof(override_child)];
    int length = snprintf(text,sizeof(text),"%s%s",definitions,child==2 ? override_child : child ? subclass : "");
    CHECK(length > 0 && (size_t)length < sizeof(text));

    XrXirSourceResult source = {0};
    CHECK(text_check(request,NULL,text,(size_t)length,text_limits(),&source) == XR_XIR_OK);
    XirClassMethodIndex index = {0}, foreign = {0};
    XrXirArtifact *closed = NULL, *other = NULL;
    CHECK(xr_xir_compile_specialize(source.checked,&closed,NULL,NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_specialize(source.checked,&other,NULL,NULL) == XR_XIR_OK);
    if (!child) class_method_index_allocations(closed);

    CHECK(prepare_methods(closed,&index) == XR_XIR_OK && prepare_methods(other,&foreign) == XR_XIR_OK);
    CHECK(prepare_methods(other,&index) == XR_XIR_BAD_STRUCTURE);
    const XrXirModule *module = xr_xir_compile_artifact_module(closed);
    uint32_t sites = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *body = &module->functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op != XR_XIR_CLASS_METHOD_REF) continue;
            ++sites;
            XrXirType receiver = xr_xir_operand_type(body,op->args[0]);
            XirClassMethodTarget selected = {0}, result = {0};
            CHECK(xir_compile_class_method_site(module,&index,f,i,receiver,&selected,NULL) == XR_XIR_OK);
            CHECK(selected.function == (uint32_t)op->immediate && selected.receiver_type == receiver);
            MethodVisits direct={0}, stopped={.stop=true}, denied={0};
            size_t attempts=source_fixture_compile_attempts;
            CHECK(xir_compile_class_method_site_candidates(module,&index,f,i,record_method_visit,&direct,NULL)==XR_XIR_OK);
            const XrXirFunction *anchor=&module->functions[selected.function];
            bool overridden=child==2 && anchor->name_length==5 && !memcmp(anchor->name,"first",5);
            CHECK(direct.count==(overridden?2u:1u));
            CHECK(direct.rows[0].function==selected.function && direct.rows[0].receiver_type==receiver);
            if(overridden) CHECK(direct.rows[1].function!=selected.function && direct.rows[1].receiver_type!=receiver);
            CHECK(xir_compile_class_method_site_candidates(module,&index,f,i,record_method_visit,&stopped,NULL)==XR_XIR_BUDGET);
            CHECK(stopped.count==1 && stopped.rows[0].function==selected.function);
            CHECK(xir_compile_class_method_site_candidates(module,&index,f,body->instruction_count,record_method_visit,
                &denied,NULL)==XR_XIR_BAD_STRUCTURE);
            TextCancel cancel={0,1};
            XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&cancel};
            XrCompileRequestControl control={0};
            CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
            CHECK(xir_compile_class_method_site_candidates(module,&index,f,i,record_method_visit,&denied,&control)==XR_XIR_CANCELLED);
            CHECK(!denied.count && source_fixture_compile_attempts==attempts);
            CHECK(xir_compile_class_method_index_target(module,&foreign,f,i,&result,NULL) == XR_XIR_BAD_STRUCTURE);
            CHECK(xir_compile_class_method_index_target(module,&index,f,body->instruction_count,&result,NULL) ==
                XR_XIR_BAD_STRUCTURE);
            CHECK(xir_compile_class_method_index_target(module,&index,f,i,&result,NULL) ==
                (child ? XR_XIR_UNRESOLVED : XR_XIR_OK));
            if (child) CHECK(!result.function && !result.receiver_type);
            else CHECK(result.function == selected.function && result.receiver_type == receiver);
        }
    }
    CHECK(sites == 2);
    xir_compile_class_method_index_free(&index);
    xir_compile_class_method_index_free(&foreign);
    xr_xir_compile_artifact_free(other);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&source);
    text_physical_zero();
}

typedef struct MethodRootRows {
    const XrXirModule *module;
    uint32_t functions[3],cells[3][4],counts[3],used;
} MethodRootRows;
static XrXirStatus method_root_row(void *owner,const XrXirCompileContext *context,
    const XrXirViewRootEvent *event) {
    (void)context;
    MethodRootRows *rows=owner;
    if(event->kind!=XR_XIR_VIEW_ROOT_CELL)return XR_XIR_OK;
    const XrXirFunction *method=&rows->module->functions[event->function];
    if(!xr_xir_range_of_view(rows->module->types,method,&method->instructions[event->instruction]))return XR_XIR_OK;
    const XrXirFunction *caller=&rows->module->functions[event->root_function];
    CHECK(caller->name_length==6 && !memcmp(caller->name,"sample",6));
    uint32_t i=0;
    while(i<rows->used && rows->functions[i]!=event->function)++i;
    CHECK(i<3 && rows->counts[i]<4);
    if(i==rows->used)rows->functions[rows->used++]=event->function;
    rows->cells[i][rows->counts[i]++]=event->root_value;
    return XR_XIR_OK;
}
static void method_root_replay(const XrXirSourceRequest *request) {
    static const char source[] =
        "class Base {\n"
        "    value:i64\n"
        "    init(value:i64){this.value=value}\n"
        "    first(xs:Slice<i64>)->i64{var p:Slice<i64>=xs[:];return this.value+p[0]}\n"
        "    second(xs:Slice<i64>)->i64{var q:Slice<i64>=xs[:];return this.value+q[1]}\n"
        "}\n"
        "class Child extends Base {\n"
        "    init(value:i64){super(value)}\n"
        "    override first(xs:Slice<i64>)->i64{var p:Slice<i64>=xs[:];return this.value-p[0]}\n"
        "}\n"
        "fn both(b:Base,a:Slice<i64>,z:Slice<i64>)->i64 {\n"
        "    const saved=b.second\n"
        "    return saved(a)+saved(z)+b.first(a)\n"
        "}\n"
        "fn inherited(c:Child,a:Slice<i64>)->i64 {return c.second(a)}\n"
        "fn again(c:Child,a:Slice<i64>)->i64 {return c.second(a)}\n"
        "fn sample() {\n"
        "    var x=[1,2]\n"
        "    var y=[3,4]\n"
        "    var a:Slice<i64>=x[:]\n"
        "    var z:Slice<i64>=y[:]\n"
        "    var extra=[5,6];var w:Slice<i64>=extra[:]\n"
        "    var other=[7,8];var t:Slice<i64>=other[:]\n"
        "    print(both(Base(10),a,z),both(Child(20),a,z),inherited(Child(30),w),again(Child(40),t))\n"
        "}\n"
        "sample()\n";
    XrXirSourceResult result={0};
    CHECK(text_check(request,NULL,source,sizeof(source)-1,text_limits(),&result)==XR_XIR_OK);
    const XrXirModule *module=xr_xir_compile_artifact_module(result.checked);
    XirEffectInput input={module,xr_xir_compile_artifact_construction(result.checked),NULL};
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    XrCompileResourceLimits limits=text_limits();
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);
    MethodRootRows rows={.module=module};
    size_t attempts=source_fixture_compile_attempts;
    size_t live=source_fixture_compile_live,bytes=source_fixture_compile_bytes;
    CHECK(xir_compile_view_roots_verified(&context,input,method_root_row,&rows,NULL)==XR_XIR_OK);
    attempts=source_fixture_compile_attempts-attempts;
    CHECK(attempts && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    CHECK(rows.used==3);
    uint32_t singles=0, inherited=0;
    for(uint32_t i=0;i<rows.used;++i) {
        const XrXirFunction *method=&module->functions[rows.functions[i]];
        if(method->name_length==5 && !memcmp(method->name,"first",5)) {
            CHECK(rows.counts[i]==1);
            ++singles;
        } else {
            CHECK(method->name_length==6 && !memcmp(method->name,"second",6));
            /* Saved calls and separate callers of the same inherited method
             * all contribute their own actual owner, even on a cache hit. */
            CHECK(rows.counts[i]==4);
            for(uint32_t j=0;j<rows.counts[i];++j)
                for(uint32_t k=0;k<j;++k)CHECK(rows.cells[i][j]!=rows.cells[i][k]);
            ++inherited;
        }
    }
    CHECK(singles==2 && inherited==1);
    /* Corrupt only the second caller's binding. A complete enumeration from
     * its predecessor cannot authorize this malformed producer. */
    XrXirFunction functions[32];
    XrXirInstruction instructions[32];
    CHECK(module->function_count<=32);
    memcpy(functions,module->functions,module->function_count*sizeof(*functions));
    XrXirModule bad=*module;bad.functions=functions;
    XirClassMethodIndex index={0};
    CHECK(xir_compile_class_method_index_prepare(&context,&bad,&index,NULL)==XR_XIR_OK);
    uint32_t checked=0;
    for(uint32_t f=0;f<module->function_count;++f) {
        XrXirFunction *body=functions+f;
        if(body->name_length!=5 || memcmp(body->name,"again",5))continue;
        CHECK(body->instruction_count<=32);
        memcpy(instructions,body->instructions,body->instruction_count*sizeof(*instructions));
        body->instructions=instructions;
        for(uint32_t i=0;i<body->instruction_count;++i) {
            if(instructions[i].op!=XR_XIR_CLASS_METHOD_REF)continue;
            XirClassMethodSite site={0};
            CHECK(xir_compile_class_method_binding(&bad,&index,f,i,&site,NULL)==XR_XIR_OK);
            instructions[i].type=XR_XIR_BOOL;
            CHECK(xir_compile_class_method_binding(&bad,&index,f,i,&site,NULL)==XR_XIR_BAD_TYPE);
            CHECK(!site.slot && !site.receiver && !site.anchor_receiver);
            XirEffectInput invalid=input;invalid.module=&bad;
            XrXirDiagnostic diagnostic={0};
            CHECK(xir_compile_view_roots_verified(&context,invalid,NULL,NULL,&diagnostic)==XR_XIR_BAD_TYPE);
            CHECK(diagnostic.function==f && diagnostic.instruction==i);
            ++checked;
        }
    }
    xir_compile_class_method_index_free(&index);
    CHECK(checked==1 && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    for(size_t n=0;n<attempts;n=fault_point_next(n,attempts)) {
        MethodRootRows prefix={.module=module};
        source_fixture_compile_injected=false;
        source_fixture_compile_fail_at=source_fixture_compile_attempts+n;
        CHECK(xir_compile_view_roots_verified(&context,input,method_root_row,&prefix,NULL)==XR_XIR_OUT_OF_MEMORY);
        CHECK(source_fixture_compile_injected && source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
    }
    source_fixture_compile_fail_at=SIZE_MAX;
    source_fixture_compile_injected=false;
    size_t polls=0;
    unsigned cancelled_calls=0;
    for(size_t trigger=0;trigger<=polls;trigger=fault_point_next(trigger,polls+1)) {
        TextCancel state={0,trigger};
        XrCompileRequestOptions options={.cancel_poll=text_cancel_poll,.cancel_context=&state};
        XrCompileRequestControl control={0};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        input.control=&control;
        MethodRootRows prefix={.module=module};
        XrXirDiagnostic diagnostic={0};
        XrXirStatus status=xir_compile_view_roots_verified(&context,input,method_root_row,&prefix,&diagnostic);
        CHECK(status==(trigger?XR_XIR_CANCELLED:XR_XIR_OK));
        if(trigger && diagnostic.function<module->function_count) {
            const XrXirFunction *caller=&module->functions[diagnostic.function];
            if(caller->name_length==5 && !memcmp(caller->name,"again",5) &&
                diagnostic.instruction<caller->instruction_count &&
                caller->instructions[diagnostic.instruction].op==XR_XIR_CLASS_METHOD_REF)
                cancelled_calls|=4u;
            if(caller->name_length==4 && !memcmp(caller->name,"both",4) &&
                diagnostic.instruction<caller->instruction_count &&
                caller->instructions[diagnostic.instruction].op==XR_XIR_CALL_INDIRECT) {
                unsigned ordinal=0;
                for(uint32_t i=0;i<diagnostic.instruction;++i)
                    ordinal+=caller->instructions[i].op==XR_XIR_CALL_INDIRECT;
                if(ordinal<2)cancelled_calls|=1u<<ordinal;
            }
        }
        CHECK(source_fixture_compile_live==live && source_fixture_compile_bytes==bytes);
        if(!trigger) {
            polls=state.polls;
            CHECK(polls && prefix.used==rows.used);
        }
    }
    CHECK(cancelled_calls==7);
    printf("Method root replay allocations=%zu polls=%zu\n",attempts,polls);
    xr_compile_resources_release(context.resources);
    xr_xir_compile_source_result_free(&result);
    text_physical_zero();
}

static void class_method_index_evaluation(const XrXirSourceRequest *request) {
    static const char text[] =
        "fn make<T:Copyable>()->i64{return comptime {const v:Array<T>=[];len(v)+42}}\n"
        "export fn run()->i64{return make<i8>()+make<string>()-42}\n";
    XrXirSourceResult source = {0};
    CHECK(text_check(request,NULL,text,sizeof(text)-1,text_limits(),&source) == XR_XIR_OK);
    const XrXirConstruction *original = source.checked->construction;
    XrXirComptimeTable table = *xr_xir_compile_construction_comptime(original);
    CHECK(table.binding_count > 1);
    --table.binding_count;
    XrXirConstructionSpec spec = {original->rows,original->count,
        original->materializations,original->materialization_count,&table,NULL};
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(source.checked);
    XrXirModule built = source.checked->module;
    built.stage = XR_XIR_BUILT;
    XrXirConstruction *construction = NULL;
    CHECK(xr_xir_compile_construction_new_v6(context,built.types,&spec,
        xr_xir_compile_construction_slots(original),&construction,NULL) == XR_XIR_OK);
    XrXirArtifact *unresolved = NULL, *evaluation = NULL;
    CHECK(xr_xir_compile_check_v2(context,&built,construction,&unresolved,NULL) == XR_XIR_OK);
    xr_xir_compile_construction_free(construction);
    XirComptimePending *pending = NULL;
    CHECK(xr_xir_compile_comptime_pending(unresolved,&pending,NULL,NULL) == XR_XIR_OK && pending);
    CHECK(xr_xir_compile_comptime_pending_specialize(pending,&evaluation,NULL,NULL) == XR_XIR_OK);
    const XrXirModule *module = xr_xir_compile_artifact_module(evaluation);
    CHECK(module && module->stage == XR_XIR_CHECKED && module->linkage_kind == XR_XIR_PROGRAM);
    CHECK(module->provenance && module->provenance->kind == XR_XIR_EVIDENCE_EVALUATION);
    XirClassMethodIndex index = {0};
    XirClassMethodTarget target = {0};
    CHECK(prepare_methods(evaluation,&index) == XR_XIR_OK);
    CHECK(xir_compile_class_method_index_target(module,&index,0,0,&target,NULL) == XR_XIR_BAD_STAGE);
    xir_compile_class_method_index_free(&index);
    xr_xir_compile_artifact_free(evaluation);
    xr_xir_compile_comptime_pending_free(pending);
    xr_xir_compile_artifact_free(unresolved);
    xr_xir_compile_source_result_free(&source);
    text_physical_zero();
}

/* The wait tells whether the time ran out. A Timeout is made on that branch
 * alone, and the other one awaits the same task like any await does. */
static void timeout_shape(const XrXirArtifact *artifact) {
    const XrXirModule *module = xr_xir_compile_artifact_module(artifact);
    XrXirEffects *effects = NULL;
    CHECK(module && xr_xir_compile_effects_analyze(artifact, &effects) == XR_XIR_OK);
    unsigned waits = 0;
    for (uint32_t f = 0; f < module->function_count; ++f) {
        const XrXirFunction *body = &module->functions[f];
        for (uint32_t b = 0; b < body->block_count; ++b) {
            uint32_t last = body->blocks[b].first + body->blocks[b].count - 1;
            const XrXirInstruction *branch = &body->instructions[last];
            if (branch->op != XR_XIR_BRANCH || !body->blocks[b].count) continue;
            const XrXirInstruction *wait = &body->instructions[branch->args[0] - body->parameter_count];
            if (wait->op != XR_XIR_TASK_TIMEOUT) continue;
            CHECK(wait->type == XR_XIR_BOOL && xr_xir_operand_type(body, wait->args[1]) == XR_XIR_I64);
            const XrXirInstruction *expired = &body->instructions[body->blocks[branch->targets[0]].first];
            CHECK(expired->op == XR_XIR_ENUM_NEW);
            const XrXirInstruction *done = &body->instructions[body->blocks[branch->targets[1]].first];
            CHECK(done->op == XR_XIR_TASK_AWAIT && done->args[0] == wait->args[0]);
            const XrXirTypeNode *task = xr_xir_type_node(module->types, xr_xir_operand_type(body, wait->args[0]));
            CHECK(task && task->kind == XR_XIR_TYPE_TASK);
            CHECK(xr_xir_effects_read(effects, f).control.suspend == XR_XIR_EFFECT_MAY);
            ++waits;
        }
    }
    CHECK(waits == 3);
    xr_xir_compile_effects_free(effects);
}

static void timeout_checked(const XrXirSourceRequest *prototype) {
    static const char text[] =
        "enum Failure { Bad }\n"
        "export fn wait_unit(task: Task<null, Failure>) throws(Failure | Timeout) {Task.timeout(task, 5)}\n"
        "export fn wait_value(task: Task<i64>) throws(Timeout) -> i64 {return Task.timeout(task, 5)}\n"
        "export fn wait_text(task: Task<string, Failure>) throws(Failure | Timeout) -> string {return Task.timeout(task, 5)}\n";
    XrXirSourceRequest request = *prototype;
    request.stdlib_path = XR_SOURCE_TEXT_STDLIB;
    XrXirSourceResult source = {0};
    CHECK(text_check(&request, NULL, text, sizeof(text) - 1, text_limits(), &source) == XR_XIR_OK);
    timeout_shape(source.checked);
    XrXirCheckedPacket packet = {0};
    XrXirArtifact *decoded = NULL, *closed = NULL;
    CHECK(xr_xir_compile_checked_write(source.checked, &packet, NULL) == XR_XIR_OK);
    CHECK(xr_xir_compile_checked_read(xr_xir_compile_artifact_context(source.checked), packet.bytes,
        packet.length, &decoded, NULL) == XR_XIR_OK);
    xr_xir_compile_checked_packet_free(&packet);
    xr_xir_compile_source_result_free(&source);
    CHECK(xr_xir_compile_specialize(decoded, &closed, NULL, NULL) == XR_XIR_OK);
    xr_xir_compile_artifact_free(decoded);
    timeout_shape(closed);
    xr_xir_compile_artifact_free(closed);
    text_physical_zero();
}

static void source_generic_requirement_authority(const XrXirArtifact *specialized) {
    const XrXirModule *module = xr_xir_compile_artifact_module(specialized);
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(specialized);
    const XrXirProvenance *evidence = module->provenance;
    const XrXirModule *source = xr_xir_compile_artifact_module(evidence->source);
    bool checked_ordinary = false, checked_witness = false;
    for (uint32_t caller = 0; caller < module->function_count; ++caller) {
        const XrXirFunction *function = &module->functions[caller];
        const XrXirFunction *original = &source->functions[evidence->origins[caller].function];
        for (uint32_t i = 0; i < function->instruction_count; ++i) {
            const XrXirInstruction *call = &function->instructions[i];
            if (call->op != XR_XIR_CALL) continue;
            uint32_t target = (uint32_t)call->immediate;
            bool authorized = true;
            CHECK(xir_chosen_call_authorized(context,module,caller,i,target,&authorized)==XR_XIR_OK);
            if (original->instructions[i].op != XR_XIR_CALL_REQUIREMENT) {
                CHECK(!authorized);
                checked_ordinary = true;
                continue;
            }
            CHECK(authorized);
            if (checked_witness) continue;
            uint32_t sibling = 0;
            while (sibling < evidence->count && (sibling == target ||
                evidence->origins[sibling].function != evidence->origins[target].function)) ++sibling;
            CHECK(sibling < evidence->count);
            XrXirOrigin *origins = xr_malloc(evidence->count * sizeof(*origins));
            CHECK(origins);
            memcpy(origins,evidence->origins,evidence->count * sizeof(*origins));
            XrXirProvenance claim = *evidence;
            claim.origins = origins;
            XrXirModule received = *module;
            received.provenance = &claim;
            origins[target] = origins[sibling];
            CHECK(xir_chosen_call_authorized(context,&received,caller,i,target,&authorized)!=XR_XIR_OK);
            CHECK(!authorized);
            origins[target] = origins[caller];
            CHECK(xir_chosen_call_authorized(context,&received,caller,i,target,&authorized)!=XR_XIR_OK);
            CHECK(!authorized);
            xr_free(origins);
            checked_witness = true;
        }
    }
    CHECK(checked_ordinary && checked_witness);
}

static void exported_requirement_proof(const XrXirSourceRequest *request) {
    static const char text[] =
        "interface Mapper<A> { map<U:Sendable&Copyable>(seed:A,value:U)->U }\n"
        "struct Adapter<X,Y> implements Mapper<X> { seed:X; label:Y; "
        "map<V:Sendable&Copyable>(seed:X,value:V)->V{return copy value} }\n"
        "fn apply<A,T:Mapper<A>,U:Sendable&Copyable>(mapper:T,seed:A,value:U)->U{return mapper.map<U>(seed,value)}\n"
        "export fn number()->i64{return apply<i64,Adapter<i64,string>,i64>(Adapter<i64,string>{seed:0,label:\"a\"},0,41)}\n"
        "export fn word()->string{return apply<i64,Adapter<i64,string>,string>(Adapter<i64,string>{seed:0,label:\"b\"},0,\"mapped\")}\n";
    XrXirSourceResult source = {0};
    XrXirArtifact *closed = NULL;
    CHECK(text_check(request,NULL,text,sizeof(text)-1,text_limits(),&source)==XR_XIR_OK);
    CHECK(xr_xir_compile_specialize(source.checked,&closed,NULL,NULL)==XR_XIR_OK);
    source_generic_requirement_authority(closed);
    xr_xir_compile_artifact_free(closed);
    xr_xir_compile_source_result_free(&source);
    text_physical_zero();
}

#include "xir_layout_input_cases.h"

int main(int argc,char **argv) {
    CHECK(argc==1 || (argc==2 && !strcmp(argv[1],"--facts")));
    XrXirSourceResult absent = {0}; XrXirSourceDiagnostic diagnostic = {0};
    CHECK(xr_xir_compile_source_check_text(NULL, NULL, &absent, &diagnostic, NULL) == XR_XIR_BAD_STRUCTURE);
    CHECK(diagnostic.status == XR_XIR_BAD_STRUCTURE && !absent.checked && !absent.snapshot); text_physical_zero();
    char directory[XR_TEST_PATH_MAX] = "xir-entry-text-XXXXXX", absolute[XR_TEST_PATH_MAX], path[XR_TEST_PATH_MAX];
    CHECK(xr_test_mkdtemp(directory) && xr_test_realpath_buf(directory, absolute, sizeof(absolute)));
    CHECK(snprintf(path, sizeof(path), "%s/root.xr", absolute) > 0);
    FILE *file = fopen(path, "wb"); CHECK(file);
    CHECK(fputs("invalid disk source\n", file) >= 0 && fclose(file) == 0);
    XrModuleIdentityAuthority authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, absolute};
    XrXirSourceRequest request = {NULL, path, &authority, NULL, NULL, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    char *buffer = malloc(sizeof(entry_text)-1); CHECK(buffer);
    memcpy(buffer, entry_text, sizeof(entry_text)-1);
    XrXirSourceResult result = {0};
    char producer_path[XR_TEST_PATH_MAX], producer_root[XR_TEST_PATH_MAX], logical[] = "root.xr";
    strcpy(producer_path, path); strcpy(producer_root, absolute);
    XrModuleIdentityAuthority producer_authority = {XR_MODULE_IDENTITY_SCRIPT, NULL, producer_root};
    XrXirSourceRequest producer = request; producer.entry_path = producer_path; producer.authority = &producer_authority;
    CHECK(text_check(&producer, logical, buffer, sizeof(entry_text)-1, text_limits(), &result) == XR_XIR_OK);
    memset(buffer, '?', sizeof(entry_text)-1); free(buffer);
    memset(producer_path, '?', sizeof(producer_path)); memset(producer_root, '?', sizeof(producer_root));
    memset(logical, '?', sizeof(logical)); producer_authority = (XrModuleIdentityAuthority){0};
    CHECK(xr_test_unlink(path) == 0);
    text_facts(&result, path);
    CHECK(xr_xir_compile_artifact_verify(result.checked, NULL) == XR_XIR_OK);
    XrXirArtifact *checked = result.checked; XrXirSourceSnapshot *snapshot = result.snapshot;
    CHECK(text_check(&request, "root.xr", entry_text, sizeof(entry_text)-1, text_limits(), &result) == XR_XIR_BAD_STRUCTURE);
    CHECK(result.checked == checked && result.snapshot == snapshot);
    xr_xir_compile_artifact_free(result.checked); result.checked = NULL;
    text_facts(&result, path);
    xr_xir_compile_source_result_free(&result); text_physical_zero();
    /* The physical entry no longer exists: supplied bytes still have the same identity. */
    if (argc==1) {
        /* The inner body seals between the outer body's first and last queries. */
        static const char nested[] =
            "fn seed()->i64{return 3}\nfn flip(b:bool)->bool{return !b}\n"
            "fn apply()->i64{\n const before=seed\n const nested=fn(n:i64)->i64{\n"
            "  var inside=flip\n  if(inside(false)){return n+2}\n  return 0\n }\n"
            " const after=seed\n return nested(before())+after()\n}\nprint(apply())\n";
        text_allocations(&request,nested,sizeof(nested)-1,callable_query_facts);
        /* The dead step crosses a projection block boundary. Its six uses
         * must retire before the live call reuses the saved block tail. */
        static const char repeated[] =
            "fn add(a:i64,b:i64,c:i64,d:i64,e:i64,f:i64)->i64{return a+b+c+d+e+f}\n"
            "fn repeated(n:i64)->i64{\n for(var i=0;i<n;add(n,n,n,n,n,n)){break}\n"
            " return add(n,n,n,n,n,n)\n}\nprint(repeated(7))\n";
        text_allocations(&request,repeated,sizeof(repeated)-1,repeated_argument_facts);
        text_allocations(&request,scoped_names,sizeof(scoped_names)-1,scoped_name_facts);
        static const char fixed[] =
            "fn change(a:[i64;17])->[i64;17]{var b=copy a;b[16]=-42;return b}\n"
            "fn folded()->i64{const a:[i64;17]=[1;17];const b=change(a);return a[16]+b[16]+len(b)}\n"
            "print(comptime folded())\n"
            "const saved=comptime change([1;17])\nprint(saved[16])\n";
        static const char field[] =
            "struct Row { items:[u8;2] }\n"
            "fn edit(i:i64){var row=Row{items:[1,2]};row.items[i]=7}\n";
        static const char capacities[] =
            "fn make()->Array<u8>{\n"
            "var first=Array<u8>.withCapacity(2)\n"
            "return Array.withCapacity(3)\n}\n";
        static const char mixed[] =
            "fn scalar(x:i64)->i64{var n=x;if(x>0){n=n+1};return n}\n"
            "fn keep(cb:fn(i64)->i64){var saved=cb;saved=cb}\n";
        static const char ordered[] =
            "fn order()->Array<rune>{var values=['z','a'];return values.sort()}\n";
        static const char joined[] =
            "enum Tone { Low, Mid, High }\n"
            "fn render(values:Array<Tone>)->string{return values.join(\"|\")}\n";
        static const char iterated[] =
            "fn walk(text:string){\nfor(i,point in text){if(i==1){continue};if(point=='x'){break}}\n}\n";
        static const char handles[] =
            "class Item { tag:i64 init(v:i64){this.tag=v} }\n"
            "fn keep(item:Item,loan:Slice<i64>)->i64{const items=[item,item];return loan[0]+items[0].tag}\n";
        static const char captured[] =
            "fn make()->fn()->i64{var table={\"key\":4}\nvar data=[1,2]\nconst part:Slice<i64> = data[:]\n"
            "const read=fn()->i64{return len(table)}\nprint(part[0]);return read}\n"
            "const saved=make()\nprint(saved())\n";
        text_allocations(&request,entry_text,sizeof(entry_text)-1,text_facts);
        text_allocations(&request,ordered,sizeof(ordered)-1,rune_sort_facts);
        text_allocations(&request,joined,sizeof(joined)-1,enum_join_facts);
        text_allocations(&request,iterated,sizeof(iterated)-1,string_iteration_facts);
        text_allocations(&request,mixed,sizeof(mixed)-1,scalar_and_callable_facts);
        static const char match_scopes[] =
            "enum Choice{A{v:string,n:i64},B{v:string,n:i64}}\n"
            "fn pick(x:Choice,cb:fn(i64)->i64)->i64{return match(x){"
            "Choice.A{n,v}=>cb(n),Choice.B{v,n}=>cb(n+1)}}\n";
        text_allocations(&request,match_scopes,sizeof(match_scopes)-1,match_payload_facts);
        text_match_complex_arms(&request);
        text_step_rewind(&request);
        text_expression_nesting(&request);
        text_binary_rewind(&request);
        text_allocations(&request,fixed,sizeof(fixed)-1,fixed_facts);
        text_allocations(&request,field,sizeof(field)-1,fixed_field_facts);
        text_allocations(&request,capacities,sizeof(capacities)-1,array_capacity_context_facts);
        fixed_field_receivers(&request);
        text_allocations(&request,handles,sizeof(handles)-1,class_array_view_facts);
        text_allocations(&request,captured,sizeof(captured)-1,map_capture_facts);
        fixed_receiving(&request);
    }
    text_rejections(&request);text_null_descriptor(&request);
    XrModuleIdentityAuthority memory = {XR_MODULE_IDENTITY_MEMORY, "entry-query", NULL};
    XrXirSourceRequest memory_request = {NULL, NULL, &memory, NULL, NULL, NULL, XR_XIR_PROGRAM, NULL, XR_XIR_HOST_TARGET};
    CHECK(text_check(&memory_request, NULL, entry_text, sizeof(entry_text)-1, text_limits(), &result) == XR_XIR_OK);
    text_facts(&result, NULL); xr_xir_compile_source_result_free(&result); text_physical_zero();
    CHECK(text_check(&request, "root.xr", "", 0, text_limits(), &result) == XR_XIR_OK);
    CHECK(result.checked && result.snapshot); xr_xir_compile_source_result_free(&result); text_physical_zero();
    memory_request.entry_path = path;
    CHECK(text_check(&memory_request, NULL, entry_text, sizeof(entry_text)-1, text_limits(), &result) == XR_XIR_BAD_STRUCTURE);
    CHECK(!result.checked && !result.snapshot); text_physical_zero();
    memory_request.entry_path = NULL;
    CHECK(text_check(&memory_request, "root.xr", entry_text, sizeof(entry_text)-1, text_limits(), &result) == XR_XIR_BAD_STRUCTURE);
    CHECK(!result.checked && !result.snapshot); text_physical_zero();
    if (argc == 1) {
        static const char captured_slots[] =
            "fn make()->string{return \"abc\"}\n"
            "const text=make()\nconst folded=4\nconst saved=text\nvar count=1\nconst items=[2]\nconst alias=items\n"
            "const choice:string|i64=text\nvar ready=true\n"
            "fn read(s:string=text)->i64{\n"
            "    if(ready && choice is string){return count+folded+len(s)+len(saved)+len(items)+len(alias)}\n"
            "    return 0\n}\nprint(read())\n";
        text_allocations(&request, captured_slots, sizeof(captured_slots) - 1, script_slot_order);
        generation_binding_lifetime(false);
        generation_binding_lifetime(true);
        generation_native_receiver();
        default_constant_slots(&request);
        text_capture_refusal(&memory_request);
        private_literal_types(&memory_request);
        library_admission_cases(&request);
        core_expression_snapshot(&memory_request);
        reference_growth_snapshot(&memory_request);
        dependency_snapshot_cases(&memory_request);
        debug_snapshot_cases(&memory_request);
        constructor_cancellation(&memory_request);
        text_cancellation(&memory_request,scoped_names,sizeof(scoped_names)-1,"Scoped names");
        static const char callable[]="fn keep(cb:fn()->i64){}\n";
        text_cancellation(&memory_request,callable,sizeof(callable)-1,"Callable query");
        text_view_leaf_flags();
        text_view_scan(&memory_request);
        text_pointer_graph_budget(&memory_request);
        text_view_boundary(&memory_request,
            "fn sample()->i64 {var data:Array<i64>=[1,2,3]\n"
            "var outer:Slice<i64>=data[:]; var part:Slice<i64>=outer[1:3]; return part[0]}\n"
            "print(sample())\n");
        text_view_boundary(&memory_request,
            "fn pick(values:Slice<i64>)->i64 {return values[0]}\n"
            "fn sample()->i64 {var data:Array<i64>=[1,2,3]\n"
            "var outer:Slice<i64>=data[:]; var part:Slice<i64>=outer[1:3]; return pick(part)}\n"
            "print(sample())\n");
        text_view_boundary(&memory_request,
            "fn sample()->i64 {var data:Array<i64>=[1,2,3];var other=1\n"
            "const bump=fn()->i64 {other=other+1;return other}\n"
            "const part:Slice<i64>=data[1:3];const n=part[0];return n+bump()}\n"
            "print(sample())\n");
        text_static_string_conversions(memory_request);
        inherited_member_references(&memory_request);
        class_leaf_stages(memory_request);
        computed_class_fields(memory_request);
        for(uint32_t child=0;child<3;++child) class_method_index_program(&memory_request,child);
        class_method_index_evaluation(&memory_request);
        method_root_replay(&memory_request);
        timeout_checked(&memory_request);
        exported_requirement_proof(&memory_request);
        text_layout_reads(&memory_request);
    }
    CHECK(xr_test_rmdir(directory) == 0);
    puts("Entry bytes: fixed bindings/ranges, disk shadow, absent entry, producer death and failures passed");
    return 0;
}
