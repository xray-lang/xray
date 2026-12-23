/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_string_runes.inc.c - Checked Unicode cursor construction
 *
 * KEY CONCEPT:
 *   The authenticated String declaration creates an independently owned
 *   cursor over its immutable backing.
 */
static bool source_string_runes_signature(SourceContext *ctx,SourceNode *node,
    XrXirType receiver,const XrNativeMemberDeclaration *member,XrXirType *type) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    if(!node || source_form(ctx, node)!=AST_CALL_EXPR)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Rune producer requires its actual call");
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if(!native || !member || receiver!=XR_XIR_STRING || member->operation!=XR_NATIVE_OPERATION_STRING_RUNES ||
        call.arg_count || call.type_arg_count || call.default_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Rune producer requires its exact String receiver declaration");
    return source_iterator_type(ctx,XR_XIR_RUNE,XR_XIR_NEVER,type);
}
static bool source_string_runes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *output) {
    XrXirType result;
    return source_string_runes_signature(ctx,node,receiver.type,member,&result) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_STRING_RUNES,result,{receiver.id},{0},0,{0}},output) &&
        source_string_value_reference(ctx,source_call_expr_form(ctx, node).callee,member,result);
}
