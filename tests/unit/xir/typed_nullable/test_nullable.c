/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * test_nullable.c - Nullable type relations, interning and retired Built facts
 */
#include "xir/xxir_typed_nullable.h"
#include "types/xty_pool.h"
#include "xir/xxir_construction.h"
#include "xir/xxir_generic.h"
#include "frontend/parser/xparse.h"
#include "toolchain/xcompiler_session.h"
#include "base/xmalloc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do {if(!(c)){fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1);}}while(0)
static XrXirTypedNullable checked(const XrXirTypedNullableContext *context,XrXirTypedNullableInput input,XrXirType fallback) {
    XrXirTypedNullablePlan plan;XrXirTypedNullable node;const char *reason=NULL;
    CHECK(xr_xir_typed_nullable_prepare(context,&input,&plan,&reason)==XR_XIR_OK && !reason);
    CHECK(xr_xir_typed_nullable_check(&plan,fallback,context->control,&node,&reason)==XR_XIR_OK && !reason);return node;
}
static void relations(void) {
    XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)256},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)258},
        {.kind=XR_XIR_TYPE_ARRAY,.element=XR_XIR_STRING},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=(XrXirType)260},
        {.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_UNIT}};
    XrXirTypes types={.nodes=nodes,.count=7};XrXirTypedNullableContext context={.types=&types};
    const XrXirType present[]={(XrXirType)256,(XrXirType)257,(XrXirType)259,(XrXirType)261,(XrXirType)262};
    const XrXirType elements[]={XR_XIR_I64,(XrXirType)256,(XrXirType)258,(XrXirType)260,XR_XIR_UNIT};
    for(size_t i=0;i<5;++i) {
        XrXirTypedNullableInput input={.origin={7,3,2,5,2,9},.source=present[i],.expected=present[i],.has_expected=true};
        input.role=XR_XIR_TYPED_NULLABLE_NULL;XrXirTypedNullable node=checked(&context,input,XR_XIR_UNIT);
        CHECK(node.kind==XR_XIR_TYPED_NULLABLE_NONE && node.result==present[i] && xr_xir_typed_nullable_instruction(&node,13).op==XR_XIR_NULLABLE_NONE);
        for(unsigned unequal=0;unequal<2;++unequal) {
            input.role=unequal?XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL:XR_XIR_TYPED_NULLABLE_EQUAL_NULL;node=checked(&context,input,XR_XIR_UNIT);
            XrXirInstruction op=xr_xir_typed_nullable_instruction(&node,13);
            CHECK(node.kind==XR_XIR_TYPED_NULLABLE_PRESENCE && node.result==XR_XIR_BOOL && op.op==XR_XIR_NULLABLE_IS_SOME && op.immediate==!unequal && op.args[0]==13);
        }
        for(unsigned forced=0;forced<2;++forced) {
            input.role=forced?XR_XIR_TYPED_NULLABLE_FORCE:XR_XIR_TYPED_NULLABLE_UNWRAP;node=checked(&context,input,XR_XIR_UNIT);
            CHECK(node.kind==XR_XIR_TYPED_NULLABLE_ELEMENT && node.result==elements[i] && xr_xir_typed_nullable_instruction(&node,13).op==XR_XIR_NULLABLE_UNWRAP);
            CHECK(xr_xir_typed_nullable_force_hint(&types,present[i])==elements[i]);
        }
        input.role=XR_XIR_TYPED_NULLABLE_COALESCE;input.has_expected=false;node=checked(&context,input,elements[i]);
        CHECK(node.kind==XR_XIR_TYPED_NULLABLE_BRANCH && node.result==elements[i] && node.unwrap_present);
        input.has_expected=true;node=checked(&context,input,present[i]);CHECK(node.result==present[i] && !node.unwrap_present);
        input.has_expected=false;input.null_default=true;XrXirType result=i==1?elements[i]:present[i];node=checked(&context,input,result);
        CHECK(node.result==result && node.unwrap_present==(i==1));
        CHECK(!memcmp(&node.origin,&input.origin,sizeof(node.origin)));
    }
    const XrXirType nonnull[]={XR_XIR_UNIT,XR_XIR_BOOL,XR_XIR_I8,XR_XIR_I16,XR_XIR_I32,XR_XIR_I64,XR_XIR_U8,XR_XIR_U16,XR_XIR_U32,
        XR_XIR_U64,XR_XIR_F32,XR_XIR_F64,XR_XIR_STRING,XR_XIR_RUNE,(XrXirType)258,(XrXirType)260};
    for(size_t i=0;i<sizeof(nonnull)/sizeof(nonnull[0]);++i) {
        XrXirTypedNullableInput input={.role=XR_XIR_TYPED_NULLABLE_FORCE,.source=nonnull[i]};XrXirTypedNullable node=checked(&context,input,XR_XIR_UNIT);
        CHECK(node.kind==XR_XIR_TYPED_NULLABLE_IDENTITY && node.result==nonnull[i] && xr_xir_typed_nullable_force_hint(&types,nonnull[i])==nonnull[i]);
        input.role=XR_XIR_TYPED_NULLABLE_COALESCE;node=checked(&context,input,nonnull[i]);CHECK(node.kind==XR_XIR_TYPED_NULLABLE_IDENTITY && node.result==nonnull[i]);
        const XrXirTypedNullableRole rejected[]={XR_XIR_TYPED_NULLABLE_NULL,XR_XIR_TYPED_NULLABLE_EQUAL_NULL,XR_XIR_TYPED_NULLABLE_UNEQUAL_NULL,XR_XIR_TYPED_NULLABLE_UNWRAP};
        const char *messages[]={"null requires an exact nullable context","comparison with null requires a nullable operand",
            "comparison with null requires a nullable operand","unwrap requires a nullable operand"};
        for(unsigned r=0;r<4;++r) {
            input.role=rejected[r];input.expected=nonnull[i];input.has_expected=true;
            XrXirTypedNullablePlan output;memset(&output,0xa5,sizeof(output));XrXirTypedNullablePlan before=output;const char *reason=NULL;
            CHECK(xr_xir_typed_nullable_prepare(&context,&input,&output,&reason)==XR_XIR_BAD_TYPE && reason && !strcmp(reason,messages[r]) && !memcmp(&output,&before,sizeof(output)));
        }
    }
    XrXirTypedNullableInput input={.role=XR_XIR_TYPED_NULLABLE_NULL,.expected=(XrXirType)256};XrXirTypedNullablePlan plan;
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_BAD_TYPE);
    input=(XrXirTypedNullableInput){.role=XR_XIR_TYPED_NULLABLE_COALESCE,.source=(XrXirType)256};CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OK);
    XrXirTypedNullable node;memset(&node,0xa5,sizeof(node));XrXirTypedNullable before=node;const char *reason=NULL;
    CHECK(xr_xir_typed_nullable_check(&plan,XR_XIR_STRING,NULL,&node,&reason)==XR_XIR_BAD_TYPE && !memcmp(&node,&before,sizeof(node)));
    CHECK(!strcmp(reason,"?? default must match the unwrapped element or its nullable context"));
    input.role=(XrXirTypedNullableRole)99;CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_BAD_STRUCTURE);
    CHECK(xr_xir_typed_nullable_prepare(NULL,&input,&plan,NULL)==XR_XIR_BAD_STRUCTURE);
}
typedef struct InternOwner {XrXirTypes types;XrXirTypeNode *storage;XrXirStatus status;unsigned calls;} InternOwner;
static XrXirStatus intern(void *opaque,const XrXirTypeNode *node,XrXirType *type) {
    InternOwner *owner=opaque;++owner->calls;if(owner->status!=XR_XIR_OK)return owner->status;
    XrXirTypeNode copy=*node;XrXirTypeNode *next=xr_malloc((size_t)(owner->types.count+1)*sizeof(*next));CHECK(next);
    memcpy(next,owner->storage,owner->types.count*sizeof(*next));next[owner->types.count]=copy;
    memset(owner->storage,0xa5,owner->types.count*sizeof(*next));xr_free(owner->storage);
    *type=(XrXirType)(256+owner->types.count);owner->storage=next;owner->types.nodes=next;++owner->types.count;return XR_XIR_OK;
}
static void interning(void) {
    InternOwner owner={0};owner.storage=xr_malloc(sizeof(*owner.storage));CHECK(owner.storage);
    owner.storage[0]=(XrXirTypeNode){.kind=XR_XIR_TYPE_CELL,.element=XR_XIR_I64};owner.types=(XrXirTypes){.nodes=owner.storage,.count=1};
    XrXirTypedNullableContext context={&owner.types,NULL,&owner,intern};XrXirTypedNullablePlan plan;
    XrXirTypedNullableInput input={.role=XR_XIR_TYPED_NULLABLE_DEAD_DEFAULT,.source=XR_XIR_I64,.default_base=XR_XIR_I64,.null_default=true};
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OK && owner.calls==1 && plan.default_type==(XrXirType)257);
    CHECK(owner.types.nodes[1].kind==XR_XIR_TYPE_NULLABLE && owner.types.nodes[1].element==XR_XIR_I64);
    XrXirTypedNullable node;CHECK(xr_xir_typed_nullable_check(&plan,(XrXirType)257,NULL,&node,NULL)==XR_XIR_OK && node.result==XR_XIR_I64 && node.kind==XR_XIR_TYPED_NULLABLE_IDENTITY);
    input.default_base=(XrXirType)257;CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OK && owner.calls==1);
    input.default_base=(XrXirType)256;CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_BAD_TYPE && owner.calls==1);
    input.default_base=XR_XIR_STRING;owner.status=XR_XIR_OUT_OF_MEMORY;memset(&plan,0xa5,sizeof(plan));XrXirTypedNullablePlan before=plan;
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OUT_OF_MEMORY && owner.calls==2 && !memcmp(&plan,&before,sizeof(plan)));
    context.intern=NULL;CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_BAD_STRUCTURE);
    memset(owner.storage,0xa5,owner.types.count*sizeof(*owner.storage));xr_free(owner.storage);memset(&owner,0xa5,sizeof(owner));
    CHECK(node.result==XR_XIR_I64 && node.default_type==(XrXirType)257);
}
typedef struct Cancel {unsigned polls;bool stop;} Cancel;
static bool cancel(const void *opaque) {Cancel *state=(Cancel *)opaque;++state->polls;return state->stop;}
static void controls(void) {
    XrXirTypes types={0};Cancel state={0,true};XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&state};XrCompileRequestControl control={0};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    XrXirTypedNullableContext context={.types=&types,.control=&control};XrXirTypedNullableInput input={.role=XR_XIR_TYPED_NULLABLE_FORCE,.source=XR_XIR_I64};
    XrXirTypedNullablePlan plan;memset(&plan,0xa5,sizeof(plan));XrXirTypedNullablePlan before=plan;
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_CANCELLED && state.polls==1 && !memcmp(&plan,&before,sizeof(plan)));
    control=(XrCompileRequestControl){0};state.stop=false;CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OK);state.stop=true;
    XrXirTypedNullable node;memset(&node,0xa5,sizeof(node));XrXirTypedNullable original=node;
    CHECK(xr_xir_typed_nullable_check(&plan,XR_XIR_UNIT,&control,&node,NULL)==XR_XIR_CANCELLED && !memcmp(&node,&original,sizeof(node)));
    state.polls=0;CHECK(xr_xir_typed_nullable_check(&plan,XR_XIR_UNIT,&control,&node,NULL)==XR_XIR_CANCELLED && !state.polls);
    control=(XrCompileRequestControl){0};options=(XrCompileRequestOptions){.deadline_mode=XR_COMPILE_DEADLINE_AFTER};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_DEADLINE);
    CHECK(xr_xir_typed_nullable_check(&plan,XR_XIR_UNIT,&control,&node,NULL)==XR_XIR_DEADLINE && !memcmp(&node,&original,sizeof(node)));
    CHECK(xr_xir_typed_nullable_check(&plan,XR_XIR_UNIT,NULL,&node,NULL)==XR_XIR_OK);
}
static XrXirTypedNullable retired_node(void) {
    const XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};XrCompileResources *resources=NULL;
    CHECK(xr_compile_resources_new(&limits,&resources)==XR_COMPILE_RESOURCE_OK);XrCompileResourceStats before={0},after={0};
    CHECK(xr_compile_resources_stats(resources,&before)==XR_COMPILE_RESOURCE_OK);XrCompilerSession *session=NULL;
    CHECK(xr_compile_session_new(resources,&session)==XR_COMPILE_RESOURCE_OK);
    char text[]="var value:i64?=null\nconst output=value!\n";AstNode *program=NULL;
    CHECK(xr_compile_parse(session,text,&program)==XR_PARSE_OK && program && program->as.program.count==2);
    AstNode *syntax=program->as.program.statements[1]->as.var_decl.initializer;CHECK(syntax && syntax->type==AST_FORCE_UNWRAP);
    XrXirTypeNode type={.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_I64};XrXirTypes types={.nodes=&type,.count=1};XrXirTypedNullableContext context={.types=&types};
    XrXirTypedNullableInput input={.origin={syntax->node_id,3,2,14,2,20},.role=XR_XIR_TYPED_NULLABLE_FORCE,.source=(XrXirType)256};
    XrXirTypedNullable node=checked(&context,input,XR_XIR_UNIT);memset(text,'!',sizeof(text));memset(&type,0xa5,sizeof(type));
    memset(&types,0xa5,sizeof(types));memset(&input,0xa5,sizeof(input));memset(&context,0xa5,sizeof(context));xr_program_destroy(program);xr_compile_session_free(session);
    CHECK(xr_compile_resources_stats(resources,&after)==XR_COMPILE_RESOURCE_OK && after.held_bytes==before.held_bytes);xr_compile_resources_release(resources);return node;
}
int main(void) {relations();interning();controls();(void)retired_node();puts("Nullable HIR: outer-layer relations, real default, growing interner, request failures and retired HIR PASS");return 0;}
