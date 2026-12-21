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
static bool source_scalar_call(SourceContext *ctx,AstNode *node,SourceValue receiver,SourceValue *value) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(source_scalar_identity(receiver.type));
    if (!native || !source_native_admit(ctx,native)) return false;
    CallExprNode *call=&node->as.call_expr;
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,call->callee->as.member_access.name);
    if (!member || !member->is_public || !member->is_method || member->is_static ||
        member->receiver!=XR_NATIVE_RECEIVER_READ || member->operation==XR_NATIVE_OPERATION_NONE ||
        member->parameter_count || call->type_arg_count || call->default_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"scalar method requires its exact admitted ordinary declaration");
    bool text=member->operation==XR_NATIVE_OPERATION_FLOAT_TO_STRING ||
        member->operation==XR_NATIVE_OPERATION_BOOL_TO_STRING || member->operation==XR_NATIVE_OPERATION_RUNE_TO_STRING;
    if (!source_primitive_member_reference(ctx,call->callee,native,member)) return false;
    uint32_t supplied;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.supplied=&supplied,.diagnostic="scalar method requires its exact admitted ordinary declaration",.native_owner=native->id})) return false;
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
        uint32_t index=member->id-3u;
        if (receiver.type!=XR_XIR_RUNE || native->id!=XR_NATIVE_DECLARATION_RUNE ||
            index>=sizeof(predicates)/sizeof(predicates[0]) || predicates[index].operation!=member->operation ||
            member->result!=XR_NATIVE_TERM_BOOL || member->allocation!=XR_NATIVE_ALLOCATION_NO_HEAP ||
            member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED || strcmp(member->failures,"none"))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Rune predicate requires its exact ordinary declaration");
        return source_recipe_record(ctx,(XrXirInstruction){predicates[index].op,XR_XIR_BOOL,
            {receiver.id,0},{0},0,{0}},value);
    }
    case XR_NATIVE_OPERATION_RUNE_TO_U32:
        return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_RUNE_TO_INTEGER,XR_XIR_U32,{receiver.id,0},{0},0,{0}},value);
    default: return source_fail(ctx,node,XR_XIR_BAD_TYPE,"scalar operation has no admitted recipe");
    }
}
static bool source_scalar_ground_result(SourceContext *ctx,AstNode *node,
    SourceExpectedType receiver,SourceExpectedType *output) {
    if (!receiver.present) {
        AstNode *object=node->as.call_expr.callee->as.member_access.object;
        while (object && object->type==AST_GROUPING) object=object->as.grouping;
        if (!object) return true;
        if (object->type==AST_LITERAL_TRUE || object->type==AST_LITERAL_FALSE)
            receiver=(SourceExpectedType){true,XR_XIR_BOOL,false,false};
        else if (object->type==AST_LITERAL_RUNE)
            receiver=(SourceExpectedType){true,XR_XIR_RUNE,false,false};
        else {
            SourceDecimal decimal;
            if (!source_direct_decimal(ctx,object,&decimal)) return false;
            if (!decimal.node) return true;
            XrHirLiteral recipe={0};
            SourceNumericRequest request={NULL,&decimal,{false,XR_XIR_UNIT,false,false},true};
            if (!source_hir_literal(ctx,object,&request,&recipe)) return false;
            receiver=(SourceExpectedType){true,recipe.type,false,false};
        }
    }
    uint32_t identity=source_scalar_identity(receiver.type);
    if (!identity) return true;
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(identity);
    if (!source_native_admit(ctx,native)) return false;
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,node->as.call_expr.callee->as.member_access.name);
    if (!member || member->operation==XR_NATIVE_OPERATION_NONE || member->is_static || !member->is_method) return true;
    XrXirType type;
    if (!source_primitive_query_type(ctx,member->result,&type)) return false;
    *output=(SourceExpectedType){true,type,false,false};return true;
}
