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
static bool source_string_runes_signature(SourceContext *ctx,AstNode *node,
    SourceValue receiver,const XrNativeMemberDeclaration *member,XrXirType *type) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    if(!node || node->type!=AST_CALL_EXPR)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Rune producer requires its actual call");
    const CallExprNode *call=&node->as.call_expr;
    if(!native || !member || receiver.type!=XR_XIR_STRING || member!=xr_native_declaration_member(native,"runes") ||
        !member->is_public || !member->is_method || member->is_static ||
        member->receiver!=XR_NATIVE_RECEIVER_READ || member->parameter_count ||
        member->operation!=XR_NATIVE_OPERATION_STRING_RUNES || member->result!=XR_NATIVE_TERM_ITERATOR_RUNE ||
        member->allocation!=XR_NATIVE_ALLOCATION_MAY_HEAP || member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
        !member->failures || strcmp(member->failures,"allocation,retain,limit") ||
        call->arg_count || call->type_arg_count || call->default_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Rune producer requires its exact String receiver declaration");
    return source_iterator_type(ctx,XR_XIR_RUNE,XR_XIR_NEVER,type);
}
static bool source_string_runes_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *output) {
    XrXirType result;
    return source_string_runes_signature(ctx,node,receiver,member,&result) &&
        source_recipe_record(ctx,(XrXirInstruction){XR_XIR_STRING_RUNES,result,{receiver.id},{0},0,{0}},output) &&
        source_string_value_reference(ctx,node->as.call_expr.callee,member,result);
}
