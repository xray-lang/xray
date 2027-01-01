/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_conversion.c - Complete conversions survive syntax retirement and lowering
 */
#include "xir/xxir_typed_conversion.h"
#include "xir/xxir_typed_conditional.h"
#include "types/xty_pool.h"
#include "xir/xxir_construction.h"
#include "xir/xxir_generic.h"
#include "xir/xxir_implementation.h"
#include "types/xty_nominal.h"
#include "frontend/parser/xparse.h"
#include "toolchain/xcompiler_session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
static XrXirCompileContext context_new(void) {
    const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    XrXirCompileContext context={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&context.resources)==XR_COMPILE_RESOURCE_OK);return context;
}
static uint64_t held(XrCompileResources *resources) {
    XrCompileResourceStats stats={0};CHECK(xr_compile_resources_stats(resources,&stats)==XR_COMPILE_RESOURCE_OK);return stats.held_bytes;
}
static XrXirTypedConversion checked(const XrXirTypedConversionContext *context,XrXirType actual,XrXirType expected,
    bool inferred,XrXirTypedArgument argument,XrXirStatus wanted) {
    XrXirTypedConversionInput input={.actual=actual,.expected=expected,.has_expected=true,.inferred=inferred,.argument=argument};
    XrXirTypedConversion output={0};memset(&output,0xa5,sizeof(output));XrXirTypedConversion untouched=output;const char *reason=NULL;
    CHECK(xr_xir_typed_conversion_check(context,&input,&output,&reason)==wanted);
    if(wanted!=XR_XIR_OK)CHECK(reason && !memcmp(&output,&untouched,sizeof(output)));else CHECK(!reason);
    return output;
}
static void relations(void) {
    XrXirCompileContext owner=context_new();uint64_t before=held(owner.resources);
    const XrXirCallableParameter parameter={XR_XIR_I64,0,0},field={(XrXirType)257,0,0};
    XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.parameters=&parameter,.parameter_count=1,.result=XR_XIR_I64,
            .flags=XR_XIR_CALLABLE_NO_SUSPEND},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.parameters=&parameter,.parameter_count=1,.result=XR_XIR_I64,
            .flags=XR_XIR_CALLABLE_SUSPENDS},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)257},
        {.kind=XR_XIR_TYPE_TUPLE,.parameters=&field,.parameter_count=1}};
    XrXirTypes types={.nodes=nodes,.count=5};XrXirTypedConversionContext context={.compile=&owner,.types=&types};
    XrXirTypedConversion node=checked(&context,XR_XIR_I8,XR_XIR_I64,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NUMBER && node.source==XR_XIR_I8 && node.target==XR_XIR_I64);
    CHECK(xr_xir_typed_conversion_instruction(&node,7).op==XR_XIR_CONVERT_NUMBER);
    node=checked(&context,XR_XIR_F32,XR_XIR_F64,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NUMBER);
    (void)checked(&context,XR_XIR_I64,XR_XIR_I8,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    (void)checked(&context,XR_XIR_I8,XR_XIR_U16,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    (void)checked(&context,XR_XIR_I64,XR_XIR_F64,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    node=checked(&context,XR_XIR_I64,(XrXirType)256,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NULLABLE && node.source==XR_XIR_I64);
    node=checked(&context,(XrXirType)257,(XrXirType)259,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NULLABLE && node.source==(XrXirType)257 && !node.argument);
    node=checked(&context,(XrXirType)257,(XrXirType)257,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_CALLABLE && !node.argument);
    node=checked(&context,(XrXirType)257,(XrXirType)257,true,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_IDENTITY && node.target==(XrXirType)257);
    node=checked(&context,(XrXirType)260,(XrXirType)260,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_IDENTITY && node.target==(XrXirType)260);
    node=checked(&context,(XrXirType)257,(XrXirType)258,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_CALLABLE && node.target==(XrXirType)258);
    CHECK(xr_xir_typed_conversion_instruction(&node,7).immediate==XR_XIR_WEAKEN_WRITTEN);
    /* The argument of a call through a function value takes the declared type and is still that function. */
    for (uint32_t own=257;own<=258;++own) {
        node=checked(&context,(XrXirType)own,(XrXirType)258,false,XR_XIR_TYPED_ARGUMENT_CONVERTED,XR_XIR_OK);
        CHECK(node.kind==XR_XIR_TYPED_CONVERSION_CALLABLE && node.target==(XrXirType)258);
        const XrXirInstruction made=xr_xir_typed_conversion_instruction(&node,7);
        CHECK(made.op==XR_XIR_FUNCTION_WEAKEN && made.immediate==XR_XIR_WEAKEN_ARGUMENT && made.args[0]==7);
    }
    node=checked(&context,XR_XIR_I8,XR_XIR_I64,false,XR_XIR_TYPED_ARGUMENT_CONVERTED,XR_XIR_OK);
    CHECK(!node.argument && !xr_xir_typed_conversion_instruction(&node,7).immediate);
    (void)checked(&context,(XrXirType)258,(XrXirType)257,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    node=checked(&context,(XrXirType)257,(XrXirType)258,false,XR_XIR_TYPED_ARGUMENT_BOUND,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_COPY && node.source==node.target && node.target==(XrXirType)257 &&
        node.argument && node.declared_bound==(XrXirType)258);
    CHECK(held(owner.resources)==before);xr_compile_resources_release(owner.resources);
}
typedef struct Cancel {unsigned polls,trigger;} Cancel;
static bool cancel(const void *context) {Cancel *state=(Cancel *)context;++state->polls;return state->trigger && state->polls>=state->trigger;}
static void controls(void) {
    XrXirCompileContext owner=context_new();XrXirTypes types={0};
    XrXirTypedConversionInput input={.actual=XR_XIR_I8,.expected=XR_XIR_I64,.has_expected=true};
    XrXirTypedConversion node={0};memset(&node,0xa5,sizeof(node));XrXirTypedConversion untouched=node;const char *reason=NULL;
    Cancel state={0,2};XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&state};XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    XrXirTypedConversionContext context={.compile=&owner,.types=&types,.control=&control};
    CHECK(xr_xir_typed_conversion_check(&context,&input,&node,&reason)==XR_XIR_CANCELLED && state.polls==2 && !memcmp(&node,&untouched,sizeof(node)));
    state=(Cancel){0};
    CHECK(xr_xir_typed_conversion_check(&context,&input,&node,&reason)==XR_XIR_CANCELLED && !state.polls && !memcmp(&node,&untouched,sizeof(node)));
    control=(XrCompileRequestControl){0};CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_conversion_check(&context,&input,&node,&reason)==XR_XIR_OK && node.target==XR_XIR_I64);
    node=untouched;control=(XrCompileRequestControl){0};options=(XrCompileRequestOptions){.deadline_mode=XR_COMPILE_DEADLINE_AFTER};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_conversion_check(&context,&input,&node,&reason)==XR_XIR_DEADLINE && !memcmp(&node,&untouched,sizeof(node)));
    context.control=NULL;CHECK(xr_xir_typed_conversion_check(&context,&input,&node,&reason)==XR_XIR_OK);
    xr_compile_resources_release(owner.resources);
}
static void nullable_ancestor(void) {
    XrXirCompileContext owner=context_new();
    const XrXirType base=XR_XIR_CONSTRUCTED_TYPE_BASE,mid=(XrXirType)(base+1),leaf=(XrXirType)(base+2);
    const XrXirType peer=(XrXirType)(base+3),optional=(XrXirType)(base+4);
    const XrXirType nested=(XrXirType)(base+5),child_optional=(XrXirType)(base+6);
    const XrXirNominalDeclaration declarations[]={
        {.kind=XR_XIR_NOMINAL_CLASS},{.kind=XR_XIR_NOMINAL_CLASS,.parent=1},
        {.kind=XR_XIR_NOMINAL_CLASS,.parent=2},{.kind=XR_XIR_NOMINAL_CLASS}};
    const XrXirNominalTable nominals={.declarations=declarations,.count=4};
    const XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=0}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=1}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=2}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=3}},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=base},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=optional},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=leaf}};
    XrXirTypes types={.nodes=nodes,.count=7,.nominals=&nominals};
    XrXirTypedConversionContext context={.compile=&owner,.types=&types};
    XrXirTypedConversion node=checked(&context,leaf,optional,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NULLABLE && node.source==leaf && node.target==optional &&
        node.declared_bound==base && !node.argument);
    node=checked(&context,mid,optional,true,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NULLABLE && node.declared_bound==base);
    node=checked(&context,base,optional,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_OK);
    CHECK(node.kind==XR_XIR_TYPED_CONVERSION_NULLABLE && node.source==node.declared_bound);
    (void)checked(&context,peer,optional,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    (void)checked(&context,base,child_optional,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    (void)checked(&context,leaf,nested,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    (void)checked(&context,child_optional,optional,false,XR_XIR_TYPED_ARGUMENT_NONE,XR_XIR_BAD_TYPE);
    xr_compile_resources_release(owner.resources);
}
static void closed_interface(void) {
    XrXirCompileContext owner=context_new();
    const XrXirType a=XR_XIR_CONSTRUCTED_TYPE_BASE,b=(XrXirType)(a+1),view_type=(XrXirType)(a+2);
    const XrXirType members[]={b,a};
    const XrXirNominalField fields[]={{.type=b},{.type=a}};
    const XrXirNominalVariant variants[]={{.field_count=1},{.field_begin=1,.field_count=1}};
    const XrXirNominalDeclaration declarations[]={
        {.kind=XR_XIR_NOMINAL_CLASS},{.kind=XR_XIR_NOMINAL_CLASS},
        {.kind=XR_XIR_NOMINAL_ENUM,.fields=fields,.field_count=2,.variants=variants,.variant_count=2}};
    const XrXirNominalTable nominals={.declarations=declarations,.count=3};
    const XrXirTypeNode nodes[]={
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=0}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=1}},
        {.kind=XR_XIR_TYPE_NOMINAL,.nominal={.declaration=2,.fields=members,.field_count=2}}};
    XrXirInterfaceDeclaration requirement={0};
    const XrXirInterfaceTable interfaces={.declarations=&requirement,.count=1};
    XrXirTypes types={.nodes=nodes,.count=3,.nominals=&nominals,.interfaces=&interfaces};
    const XrXirImplementation implementations[]={{.nominal_declaration=1},{.nominal_declaration=0}};
    const XrXirImplementationTable table={.records=implementations,.count=2};
    const XrXirDeclarations symbols={.implementations=&table};
    const XrXirModule module={.types=&types,.declarations=&symbols};
    const XrXirProofContext proof={.module=&module};
    XrXirTypedConversionContext context={.compile=&owner,.types=&types,.proof=&proof};
    XrXirTypedConversionInput input={.actual=a,.expected=view_type,.has_expected=true};
    XrXirTypedConversion output={0};
    CHECK(xr_xir_typed_conversion_check(&context,&input,&output,NULL)==XR_XIR_BAD_TYPE);
    uint32_t ordinals[]={0,1};
    XrXirTypedInterfaceView view={.type=view_type,.implementations=ordinals,.count=2};
    input.interface_view=&view;
    CHECK(xr_xir_typed_conversion_check(&context,&input,&output,NULL)==XR_XIR_OK);
    CHECK(output.kind==XR_XIR_TYPED_CONVERSION_INTERFACE && output.interface_variant==1 && output.source==a);
    XrXirTypedConversion saved=output;
    XrXirTypedConditionalInput arms={.yes=b,.no=a,.expected=view_type,.has_expected=true};
    XrXirTypedConditional joined={0};
    CHECK(xr_xir_typed_conditional_check(&context,&arms,&joined,NULL)==XR_XIR_BAD_TYPE);
    arms.interface_view=&view;
    CHECK(xr_xir_typed_conditional_check(&context,&arms,&joined,NULL)==XR_XIR_OK);
    CHECK(joined.result==view_type && joined.yes.kind==XR_XIR_TYPED_CONVERSION_INTERFACE &&
        joined.no.kind==XR_XIR_TYPED_CONVERSION_INTERFACE && joined.yes.interface_variant==0 && joined.no.interface_variant==1);
    unsigned char retained[sizeof(joined)];memcpy(retained,&joined,sizeof(joined));
    ordinals[1]=0;
    CHECK(xr_xir_typed_conditional_check(&context,&arms,&joined,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(!memcmp(retained,&joined,sizeof(joined)));
    CHECK(xr_xir_typed_conversion_check(&context,&input,&output,NULL)==XR_XIR_BAD_STRUCTURE);
    ordinals[1]=1;
    requirement.exported=1;
    CHECK(xr_xir_typed_conversion_check(&context,&input,&output,NULL)==XR_XIR_BAD_STRUCTURE);
    requirement.exported=0;
    Cancel cancellation={0,3};
    XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&cancellation};
    XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    context.control=&control;
    CHECK(xr_xir_typed_conversion_check(&context,&input,&output,NULL)==XR_XIR_CANCELLED);
    CHECK(!memcmp(&output,&saved,sizeof(saved)));
    xr_compile_resources_release(owner.resources);
}
static XrXirTypedConversion retired_conversion(void) {
    XrXirCompileContext owner=context_new();uint64_t before=held(owner.resources);
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(owner.resources,&session)==XR_COMPILE_RESOURCE_OK);
    char source[]="const narrow:i8=42\r\nconst wide:i64=narrow\r\n";AstNode *program=NULL;
    CHECK(xr_compile_parse_with_source(session,source,NULL,&program)==XR_PARSE_OK && program &&
        program->as.program.count==2);
    AstNode *node=program->as.program.statements[1]->as.var_decl.initializer;
    CHECK(node && node->type==AST_VARIABLE && node->node_id && node->line==2);
    XrXirTypes types={0};XrXirTypedConversionContext context={.compile=&owner,.types=&types};
    XrXirTypedConversionInput input={.origin={node->node_id,0,node->line,node->column,node->end_line,node->end_column},
        .actual=XR_XIR_I8,.expected=XR_XIR_I64,.has_expected=true};XrXirTypedConversion conversion={0};
    CHECK(xr_xir_typed_conversion_check(&context,&input,&conversion,NULL)==XR_XIR_OK && conversion.origin.node_id==node->node_id && conversion.origin.line==2);
    memset(source,'!',sizeof(source));memset(&input,0xa5,sizeof(input));memset(&context,0xa5,sizeof(context));
    xr_compile_session_free(session);xr_program_destroy(program);CHECK(held(owner.resources)==before);xr_compile_resources_release(owner.resources);
    return conversion;
}
int main(void) {
    relations();controls();closed_interface();nullable_ancestor();(void)retired_conversion();
    puts("Typed conversion HIR: complete contextual rules, preserved authority, controls and retired syntax to HIR PASS");return 0;
}
