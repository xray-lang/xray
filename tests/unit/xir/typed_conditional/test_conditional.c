/* xray - Copyright (c) 2026 Xinglei Xu. Licensed under the MIT License. */
#include "xir/xxir_typed_conditional.h"
#include "xir/xxir_typed_nullable.h"
#include "types/xty_pool.h"
#include "xir/xxir_construction.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(c) do { if (!(c)) { fprintf(stderr,"%d: %s\n",__LINE__,#c);exit(1); } } while (0)

static XrXirTypedConditional checked(const XrXirTypedConversionContext *context,XrXirTypedConditionalInput input) {
    input.origin=(XrXirTypedConversionOrigin){31,7,2,4,2,21};
    XrXirTypedConditional node={0};const char *reason=NULL;
    CHECK(xr_xir_typed_conditional_check(context,&input,&node,&reason)==XR_XIR_OK && !reason);
    CHECK(node.yes.source==input.yes && node.no.source==input.no);
    CHECK(node.yes.target==node.result && node.no.target==node.result);
    memset(&input,0,sizeof(input));
    return node;
}
static void refused(const XrXirTypedConversionContext *context,XrXirTypedConditionalInput input,
    XrXirStatus status,const char *message) {
    XrXirTypedConditional output;memset(&output,0xa5,sizeof(output));
    unsigned char before[sizeof(output)];memcpy(before,&output,sizeof(output));
    const char *reason=NULL;
    CHECK(xr_xir_typed_conditional_check(context,&input,&output,&reason)==status);
    CHECK(reason && (!message || !strcmp(reason,message)) && !memcmp(before,&output,sizeof(output)));
}
static void relations(const XrXirTypedConversionContext *context) {
    const XrXirType pairs[][3]={
        {XR_XIR_I8,XR_XIR_I64,XR_XIR_I64},{XR_XIR_I32,XR_XIR_I16,XR_XIR_I32},
        {XR_XIR_U8,XR_XIR_U16,XR_XIR_U16},{XR_XIR_U64,XR_XIR_U32,XR_XIR_U64},
        {XR_XIR_F32,XR_XIR_F64,XR_XIR_F64},{XR_XIR_F64,XR_XIR_F32,XR_XIR_F64},
        {XR_XIR_F32,XR_XIR_F32,XR_XIR_F32},{XR_XIR_UNIT,XR_XIR_UNIT,XR_XIR_UNIT},
        {XR_XIR_STRING,XR_XIR_STRING,XR_XIR_STRING},{XR_XIR_BOOL,XR_XIR_BOOL,XR_XIR_BOOL}
    };
    for(size_t i=0;i<sizeof(pairs)/sizeof(pairs[0]);++i) {
        const XrXirType *p=pairs[i];
        XrXirTypedConditionalInput input={.yes=p[0],.no=p[1],.expected=(XrXirType)UINT32_MAX};
        XrXirTypedConditional node=checked(context,input);
        CHECK(node.yes.origin.node_id==31 && node.no.origin.module==7 && node.yes.origin.column==4 &&
            node.no.origin.end_column==21 && node.result==p[2]);
        CHECK(node.yes.kind==(p[0]==p[2]?XR_XIR_TYPED_CONVERSION_IDENTITY:XR_XIR_TYPED_CONVERSION_NUMBER));
        CHECK(node.no.kind==(p[1]==p[2]?XR_XIR_TYPED_CONVERSION_IDENTITY:XR_XIR_TYPED_CONVERSION_NUMBER));
    }
    const char *common="both branches need one type";
    XrXirTypedConditionalInput input={.yes=XR_XIR_I8,.no=XR_XIR_U64};
    refused(context,input,XR_XIR_BAD_TYPE,common);
    input.no=XR_XIR_F64;refused(context,input,XR_XIR_BAD_TYPE,common);
    input.no=XR_XIR_BOOL;refused(context,input,XR_XIR_BAD_TYPE,common);
    input.no=XR_XIR_I16;input.has_expected=true;input.expected=XR_XIR_I64;
    XrXirTypedConditional node=checked(context,input);
    CHECK(node.result==XR_XIR_I64 && node.yes.kind==XR_XIR_TYPED_CONVERSION_NUMBER && node.no.kind==node.yes.kind);
    input.expected=XR_XIR_I8;
    refused(context,input,XR_XIR_BAD_TYPE,"E0352: this value has another type than this place needs");
    input.expected=XR_XIR_UNIT;
    refused(context,input,XR_XIR_BAD_TYPE,"E0352: this value has another type than this place needs");
    input.yes=input.no=XR_XIR_UNIT;
    CHECK(checked(context,input).result==XR_XIR_UNIT);
    refused(NULL,input,XR_XIR_BAD_STRUCTURE,"conditional input is missing");
}
static void bounds(const XrXirTypedConversionContext *context) {
    XrXirType nullable=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirType callable=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1);
    XrXirTypedConditionalInput input={.yes=XR_XIR_I64,.no=nullable,.expected=nullable,.has_expected=true};
    XrXirTypedConditional node=checked(context,input);
    CHECK(node.yes.kind==XR_XIR_TYPED_CONVERSION_NULLABLE && node.no.kind==XR_XIR_TYPED_CONVERSION_IDENTITY);
    input.yes=input.no=input.expected=callable;
    node=checked(context,input);
    CHECK(node.yes.kind==XR_XIR_TYPED_CONVERSION_CALLABLE && node.no.kind==node.yes.kind && !node.yes.argument);
    /* A branch that takes its own type is the same value. */
    input.inferred=true;
    node=checked(context,input);
    CHECK(node.yes.kind==XR_XIR_TYPED_CONVERSION_IDENTITY && node.no.kind==node.yes.kind);
    input.has_expected=input.inferred=false;
    node=checked(context,input);
    CHECK(node.yes.kind==XR_XIR_TYPED_CONVERSION_IDENTITY && node.no.kind==node.yes.kind);
    input.argument=XR_XIR_TYPED_ARGUMENT_BOUND;
    node=checked(context,input);
    CHECK(node.yes.kind==XR_XIR_TYPED_CONVERSION_COPY && node.no.kind==node.yes.kind);
    CHECK(node.yes.argument && node.no.argument && node.yes.declared_bound==callable);
}
static void callback_join(XrXirTypedConversionContext context) {
    XrXirTypeNode nodes[] = {
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_ERROR,.result=XR_XIR_I64}
    };
    XrXirTypes types={.nodes=nodes,.count=2};
    context.types=&types;
    XrXirType narrow=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirType wide=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+1);
    XrXirTypedConditionalInput input={.yes=narrow,.no=wide,.expected=wide,.has_expected=true,.argument=XR_XIR_TYPED_ARGUMENT_BOUND};
    XrXirTypedConditional result=checked(&context,input);
    CHECK(result.result==wide && result.yes.target==wide && result.no.target==wide);
    CHECK(result.yes.kind==XR_XIR_TYPED_CONVERSION_CALLABLE && result.no.kind==XR_XIR_TYPED_CONVERSION_IDENTITY);
    CHECK(!result.yes.argument && !result.no.argument);
    input.expected=narrow;
    refused(&context,input,XR_XIR_BAD_TYPE,"the function may throw an error that this place does not accept");
    input.no=narrow;
    input.expected=wide;
    result=checked(&context,input);
    CHECK(result.result==narrow && result.yes.argument && result.yes.declared_bound==wide);
    /* A callee known by its type alone takes both branches as the type it declares. */
    input.no=wide;
    input.argument=XR_XIR_TYPED_ARGUMENT_CONVERTED;
    result=checked(&context,input);
    CHECK(result.result==wide && result.yes.target==wide && result.no.target==wide);
    CHECK(result.yes.argument==XR_XIR_TYPED_ARGUMENT_CONVERTED && result.no.argument==result.yes.argument);
}
static XrXirStatus fail_intern(void *owner,const XrXirTypeNode *node,XrXirType *output) {
    CHECK(node->kind==XR_XIR_TYPE_NULLABLE && node->element==XR_XIR_I64);
    *output=XR_XIR_I64;
    return *(const XrXirStatus *)owner;
}
/* A null default takes the type of the value that it stands beside. */
static void null_defaults(const XrXirTypes *types) {
    XrXirStatus status=XR_XIR_OUT_OF_MEMORY;
    XrXirTypedNullableContext context={.types=types,.intern=fail_intern,.intern_owner=&status};
    XrXirType nullable=(XrXirType)XR_XIR_CONSTRUCTED_TYPE_BASE;
    XrXirTypedNullableInput input={.role=XR_XIR_TYPED_NULLABLE_DEAD_DEFAULT,.source=XR_XIR_I64,.default_base=XR_XIR_I64,.null_default=true};
    XrXirTypedNullablePlan plan={.default_type=XR_XIR_STRING};
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OUT_OF_MEMORY && plan.default_type==XR_XIR_STRING);
    status=XR_XIR_BUDGET;
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_BUDGET && plan.default_type==XR_XIR_STRING);
    input.default_base=nullable;
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,NULL)==XR_XIR_OK && plan.default_type==nullable);
    const char *reason=NULL;
    input.default_base=(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+2);
    CHECK(xr_xir_typed_nullable_prepare(&context,&input,&plan,&reason)==XR_XIR_BAD_TYPE && plan.default_type==nullable);
    CHECK(reason && !strcmp(reason,"nullable element must be an ordinary value type"));
}
static bool cancel(const void *owner) {
    unsigned *polls=(unsigned *)owner;
    return ++*polls==3;
}
static void controls(XrXirTypedConversionContext context) {
    unsigned polls=0;
    XrCompileRequestOptions options={.cancel_poll=cancel,.cancel_context=&polls};
    XrCompileRequestControl control={0};context.control=&control;
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    XrXirTypedConditionalInput input={.yes=XR_XIR_I8,.no=XR_XIR_I64};
    refused(&context,input,XR_XIR_CANCELLED,NULL);
    CHECK(polls==3);
    refused(&context,input,XR_XIR_CANCELLED,NULL);
    CHECK(polls==3);
    control=(XrCompileRequestControl){0};
    options=(XrCompileRequestOptions){.deadline_mode=XR_COMPILE_DEADLINE_AFTER};
    CHECK(xr_compile_request_control_init(&options,&control)==XR_COMPILE_RESOURCE_OK);
    refused(&context,input,XR_XIR_DEADLINE,NULL);
    context.control=NULL;
    CHECK(checked(&context,input).result==XR_XIR_I64);
}
int main(void) {
    XrCompileResourceLimits limits={XR_COMPILE_MEMORY_ORDINARY,0,false};
    XrXirCompileContext owner={.limits=xr_xir_compile_default_limits()};
    CHECK(xr_compile_resources_new(&limits,&owner.resources)==XR_COMPILE_RESOURCE_OK);
    XrCompileResourceStats before={0},after={0};
    CHECK(xr_compile_resources_stats(owner.resources,&before)==XR_COMPILE_RESOURCE_OK);
    XrXirTypeNode nodes[]={{.kind=XR_XIR_TYPE_NULLABLE,.element=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CALLABLE,.element=XR_XIR_NEVER,.result=XR_XIR_I64},
        {.kind=XR_XIR_TYPE_CELL,.element=XR_XIR_I64}};
    XrXirTypes types={.nodes=nodes,.count=3};
    XrXirTypedConversionContext context={.compile=&owner,.types=&types};
    relations(&context);bounds(&context);null_defaults(&types);controls(context);
    callback_join(context);
    CHECK(xr_compile_resources_stats(owner.resources,&after)==XR_COMPILE_RESOURCE_OK && before.held_bytes==after.held_bytes);
    xr_compile_resources_release(owner.resources);
    return 0;
}
