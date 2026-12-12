/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_string.inc.c - Governed string value method calls
 *
 * KEY CONCEPT:
 *   The receiver snapshot survives argument effects and suspension.
 */
#include "xxir_intrinsic.h"

static bool source_string_bytes_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value);
static bool source_string_value_reference(SourceContext *ctx,AstNode *node,
    const XrNativeMemberDeclaration *member,XrXirType result);
static bool source_string_split_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *output);
static bool source_string_value_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value);
static bool source_string_declaration(SourceContext *ctx) {
    if (ctx->string_declaration) return true;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (!source_native_admit(ctx,native)) return false;
    XrXirSourceQueryModule *modules = source_query_append(ctx, ctx->query.modules,
        &ctx->query.module_count, &ctx->query_module_capacity, sizeof(*modules));
    if (!modules) return false;
    ctx->query.modules = modules; ctx->string_module = ctx->query.module_count - 1;
    modules[ctx->string_module] = (XrXirSourceQueryModule) {
        native->identity, native->source_path, native->source_fingerprint};
    SourceName symbol = {0}; symbol.name = source_owned_text(ctx, native->name);
    if (!symbol.name) return false;
    XrXirSourceRange range = {ctx->string_module, (int)native->line, (int)native->column,
        (int)native->line, (int)(native->column + source_text_size(ctx, native->name))};
    if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_TYPE, 0, range)) return false;
    ctx->string_declaration = symbol.declaration;
    XrXirSourceDeclaration *record = (XrXirSourceDeclaration *)&ctx->query.declarations[symbol.declaration - 1];
    record->native_identity = native->id; record->exported = true;
    record->type = (XrXirSourceType) {XR_XIR_STRING, 0, true};
    return true;
}
static bool source_string_member_reference(SourceContext *ctx, AstNode *node,
    const XrNativeMemberDeclaration *member) {
    const XrNativeIntrinsicDeclaration *intrinsic = xr_native_intrinsic_for_member(
        xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING), member);
    uint32_t index = (uint32_t)member->operation - XR_NATIVE_OPERATION_STRING_CONTAINS;
    if (index >= sizeof(ctx->string_members) / sizeof(ctx->string_members[0]))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string member identity is not executable");
    if (!ctx->string_members[index]) {
        SourceName symbol = {0}; symbol.name = source_owned_text(ctx, member->name);
        if (!symbol.name) return false;
        XrXirSourceRange range = {ctx->string_module, (int)member->line, (int)member->column,
            (int)member->line, (int)(member->column + source_text_size(ctx, member->name))};
        if (!source_query_declare(ctx, &symbol, XR_XIR_SOURCE_MEMBER, ctx->string_declaration, range)) return false;
        ctx->string_members[index] = symbol.declaration;
        XrXirSourceType *parameter = source_alloc(ctx, member->parameter_count, sizeof(*parameter));
        if (!parameter) return false;
        for (uint32_t i = 0; i < member->parameter_count; ++i) {
            XrXirType type = i ? XR_XIR_I64 : XR_XIR_STRING;
            if (intrinsic && !xr_xir_intrinsic_parameter(intrinsic, i + 1, &type))
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "intrinsic parameter is not representable");
            parameter[i] = (XrXirSourceType) {type, 0, true};
        }
        XrXirSourceDeclaration *record = (XrXirSourceDeclaration *)&ctx->query.declarations[symbol.declaration - 1];
        record->native_identity = member->id;
        record->signature = source_owned_text(ctx, member->signature);
        if (!record->signature) return false;
        XrXirType result = member->result == XR_NATIVE_TERM_BOOL ? XR_XIR_BOOL : XR_XIR_I64;
        if (intrinsic && !xr_xir_intrinsic_type(member->result, &result))
            return source_fail(ctx, node, XR_XIR_BAD_TYPE, "intrinsic result is not representable");
        record->type = (XrXirSourceType) {result, 0, true};
        record->parameters = parameter; record->parameter_count = member->parameter_count; record->exported = true;
    }
    return source_query_target_token_reference(ctx,node,
        ctx->string_members[index], XR_XIR_SOURCE_CALL);
}
static bool source_string_slice_reference(SourceContext *ctx,AstNode *node,
    const XrNativeMemberDeclaration *member) {
    uint32_t declaration=0;
    for(uint32_t i=0;i<ctx->query.declaration_count;++i) {
        if(ctx->diagnostic.status!=XR_XIR_OK) return false;
        const XrXirSourceDeclaration *row=&ctx->query.declarations[i];
        if(row->kind==XR_XIR_SOURCE_MEMBER && row->parent==ctx->string_declaration &&
            row->native_identity==member->id) {declaration=row->id;break;}
    }
    if(!declaration) {
        SourceName symbol={0};symbol.name=source_owned_text(ctx,member->name);
        const char *signature=source_owned_text(ctx,member->signature);
        XrXirSourceType *parameters=source_alloc(ctx,2,sizeof(*parameters));
        if(!symbol.name || !signature || !parameters) return false;
        parameters[0]=(XrXirSourceType){XR_XIR_I64,0,true};parameters[1]=parameters[0];
        XrXirSourceRange range={ctx->string_module,(int)member->line,(int)member->column,
            (int)member->line,(int)(member->column+source_text_size(ctx,member->name))};
        if(!source_query_declare(ctx,&symbol,XR_XIR_SOURCE_MEMBER,ctx->string_declaration,range)) return false;
        declaration=symbol.declaration;
        XrXirSourceDeclaration *row=(XrXirSourceDeclaration *)&ctx->query.declarations[declaration-1];
        row->native_identity=member->id;row->signature=signature;row->exported=true;
        row->type=(XrXirSourceType){XR_XIR_STRING,0,true};row->parameters=parameters;row->parameter_count=2;
    }
    return source_query_target_token_reference(ctx,node,declaration,XR_XIR_SOURCE_CALL);
}
static bool source_string_display_signature(SourceContext *ctx,AstNode *node,
    const XrNativeMemberDeclaration *member,const XrXirType *types,uint32_t count,XrXirType result,
    const SourceCallDisplayBinding *display) {
    if(!ctx->call_observations)return true;
    if(!ctx->calls.count||member->parameter_count!=count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"string call display has no actual declaration");
    uint32_t selected=ctx->calls.count-1;
    const XrXirSourceCall *call=&ctx->calls.items[selected];
    if(call->reference>=ctx->query.reference_count)return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"string call display reference is missing");
    uint32_t target=ctx->query.references[call->reference].target;
    if(!target||target>ctx->query.declaration_count||ctx->query.declarations[target-1].native_identity!=member->id)
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"string call display identity diverged");
    XrXirSourceType *parameters=count?source_alloc(ctx,count,sizeof(*parameters)):NULL;
    uint32_t *flags=count?source_alloc(ctx,count,sizeof(*flags)):NULL;
    const char **names=count?source_alloc(ctx,count,sizeof(*names)):NULL;
    uint32_t *modes=count?source_alloc(ctx,count,sizeof(*modes)):NULL;
    if(count&&(!parameters||!flags||!names||!modes))return false;
    for(uint32_t p=0;p<count;++p) {
        if(!source_request_poll(ctx,node))return false;
        parameters[p]=source_query_type(ctx,types[p]);
        flags[p]=(member->parameters[p].optional?XR_XIR_SOURCE_CALL_OPTIONAL:0)|
            (member->parameters[p].variadic?XR_XIR_SOURCE_CALL_VARIADIC:0);
        names[p]=source_owned_text(ctx,member->parameters[p].name);if(!names[p])return false;
        modes[p]=XR_PARAM_READ;
    }
    XrXirSourceDeclaration *declaration=(XrXirSourceDeclaration *)&ctx->query.declarations[target-1];
    declaration->parameter_names=names;declaration->parameter_modes=modes;
    XrXirSourceCall *observed=(XrXirSourceCall *)&ctx->calls.items[selected];
    observed->signature=(XrXirSourceCallSignature){.parameters=parameters,.parameter_count=count,
        .result=source_query_type(ctx,result),.known=true,.owner_type=source_query_type(ctx,XR_XIR_STRING),.parameter_flags=flags};
    observed->argument_formals=display->argument_formals;observed->argument_count=display->argument_count;
    observed->argument_binding_known=display->argument_binding_known;return true;
}
/* The three static conversions have distinct member IDs and one input each.
 * Intern once per declaration, even in modules with many conversion sites. */
static bool source_string_static_unary_reference(SourceContext *ctx,AstNode *node,
    const XrNativeMemberDeclaration *member,XrXirType type) {
    if (!source_string_declaration(ctx)) return false;
    if (!member || !member->is_static || member->parameter_count!=1 || !member->id ||
        member->id>sizeof(ctx->string_static_members)/sizeof(ctx->string_static_members[0]))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"static string conversion declaration is inconsistent");
    uint32_t *declaration=&ctx->string_static_members[member->id-1];
    if (!*declaration) {
        SourceName symbol={0};symbol.name=source_owned_text(ctx,member->name);
        const char *signature=source_owned_text(ctx,member->signature);
        XrXirSourceType *parameter=source_alloc(ctx,1,sizeof(*parameter));
        if (!symbol.name || !signature || !parameter) return false;
        *parameter=(XrXirSourceType){type,0,true};
        XrXirSourceRange range={ctx->string_module,(int)member->line,(int)member->column,
            (int)member->line,(int)(member->column+source_text_size(ctx,member->name))};
        if (!source_query_declare(ctx,&symbol,XR_XIR_SOURCE_MEMBER,ctx->string_declaration,range)) return false;
        *declaration=symbol.declaration;
        XrXirSourceDeclaration *row=(XrXirSourceDeclaration *)&ctx->query.declarations[*declaration-1];
        row->native_identity=member->id;row->signature=signature;row->exported=true;
        row->type=(XrXirSourceType){XR_XIR_STRING,0,true};row->parameters=parameter;row->parameter_count=1;
    }
    return source_query_target_token_reference(ctx,node->as.member_access.object,ctx->string_declaration,XR_XIR_SOURCE_READ) &&
        source_query_target_token_reference(ctx,node,*declaration,XR_XIR_SOURCE_CALL);
}
static bool source_string_from_rune_call(SourceContext *ctx,AstNode *node,SourceValue *value) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    if (!source_native_admit(ctx,native)) return false;
    CallExprNode *call=&node->as.call_expr;
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,call->callee->as.member_access.name);
    if (!member || member->id!=3 || member->operation!=XR_NATIVE_OPERATION_STRING_FROM_RUNE ||
        !member->is_static || !member->is_method || !member->is_public || member->receiver!=XR_NATIVE_RECEIVER_READ ||
        member->parameter_count!=1 || !member->parameters || member->parameters[0].type!=XR_NATIVE_TERM_RUNE ||
        member->parameters[0].optional || member->parameters[0].variadic || member->parameters[0].escaping ||
        member->result!=XR_NATIVE_TERM_STRING || member->allocation!=XR_NATIVE_ALLOCATION_MAY_HEAP ||
        member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED || call->type_arg_count || call->default_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"string.fromRune requires its declared static signature");
    XrXirType parameter=XR_XIR_RUNE;
    SourceValue argument={0};
    uint32_t supplied=0;
    SourceCallDisplayBinding display={0};
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&argument,.supplied=&supplied,.diagnostic="string.fromRune requires one rune",
        .native_owner=native->id,.display=&display})) return false;
    if (argument.type!=XR_XIR_RUNE)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"string.fromRune requires one rune");
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TO_STRING,XR_XIR_STRING,{argument.id,0},{0},0,{0}},value) &&
        source_string_static_unary_reference(ctx,call->callee,member,parameter) &&
        source_string_display_signature(ctx,node,member,&parameter,1,XR_XIR_STRING,&display);
}
static bool source_string_intrinsic_call(SourceContext *ctx, AstNode *node,
    SourceValue receiver, const XrNativeIntrinsicDeclaration *call, SourceValue *value) {
    bool slice=call->implementation==XR_NATIVE_INTRINSIC_IMPLEMENTATION_STRING_SLICE;
    uint32_t count=slice?2u:1u;
    XrXirType parameters[2]={0},result;
    if (xr_xir_intrinsic(call->id) != call || call->member->parameter_count != count ||
        !xr_xir_intrinsic_parameter(call, 1, parameters) ||
        (slice && !xr_xir_intrinsic_parameter(call, 2, parameters+1)) ||
        !xr_xir_intrinsic_type(call->member->result, &result))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "intrinsic declaration is not executable");
    SourceValue arguments[3] = {receiver, {0}, {0}};
    uint32_t supplied = 0;SourceCallDisplayBinding display={0};
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=1,.maximum=count,
        .values=&arguments[1],.supplied=&supplied,.diagnostic="intrinsic requires its declared plain arguments",.native_owner=XR_NATIVE_DECLARATION_STRING,.display=&display})) return false;
    for(uint32_t p=0;p<supplied;++p) if(arguments[p+1].type!=parameters[p])
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"intrinsic argument type mismatch");
    if(slice && supplied==1 && !source_recipe_record(ctx,
        (XrXirInstruction){XR_XIR_STRING_LEN,XR_XIR_I64,{receiver.id},{0},0,{0}},arguments+2)) return false;
    XrXirInstruction instruction = {XR_XIR_CALL_INTRINSIC, result, {0}, {0}, call->id, {0}};
    return source_recipe_group(ctx, instruction, arguments, count+1, value) &&
        (slice?source_string_slice_reference(ctx,node->as.call_expr.callee,call->member):
            source_string_member_reference(ctx,node->as.call_expr.callee,call->member))&&
        source_string_display_signature(ctx,node,call->member,parameters,count,result,&display);
}
static bool source_string_call(SourceContext *ctx, AstNode *node, SourceValue receiver, SourceValue *value) {
    CallExprNode *call = &node->as.call_expr;
    if (!source_string_declaration(ctx)) return false;
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const XrNativeMemberDeclaration *member = source_native_member(ctx,native,call->callee->as.member_access.name);
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (member && member->operation==XR_NATIVE_OPERATION_STRING_RUNES)
        return source_string_runes_call(ctx,node,receiver,member,value);
    if (member && member->operation==XR_NATIVE_OPERATION_STRING_SPLIT)
        return source_string_split_call(ctx,node,receiver,member,value);
    if (member && member==xr_native_declaration_member(native,"bytes"))
        return source_string_bytes_call(ctx,node,receiver,member,value);
    if (member && (member->operation==XR_NATIVE_OPERATION_STRING_COPY_BYTES ||
        member->operation==XR_NATIVE_OPERATION_STRING_REPLACE || member->operation==XR_NATIVE_OPERATION_STRING_REPLACE_ALL))
        return source_string_value_call(ctx,node,receiver,member,value);
    if (member && (member->operation==XR_NATIVE_OPERATION_STRING_TO_STRING ||
        member->operation==XR_NATIVE_OPERATION_STRING_REPEAT))
        return source_string_owned_call(ctx,node,receiver,member,value);
    if (!member || !member->is_public || member->is_static || !member->parameter_count ||
        member->receiver != XR_NATIVE_RECEIVER_READ)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string member has no admitted value-operation contract");
    const XrNativeIntrinsicDeclaration *intrinsic = xr_native_intrinsic_for_member(native, member);
    if (intrinsic) return source_string_intrinsic_call(ctx, node, receiver, intrinsic, value);
    if(member->parameters[0].type!=XR_NATIVE_TERM_STRING)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"string operation pattern declaration is inconsistent");
    XrXirOp operation = XR_XIR_INVALID;
    XrXirType result = XR_XIR_BOOL;
    switch (member->operation) {
    case XR_NATIVE_OPERATION_STRING_INDEX_OF: operation = XR_XIR_STRING_INDEX_OF; result = XR_XIR_I64; break;
    case XR_NATIVE_OPERATION_STRING_LAST_INDEX_OF: operation = XR_XIR_STRING_LAST_INDEX_OF; result = XR_XIR_I64; break;
    default: return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string member identity is not executable");
    }
    bool indexed = operation == XR_XIR_STRING_INDEX_OF;
    if (member->parameter_count != (indexed ? 2u : 1u) ||
        member->result != (result == XR_XIR_BOOL ? XR_NATIVE_TERM_BOOL : XR_NATIVE_TERM_I64) ||
        (indexed && (member->parameters[1].type != XR_NATIVE_TERM_I64 || !member->parameters[1].optional)))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string operation declaration shape is inconsistent");
    SourceValue args[3] = {receiver, {0}, {0}};
    XrXirType parameters[]={XR_XIR_STRING,XR_XIR_I64};uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=1,.maximum=indexed ? 2u : 1u,
        .values=&args[1],.supplied=&supplied,.diagnostic="string operation requires its declared plain arguments",.native_owner=XR_NATIVE_DECLARATION_STRING})) return false;
    if (args[1].type != XR_XIR_STRING)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string operation pattern type mismatch");
    if (indexed) {
        if (supplied == 2) {
            if (args[2].type != XR_XIR_I64)
                return source_fail(ctx, node, XR_XIR_BAD_TYPE, "string search start requires i64");
        } else if (!source_recipe_record(ctx, (XrXirInstruction) {XR_XIR_CONST_INT, XR_XIR_I64, {0}, {0}, 0, {0}}, &args[2])) return false;
        if (!source_recipe_group(ctx, (XrXirInstruction) {operation, result, {0}, {0}, 0, {0}}, args, 3, value)) return false;
    } else if (!source_recipe_record(ctx, (XrXirInstruction) {operation, result, {args[0].id, args[1].id}, {0}, 0, {0}}, value)) return false;
    return source_string_member_reference(ctx, call->callee, member);
}
