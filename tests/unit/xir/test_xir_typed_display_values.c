/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_xir_typed_display_values.c - Finite text conversion and real failures
 *
 * KEY CONCEPT:
 *   The provider fault is injected into actual Value allocations. Type metadata
 *   and values are separate owners of compile resources with observable refunds.
 */
#include "base/xmalloc.h"
#include "xir/xxir_format.h"
#include "xir/xxir_array.h"
#include "xir/xxir_type_arena.h"
#include "xir/xxir_display.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"display values %d: %s\n",__LINE__,#c);exit(1);}}while(0)
static uint64_t observed_now=1;
static uint64_t display_clock(void) {return observed_now;}
#define xr_time_monotonic_ns display_clock
#include "base/xcompile_request.c"
#undef xr_time_monotonic_ns
#include "xir_value_compile_blocks.h"
#include "xir/xxir_value.c"
static uint64_t held(XrCompileResources *resources) {
    XrCompileResourceStats out={0};CHECK(xr_compile_resources_stats(resources,&out)==XR_COMPILE_RESOURCE_OK);return out.held_bytes;
}
static unsigned polls,mode;
static bool interrupted(const void *context) {
    (void)context;++polls;if(polls==3 && mode==2)observed_now=200;
    if(polls==3 && mode==3)observed_now=0;
    return polls>=3 && mode==1;
}
static void type_controls(XrXirCompileContext *context) {
    XrXirTypeNode nodes[130]={0};
    for(unsigned i=0;i<130;++i){nodes[i].kind=XR_XIR_TYPE_ARRAY;nodes[i].element=i==129?XR_XIR_I64:(XrXirType)(257+i);}
    XrXirTypes types={nodes,130,NULL,NULL};uint64_t frame=held(context->resources);
    /* The other 129 constructed types are unrelated to this scalar array. */
    XrXirType flat=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+129);
    XrCompileResourceStats before={0},after={0};
    CHECK(xr_compile_resources_stats(context->resources,&before)==XR_COMPILE_RESOURCE_OK);
    for(unsigned i=0;i<128;++i) CHECK(xir_display_type(context,&types,flat,NULL)==XR_XIR_OK);
    CHECK(xr_compile_resources_stats(context->resources,&after)==XR_COMPILE_RESOURCE_OK);
    printf("Scalar array display checks=128 pool=130 allocations=%llu bytes=%llu\n",
        (unsigned long long)(after.allocation_count-before.allocation_count),
        (unsigned long long)(after.allocated_bytes-before.allocated_bytes));
    CHECK(after.allocation_count==before.allocation_count && after.allocated_bytes==before.allocated_bytes &&
        after.held_bytes==frame);
    nodes[129].kind=XR_XIR_TYPE_NULLABLE;
    nodes[129].element=XR_XIR_STRING;
    CHECK(xir_display_type(context,&types,flat,NULL)==XR_XIR_OK);
    CHECK(xr_compile_resources_stats(context->resources,&after)==XR_COMPILE_RESOURCE_OK);
    CHECK(after.allocation_count==before.allocation_count && after.held_bytes==frame);
    nodes[129].parameter_span=1;
    CHECK(xir_display_type(context,&types,flat,NULL)==XR_XIR_BAD_TYPE);
    nodes[129].parameter_span=0;
    nodes[129].kind=XR_XIR_TYPE_ARRAY;
    nodes[129].element=XR_XIR_JSON_VALUE;
    CHECK(xir_display_type(context,&types,flat,NULL)==XR_XIR_BAD_TYPE);
    CHECK(xir_display_type(context,&types,XR_XIR_JSON_VALUE,NULL)==XR_XIR_OK);
    CHECK(xir_display_type(context,&types,XR_XIR_UNIT,NULL)==XR_XIR_BAD_TYPE);
    nodes[129].element=XR_XIR_I64;
    const XrXirStatus expected[]={XR_XIR_CANCELLED,XR_XIR_DEADLINE,XR_XIR_CLOCK_FAILURE};
    for(mode=1;mode<=3;++mode) {
        polls=0;observed_now=1;XrCompileRequestControl control={0};
        XrCompileRequestOptions options={interrupted,NULL,mode==1?XR_COMPILE_DEADLINE_NONE:XR_COMPILE_DEADLINE_AFTER,mode==1?0:100};
        CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
        CHECK(xir_display_type(context,&types,(XrXirType)256,&control)==expected[mode-1]);
        CHECK(held(context->resources)==frame && polls>=3);
        CHECK(xir_display_type(context,&types,flat,&control)==expected[mode-1]);
        CHECK(xir_display_type(context,&types,(XrXirType)256,&control)==expected[mode-1]);
        observed_now=1;XrCompileRequestControl fresh={0};CHECK(xr_compile_request_control_init(&(XrCompileRequestOptions){0},&fresh)==XR_COMPILE_RESOURCE_OK);
        CHECK(xir_display_type(context,&types,(XrXirType)256,&fresh)==XR_XIR_OK && held(context->resources)==frame);
    }
    nodes[129].element=XR_XIR_BUFFER_STORAGE;
    CHECK(xir_display_type(context,&types,(XrXirType)256,NULL)==XR_XIR_BAD_TYPE && held(context->resources)==frame);
    nodes[129].element=XR_XIR_I64;uint64_t limit=context->limits.frame_bytes;context->limits.frame_bytes=1;
    CHECK(xir_display_type(context,&types,flat,NULL)==XR_XIR_BUDGET && held(context->resources)==frame);
    CHECK(xir_display_type(context,&types,(XrXirType)256,NULL)==XR_XIR_BUDGET && held(context->resources)==frame);context->limits.frame_bytes=limit;
}
static void exact_text(const XrXirValue *value,const char *expected,size_t size) {
    const char *bytes=NULL;size_t length=0;CHECK(xr_xir_string_view(value,&bytes,&length));CHECK(length==size&&!memcmp(bytes,expected,size));
}
static XrXirValueAdmission admission(XrXirDomain *domain,XrXirTypeArena *arena) {
    return (XrXirValueAdmission){arena,domain,NULL,NULL,1048576};
}
static void text_failures(XrXirDomain *domain,XrXirTypeArena *arena,const XrXirValue *array) {
    XrXirValueAdmission receive=admission(domain,arena);XrXirValue output={0};
    uint64_t baseline=domain->live_bytes;size_t before=value_compile_calls;
    CHECK(xr_xir_value_display_text(array,&receive,&output)==XR_XIR_VALUE_OK);size_t sites=value_compile_calls-before;
    CHECK(sites>=3);exact_text(&output,"[1, 2]",6);xr_xir_value_drop(&output);
    /* Exercise temporary-buffer failure and a later String-publication failure. */
    const size_t offsets[]={0,sites-1};
    for(unsigned i=0;i<2;++i){receive=admission(domain,arena);value_compile_fail_at=value_compile_calls+offsets[i];
        CHECK(xr_xir_value_display_text(array,&receive,&output)==XR_XIR_VALUE_OOM && !output.type && !output.payload);value_compile_fail_at=SIZE_MAX;
        CHECK(domain->live_bytes==baseline);receive=admission(domain,arena);
        CHECK(xr_xir_value_display_text(array,&receive,&output)==XR_XIR_VALUE_OK);exact_text(&output,"[1, 2]",6);xr_xir_value_drop(&output);}
    XrXirValue sentinel={XR_XIR_I64,0,42};receive=admission(domain,arena);
    CHECK(xr_xir_value_display_text(array,&receive,&sentinel)==XR_XIR_VALUE_BAD_ARGUMENT && sentinel.type==XR_XIR_I64 && sentinel.payload==42);
    XrXirValue forged=*array;forged.type=257;receive=admission(domain,arena);
    CHECK(xr_xir_value_display_text(&forged,&receive,&output)==XR_XIR_VALUE_BAD_ARGUMENT && !output.type && !output.payload);
    CHECK(domain->live_bytes==baseline);
}
static void finite_values(XrXirDomain *domain,XrXirTypeArena *arena) {
    XrXirValueAdmission receive=admission(domain,arena);XrXirValue fill={XR_XIR_I64,0,1},large={0},output={0};
    CHECK(xr_xir_array_repeat((XrXirType)256,34,&fill,&receive,&large)==XR_XIR_VALUE_OK);
    receive=admission(domain,arena);CHECK(xr_xir_value_display_text(&large,&receive,&output)==XR_XIR_VALUE_OK);
    const char *bytes=NULL;size_t length=0;CHECK(xr_xir_string_view(&output,&bytes,&length));
    CHECK(length==109 && !memcmp(bytes+length-14,", ...(2 more)]",14));xr_xir_value_drop(&output);xr_xir_value_drop(&large);
    const char raw[]="A\0\xe4\xb8\xad\"";XrXirValue text={0},array={0};CHECK(xr_xir_string_new(domain,raw,sizeof(raw)-1,&text)==XR_XIR_VALUE_OK);
    receive=admission(domain,arena);CHECK(xr_xir_array_new((XrXirType)257,&text,1,&receive,&array)==XR_XIR_VALUE_OK);xr_xir_value_drop(&text);
    receive=admission(domain,arena);CHECK(xr_xir_value_display_text(&array,&receive,&output)==XR_XIR_VALUE_OK);
    const char expected[]="[\"A\0\xe4\xb8\xad\"\"]";exact_text(&output,expected,sizeof(expected)-1);xr_xir_value_drop(&output);xr_xir_value_drop(&array);
    XrXirValue deep={XR_XIR_I64,0,7};
    for(unsigned i=0;i<5;++i){XrXirValue next={0};receive=admission(domain,arena);
        CHECK(xr_xir_array_new((XrXirType)(i?257+i:256),&deep,1,&receive,&next)==XR_XIR_VALUE_OK);xr_xir_value_drop(&deep);deep=next;}
    receive=admission(domain,arena);CHECK(xr_xir_value_display_text(&deep,&receive,&output)==XR_XIR_VALUE_OK);
    exact_text(&output,"[[[[...]]]]",11);xr_xir_value_drop(&output);xr_xir_value_drop(&deep);
}
/* Each optional level is transparent: the text is that of the innermost value. */
static void nested_nullable(XrXirCompileContext *context) {
    uint64_t frame=held(context->resources);
    const XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)256},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)258},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)259},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)260}};
    const XrXirTypes types={nodes,6,NULL,NULL};XrXirTypeArena *arena=NULL;XrXirDomain *domain=NULL;
    CHECK(xr_xir_compile_type_arena_new(context,&types,&arena)==XR_XIR_VALUE_OK);
    CHECK(xr_xir_compile_domain_new(context->resources,1048576,&domain)==XR_XIR_VALUE_OK);
    uint64_t bytes=domain->live_bytes;
    const XrXirValue values[]={{XR_XIR_I64,0,7},{XR_XIR_I64,0,8}};XrXirValue array={0},some={0},output={0};
    XrXirValueAdmission receive=admission(domain,arena);
    CHECK(xr_xir_array_new((XrXirType)256,values,2,&receive,&array)==XR_XIR_VALUE_OK);
    CHECK(xr_xir_nullable_new((XrXirType)257,&array,&receive,&some)==XR_XIR_VALUE_OK);
    xr_xir_value_drop(&array);
    CHECK(xr_xir_value_display_text(&some,&receive,&output)==XR_XIR_VALUE_OK);exact_text(&output,"[7, 8]",6);
    xr_xir_value_drop(&output);xr_xir_value_drop(&some);
    CHECK(xr_xir_nullable_new((XrXirType)258,&values[0],&receive,&some)==XR_XIR_VALUE_OK);
    for(unsigned i=0;i<3;++i){XrXirValue next={0};receive=admission(domain,arena);
        CHECK(xr_xir_nullable_new((XrXirType)(259+i),&some,&receive,&next)==XR_XIR_VALUE_OK);
        xr_xir_value_drop(&some);some=next;}
    CHECK(xr_xir_value_display_text(&some,&receive,&output)==XR_XIR_VALUE_OK);exact_text(&output,"7",1);
    xr_xir_value_drop(&output);xr_xir_value_drop(&some);CHECK(domain->live_bytes==bytes);
    xr_xir_domain_drop(domain);xr_xir_compile_type_arena_drop(arena);CHECK(held(context->resources)==frame);
}
int main(void) {
    XrXirCompileContext context={0};context.limits=xr_xir_compile_default_limits();
    CHECK(xr_compile_resources_new(&(XrCompileResourceLimits){XR_COMPILE_MEMORY_ORDINARY,0,true},&context.resources)==XR_COMPILE_RESOURCE_OK);
    uint64_t frame=held(context.resources);type_controls(&context);nested_nullable(&context);
    XrXirTypeNode nodes[6]={0};nodes[0]=(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_I64};nodes[1]=(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_STRING};
    for(unsigned i=2;i<6;++i)nodes[i]=(XrXirTypeNode){.kind=XR_XIR_TYPE_ARRAY,.element=(XrXirType)(i==2?256:255+i)};
    XrXirTypes types={nodes,6,NULL,NULL};XrXirTypeArena *arena=NULL;CHECK(xr_xir_compile_type_arena_new(&context,&types,&arena)==XR_XIR_VALUE_OK);
    XrXirDomain *domain=NULL;CHECK(xr_xir_compile_domain_new(context.resources,1048576,&domain)==XR_XIR_VALUE_OK);uint64_t bytes=domain->live_bytes;
    XrXirValueAdmission receive=admission(domain,arena);XrXirValue values[]={{XR_XIR_I64,0,1},{XR_XIR_I64,0,2}},array={0};
    CHECK(xr_xir_array_new((XrXirType)256,values,2,&receive,&array)==XR_XIR_VALUE_OK);text_failures(domain,arena,&array);xr_xir_value_drop(&array);
    finite_values(domain,arena);CHECK(domain->live_bytes==bytes);xr_xir_domain_drop(domain);xr_xir_compile_type_arena_drop(arena);
    CHECK(held(context.resources)==frame);xr_compile_resources_release(context.resources);
    puts("Typed display finite limits, forged type, actual OOM and request recovery PASS");return 0;
}
