/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_cast.c - Explicit numeric and text typing after producer retirement
 */
#include "xir/xxir_typed_cast.h"
#include "types/xty_pool.h"
#include "xir/xxir_construction.h"
#include "xir/xxir_generic.h"
#include "frontend/parser/xparse.h"
#include "toolchain/xcompiler_session.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
static const XrXirType numbers[]={XR_XIR_I8,XR_XIR_I16,XR_XIR_I32,XR_XIR_I64,
    XR_XIR_U8,XR_XIR_U16,XR_XIR_U32,XR_XIR_U64,XR_XIR_F32,XR_XIR_F64};
static XrXirTypedCastTarget target(XrXirTypedCastRole role,XrXirType type) {
    XrXirTypes types={0};XrXirTypedCastTargetInput input={.origin={3,7,2,8,2,12},.role=role,.target=type};
    XrXirTypedCastTarget output={0};const char *reason=NULL;
    CHECK(xr_xir_typed_cast_target_check(&types,&input,NULL,&output,&reason)==XR_XIR_OK && !reason);
    CHECK(output.type==type && output.role==role && !memcmp(&output.origin,&input.origin,sizeof(input.origin)));return output;
}
static void relations(void) {
    XrXirTypeNode nullable={.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_I64};XrXirTypes types={.nodes=&nullable,.count=1};
    for(size_t to=0;to<sizeof(numbers)/sizeof(numbers[0]);++to) {
        XrXirTypedCastTarget qualified=target(XR_XIR_TYPED_CAST_EXPLICIT,numbers[to]);
        for(size_t from=0;from<sizeof(numbers)/sizeof(numbers[0]);++from) {
            XrXirTypedCast node={0};CHECK(xr_xir_typed_cast_check(&types,&qualified,numbers[from],NULL,&node,NULL)==XR_XIR_OK);
            CHECK(node.kind==XR_XIR_TYPED_CAST_NUMBER && node.source==numbers[from] && node.target==numbers[to]);
            XrXirInstruction op=xr_xir_typed_cast_instruction(&node,7);
            CHECK(op.op==XR_XIR_CONVERT_NUMBER && op.type==numbers[to] && op.args[0]==7 && !op.args[1] && op.immediate==XR_XIR_WRITTEN_OPERATOR);
        }
        XrXirTypedCastLiteralContext context=xr_xir_typed_cast_literal_context(&qualified,true,false,UINT64_C(9223372036854775808));
        CHECK(context.present && context.type==XR_XIR_U64);
        CHECK(!xr_xir_typed_cast_literal_context(&qualified,true,false,INT64_MAX).present);
        CHECK(!xr_xir_typed_cast_literal_context(&qualified,true,true,UINT64_MAX).present);
        CHECK(!xr_xir_typed_cast_literal_context(&qualified,false,false,UINT64_MAX).present);
    }
    const XrXirType invalid[]={XR_XIR_BOOL,XR_XIR_RUNE,XR_XIR_STRING,XR_XIR_UNIT,XR_XIR_ERROR,XR_XIR_NEVER,
        (XrXirType)256,(XrXirType)XR_XIR_TYPE_PARAMETER_BASE};
    for(size_t i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i) {
        XrXirTypedCastTargetInput input={.role=XR_XIR_TYPED_CAST_EXPLICIT,.target=invalid[i]};
        XrXirTypedCastTarget qualified;memset(&qualified,0xa5,sizeof(qualified));XrXirTypedCastTarget before=qualified;const char *reason=NULL;
        if(invalid[i]!=XR_XIR_STRING) {
            CHECK(xr_xir_typed_cast_target_check(&types,&input,NULL,&qualified,&reason)==XR_XIR_BAD_TYPE);
            CHECK(reason && !strcmp(reason,"E0352: `as` converts only to a number type that is not nullable, or to string") && !memcmp(&qualified,&before,sizeof(qualified)));
        }
        qualified=target(XR_XIR_TYPED_CAST_EXPLICIT,XR_XIR_I64);XrXirTypedCast node;memset(&node,0xa5,sizeof(node));XrXirTypedCast original=node;
        CHECK(xr_xir_typed_cast_check(&types,&qualified,invalid[i],NULL,&node,&reason)==XR_XIR_BAD_TYPE);
        CHECK(reason && !strcmp(reason,"E0352: only a number can be converted to a number type") && !memcmp(&node,&original,sizeof(node)));
    }
    for(int role=XR_XIR_TYPED_CAST_EXPLICIT;role<=XR_XIR_TYPED_CAST_INTERPOLATION;++role) {
        XrXirTypedCastTarget qualified=target((XrXirTypedCastRole)role,XR_XIR_STRING);
        const XrXirType textual[]={XR_XIR_BOOL,XR_XIR_RUNE,XR_XIR_STRING};
        for(size_t i=0;i<13;++i) {
            XrXirType type=i<10?numbers[i]:textual[i-10];XrXirTypedCast node={0};
            CHECK(xr_xir_typed_cast_check(&types,&qualified,type,NULL,&node,NULL)==XR_XIR_OK && node.target==XR_XIR_STRING && node.source==type);
            CHECK(node.kind==(type==XR_XIR_STRING?XR_XIR_TYPED_CAST_IDENTITY:XR_XIR_TYPED_CAST_TO_TEXT));
            if(node.kind!=XR_XIR_TYPED_CAST_IDENTITY)CHECK(xr_xir_typed_cast_instruction(&node,5).op==XR_XIR_TO_STRING);
        }
        const XrXirType rejected[]={XR_XIR_UNIT,XR_XIR_ERROR,XR_XIR_NEVER,(XrXirType)256,(XrXirType)XR_XIR_TYPE_PARAMETER_BASE};
        for(size_t i=0;i<sizeof(rejected)/sizeof(rejected[0]);++i) {
            XrXirTypedCast node;memset(&node,0xa5,sizeof(node));XrXirTypedCast before=node;const char *reason=NULL;
            CHECK(xr_xir_typed_cast_check(&types,&qualified,rejected[i],NULL,&node,&reason)==XR_XIR_BAD_TYPE && !memcmp(&node,&before,sizeof(node)));
            CHECK(reason && !strcmp(reason,role==XR_XIR_TYPED_CAST_INTERPOLATION?"a value of this type cannot be put into a template string":"E0352: a value of this type cannot be converted to string"));
        }
    }
    XrXirTypedCastTargetInput safe={.role=XR_XIR_TYPED_CAST_EXPLICIT,.target=XR_XIR_I64,.safe=true};XrXirTypedCastTarget qualified;
    memset(&qualified,0xa5,sizeof(qualified));XrXirTypedCastTarget before=qualified;
    CHECK(xr_xir_typed_cast_target_check(&types,&safe,NULL,&qualified,NULL)==XR_XIR_BAD_TYPE && !memcmp(&qualified,&before,sizeof(qualified)));
    safe.role=(XrXirTypedCastRole)99;CHECK(xr_xir_typed_cast_target_check(&types,&safe,NULL,&qualified,NULL)==XR_XIR_BAD_STRUCTURE);
    qualified=target(XR_XIR_TYPED_CAST_EXPLICIT,XR_XIR_I64);qualified.type=XR_XIR_STRING;XrXirTypedCast node={0};
    CHECK(xr_xir_typed_cast_check(&types,&qualified,XR_XIR_I64,NULL,&node,NULL)==XR_XIR_BAD_STRUCTURE);
}
static void json_scalar_projection(void) {
    XrXirType optional=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypeNode nullable={.kind=XR_XIR_TYPE_NULLABLE};
    XrXirTypes types={.nodes=&nullable,.count=1};
    XrXirTypedCastTargetInput input={.role=XR_XIR_TYPED_CAST_EXPLICIT,.target=optional,.safe=true};
    const size_t count=sizeof(numbers)/sizeof(numbers[0]);
    for(size_t i=0;i<count+2;++i) {
        nullable.element=i<count?numbers[i]:i==count?XR_XIR_BOOL:XR_XIR_STRING;
        XrXirTypedCastTarget target={0};
        CHECK(xr_xir_typed_cast_target_check(&types,&input,NULL,&target,NULL)==XR_XIR_OK);
        CHECK(target.kind==XR_XIR_TYPED_CAST_JSON_SCALAR_OPTION && target.type==optional);
        XrXirTypedCast node={0};
        CHECK(xr_xir_typed_cast_check(&types,&target,XR_XIR_JSON_VALUE,NULL,&node,NULL)==XR_XIR_OK);
        CHECK(node.kind==target.kind && node.target==optional && node.source==XR_XIR_JSON_VALUE);
        XrXirTypedCast before=node;
        CHECK(xr_xir_typed_cast_check(&types,&target,nullable.element,NULL,&node,NULL)==XR_XIR_BAD_TYPE);
        CHECK(!memcmp(&node,&before,sizeof(node)));
        nullable.element=XR_XIR_RUNE;
        CHECK(xr_xir_typed_cast_check(&types,&target,XR_XIR_JSON_VALUE,NULL,&node,NULL)==XR_XIR_BAD_STRUCTURE);
        CHECK(!memcmp(&node,&before,sizeof(node)));
        CHECK(xr_xir_typed_cast_target_check(&types,&input,NULL,&target,NULL)==XR_XIR_BAD_TYPE);
    }
}
typedef struct Cancel {unsigned polls;bool stop;} Cancel;
static bool cancel(const void *opaque) {Cancel *state=(Cancel *)opaque;++state->polls;return state->stop;}
static void controls(void) {
    XrXirTypes types={0};XrXirTypedCastTargetInput input={.role=XR_XIR_TYPED_CAST_EXPLICIT,.target=XR_XIR_I8};
    XrXirTypedCastTarget qualified;memset(&qualified,0xa5,sizeof(qualified));XrXirTypedCastTarget original=qualified;
    Cancel state={0,true};XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&state};XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_cast_target_check(&types,&input,&control,&qualified,NULL)==XR_XIR_CANCELLED && state.polls==1 && !memcmp(&qualified,&original,sizeof(qualified)));
    qualified=target(XR_XIR_TYPED_CAST_EXPLICIT,XR_XIR_I8);XrXirTypedCast node;memset(&node,0xa5,sizeof(node));XrXirTypedCast before=node;state.polls=0;
    CHECK(xr_xir_typed_cast_check(&types,&qualified,XR_XIR_I64,&control,&node,NULL)==XR_XIR_CANCELLED && !state.polls && !memcmp(&node,&before,sizeof(node)));
    control=(XrCompileRequestControl){0};state.stop=false;CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_cast_check(&types,&qualified,XR_XIR_I64,&control,&node,NULL)==XR_XIR_OK && state.polls==1);
    control=(XrCompileRequestControl){0};options=(XrCompileRequestOptions){.deadline_mode=XR_COMPILE_DEADLINE_AFTER};node=before;
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_cast_check(&types,&qualified,XR_XIR_I64,&control,&node,NULL)==XR_XIR_DEADLINE && !memcmp(&node,&before,sizeof(node)));
    CHECK(xr_xir_typed_cast_target_check(&types,&input,&control,&qualified,NULL)==XR_XIR_DEADLINE);
    CHECK(xr_xir_typed_cast_check(&types,&qualified,XR_XIR_I64,NULL,&node,NULL)==XR_XIR_OK);
}
static XrXirTypedCast retired_cast(void) {
    const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats before={0},after={0};CHECK(xr_compile_resources_stats(resources,&before)==XR_COMPILE_RESOURCE_OK);
    XrCompilerSession *session=NULL;CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
    char source[]="var input:i64=255\r\nvar output=input as i8\r\n";AstNode *program=NULL;
    CHECK(xr_compile_parse_with_source(session,source,NULL,&program)==XR_PARSE_OK && program &&
        program->as.program.count==2);
    AstNode *syntax=program->as.program.statements[1]->as.var_decl.initializer;CHECK(syntax && syntax->type==AST_AS_EXPR && syntax->node_id);
    XrXirTypedCastTargetInput input={.origin={syntax->node_id,7,syntax->line,syntax->column,syntax->end_line,syntax->end_column},.role=XR_XIR_TYPED_CAST_EXPLICIT,.target=XR_XIR_I8};
    XrXirTypes types={0};XrXirTypedCastTarget qualified={0};XrXirTypedCast node={0};
    CHECK(xr_xir_typed_cast_target_check(&types,&input,NULL,&qualified,NULL)==XR_XIR_OK);
    CHECK(xr_xir_typed_cast_check(&types,&qualified,XR_XIR_I64,NULL,&node,NULL)==XR_XIR_OK && node.origin.node_id==syntax->node_id);
    CHECK(node.origin.module==7 && node.origin.line==2 && node.origin.column==syntax->column);
    memset(source,'!',sizeof(source));memset(&input,0xa5,sizeof(input));memset(&qualified,0xa5,sizeof(qualified));memset(&types,0xa5,sizeof(types));
    xr_program_destroy(program);xr_compile_session_free(session);
    CHECK(xr_compile_resources_stats(resources,&after)==XR_COMPILE_RESOURCE_OK && after.held_bytes==before.held_bytes);
    xr_compile_resources_release(resources);return node;
}
int main(void) {
    relations();json_scalar_projection();controls();(void)retired_cast();
    puts("Cast HIR: complete numeric/text domains, literal context, request failures and retired facts to HIR PASS");return 0;
}
