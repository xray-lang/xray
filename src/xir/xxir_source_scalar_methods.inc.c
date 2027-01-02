/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_scalar_methods.inc.c - Governed floating, boolean and rune calls
 *
 * KEY CONCEPT: Exact declaration identities select ordinary verified operations.
 */
static uint32_t source_scalar_identity(XrXirType type) {
    return xr_xir_float_bits(type) ? XR_NATIVE_DECLARATION_FLOAT :
        type==XR_XIR_BOOL ? XR_NATIVE_DECLARATION_BOOLEAN :
        type==XR_XIR_RUNE ? XR_NATIVE_DECLARATION_RUNE : 0;
}
static bool source_scalar_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(source_scalar_identity(receiver.type));
    if (!native || !source_native_admit(ctx,native)) return false;
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,source_member_access_form(ctx, call.callee).name);
    if (!member || !member->is_public || !member->is_method || member->is_static ||
        member->receiver!=XR_NATIVE_RECEIVER_READ)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,native->id==XR_NATIVE_DECLARATION_FLOAT ? "E0380: a float has no such member" :
            native->id==XR_NATIVE_DECLARATION_BOOLEAN ? "E0380: a bool has no such member" : "E0380: a rune has no such member");
    if (member->function) {
        /* The library is written for f64, which holds every f32 exactly. */
        if (receiver.type==XR_XIR_F32 && !source_recipe_record(ctx,
            (XrXirInstruction){XR_XIR_CONVERT_NUMBER,XR_XIR_F64,{receiver.id,0},{0},0,{0}},&receiver)) return false;
        return source_library_member_call(ctx,node,&receiver,(SourceSubstitution){0},value);
    }
    if (member->parameter_count || call.type_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0355: this method does not take these arguments");
    bool text=member->operation==XR_NATIVE_OPERATION_FLOAT_TO_STRING ||
        member->operation==XR_NATIVE_OPERATION_BOOL_TO_STRING || member->operation==XR_NATIVE_OPERATION_RUNE_TO_STRING;
    uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.supplied=&supplied,.diagnostic="E0355: this method does not take these arguments",.native_owner=native->id})) return false;
    if (text) return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TO_STRING,XR_XIR_STRING,{receiver.id,0},{0},0,{0}},value);
    switch (member->operation) {
    case XR_NATIVE_OPERATION_RUNE_IS_LETTER:
    case XR_NATIVE_OPERATION_RUNE_IS_NUMBER:
    case XR_NATIVE_OPERATION_RUNE_IS_ALPHANUMERIC:
    case XR_NATIVE_OPERATION_RUNE_IS_WHITESPACE: {
        static const struct { XrNativeOperation operation; XrXirOp op; } predicates[]={
            {XR_NATIVE_OPERATION_RUNE_IS_LETTER,XR_XIR_RUNE_IS_LETTER},
            {XR_NATIVE_OPERATION_RUNE_IS_NUMBER,XR_XIR_RUNE_IS_NUMBER},
            {XR_NATIVE_OPERATION_RUNE_IS_ALPHANUMERIC,XR_XIR_RUNE_IS_ALPHANUMERIC},
            {XR_NATIVE_OPERATION_RUNE_IS_WHITESPACE,XR_XIR_RUNE_IS_WHITESPACE}
        };
        uint32_t index=0;
        while (predicates[index].operation!=member->operation) ++index;
        return source_recipe_record(ctx,(XrXirInstruction){predicates[index].op,XR_XIR_BOOL,
            {receiver.id,0},{0},0,{0}},value);
    }
    case XR_NATIVE_OPERATION_RUNE_TO_U32:
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RUNE_TO_INTEGER,XR_XIR_U32,{receiver.id,0},{0},0,{0}},value);
    default: return source_fail(ctx,node,XR_XIR_BAD_TYPE,"scalar operation has no admitted recipe");
    }
}
