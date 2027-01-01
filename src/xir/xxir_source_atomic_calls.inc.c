/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_atomic_calls.inc.c - Governed Atomic construction and member calls
 *
 * KEY CONCEPT:
 *   Declaration authority and definition-context proof precede operation recipes.
 */
static bool source_atomic_prove(SourceContext *ctx, SourceNode *node, XrXirType element, uint32_t marker) {
    XrXirDeclarations declarations;XrXirModule module=source_module_view(ctx,&declarations);
    XrXirStatus status=xr_xir_compile_type_constraints(&ctx->compile,&module,ctx->function,
        element,(XrXirConstraint){.markers=marker});
    if (status==XR_XIR_OK) status=xr_xir_compile_type_access(&ctx->compile,&module,ctx->function,element);
    return status==XR_XIR_OK || source_fail(ctx,node,status,"Atomic operation requires its definition-context constraint");
}
static bool source_atomic_construct(SourceContext *ctx,SourceNode *node,SourceNode *input,
    SourceExpectedType expected,SourceValue *value) {
    if (!input || source_native_type_shadowed(ctx,"Atomic"))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this name does not stand for the built-in Atomic here");
    const XrNativeTypeDeclaration *native=source_native_find(ctx,"Atomic");
    if (!native || native->id!=XR_NATIVE_DECLARATION_ATOMIC)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Atomic declaration authority is not admitted");
    SourceValue initial={0};XrXirType type=XR_XIR_UNIT;
    if (!source_expression(ctx,input,expected,&initial) ||
        (expected.present && initial.type!=expected.type)) return false;
    if (!source_atomic_prove(ctx,node,initial.type,XR_XIR_CONSTRAINT_ATOMIC_VALUE) ||
        !source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_ATOMIC,.element=initial.type},&type)) return false;
    return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_ATOMIC_NEW,.type=type,.args={initial.id,0}},value);
}
static bool source_atomic_inferred_construct(SourceContext *ctx,SourceNode *node,
    SourceExpectedType context,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count<0 || call.type_arg_count>1 || call.arg_count!=1 || !call.arguments ||
        (call.arg_accesses && call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Atomic construction requires one ordinary initial value");
    SourceExpectedType expected={false,XR_XIR_UNIT, false};
    if (call.type_arg_count) {
        if (!call.type_args || !source_type(ctx,call.type_args[0],&expected.type)) return false;
        expected.present=true;
    } else if (context.present && xr_xir_type_is_atomic(&ctx->types,context.type))
        expected=(SourceExpectedType){true,xr_xir_atomic_element(&ctx->types,context.type), false};
    return source_atomic_construct(ctx,node,call.arguments[0],expected,value);
}
static bool source_atomic_explicit_construct(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceNewExprForm call = source_new_expr_form(ctx, node);
    if (call.is_type_namespace || call.module_name || call.type_arg_count!=1 || !call.type_args ||
        call.arg_count!=1 || !call.arguments || (call.arg_accesses && call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Atomic<T> construction requires one element type and initial value");
    XrXirType element=XR_XIR_UNIT;
    return source_type(ctx,call.type_args[0],&element) &&
        source_atomic_construct(ctx,node,call.arguments[0],(SourceExpectedType){true,element, false},value);
}
static XrXirOp source_atomic_operation(XrNativeOperation operation) {
    switch (operation) {
    case XR_NATIVE_OPERATION_ATOMIC_LOAD:return XR_XIR_ATOMIC_LOAD;
    case XR_NATIVE_OPERATION_ATOMIC_STORE:return XR_XIR_ATOMIC_STORE;
    case XR_NATIVE_OPERATION_ATOMIC_ADD:return XR_XIR_ATOMIC_ADD;
    case XR_NATIVE_OPERATION_ATOMIC_SUB:return XR_XIR_ATOMIC_SUB;
    case XR_NATIVE_OPERATION_ATOMIC_FETCH_ADD:return XR_XIR_ATOMIC_FETCH_ADD;
    case XR_NATIVE_OPERATION_ATOMIC_FETCH_SUB:return XR_XIR_ATOMIC_FETCH_SUB;
    case XR_NATIVE_OPERATION_ATOMIC_SWAP:return XR_XIR_ATOMIC_SWAP;
    case XR_NATIVE_OPERATION_ATOMIC_COMPARE_EXCHANGE:return XR_XIR_ATOMIC_COMPARE_EXCHANGE;
    case XR_NATIVE_OPERATION_ATOMIC_TOGGLE:return XR_XIR_ATOMIC_TOGGLE;
    case XR_NATIVE_OPERATION_ATOMIC_TO_STRING:return XR_XIR_ATOMIC_TO_STRING;
    default:return XR_XIR_INVALID;
    }
}
static bool source_atomic_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_ATOMIC);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,source_member_access_form(ctx, call.callee).name);
    XrXirOp operation=member ? source_atomic_operation(member->operation) : XR_XIR_INVALID;
    if (!member || !member->is_public || operation==XR_XIR_INVALID)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0380: an Atomic has no such member");
    uint32_t required=xr_xir_atomic_required_operands(operation)-1;
    uint32_t maximum=operation==XR_XIR_ATOMIC_TO_STRING ? required : required+1;
    if (call.arg_count<0 || (uint32_t)call.arg_count<required || (uint32_t)call.arg_count>maximum ||
        call.type_arg_count || (call.arg_count && !call.arguments))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Atomic method requires its declared value operands and optional ordering");
    XrXirType element=xr_xir_atomic_element(&ctx->types,receiver.type);
    uint32_t marker=operation==XR_XIR_ATOMIC_TOGGLE ? XR_XIR_CONSTRAINT_ATOMIC_BOOLEAN :
        operation>=XR_XIR_ATOMIC_ADD && operation<=XR_XIR_ATOMIC_FETCH_SUB ? XR_XIR_CONSTRAINT_ATOMIC_NUMBER : XR_XIR_CONSTRAINT_ATOMIC_VALUE;
    if (!source_atomic_prove(ctx,node,element,marker)) return false;
    SourceValue operands[4]={receiver};
    for (uint32_t p=0;p<(uint32_t)call.arg_count;++p) {
        if (call.arg_accesses && call.arg_accesses[p]!=XR_CALL_ARG_PLAIN)
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Atomic method operands are ordinary values");
        if (p<required) {
            if (!source_expression(ctx,call.arguments[p],(SourceExpectedType){true,element, false},&operands[p+1])) return false;
            if (operands[p+1].type!=element) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0352: the value has another type than the Atomic");
        } else {
            XrXirType expected=XR_XIR_UNIT;
            if (!source_ordering_type(ctx,&expected) || !source_nullable_type(ctx,expected,&expected) ||
                !source_expression(ctx,call.arguments[p],(SourceExpectedType){true,expected, false},&operands[p+1])) return false;
            XrXirType ordering=operands[p+1].type;
            if (!xr_xir_type_is_nullable(&ctx->types,ordering) ||
                !xr_xir_nominal_native_ordering(&ctx->types,xr_xir_nullable_element(&ctx->types,ordering)))
                return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Atomic ordering requires the governed Nullable<Ordering> declaration");
        }
    }
    XrXirType result=element;
    if (!xr_native_shape_is(member->result,XR_NATIVE_SHAPE_PARAMETER) && operation!=XR_XIR_ATOMIC_COMPARE_EXCHANGE &&
        !source_native_shape_type(ctx,member->result,&result)) return false;
    if (operation==XR_XIR_ATOMIC_COMPARE_EXCHANGE) {
        XrXirCallableParameter *fields=source_alloc(ctx,2,sizeof(*fields));if (!fields) return false;
        fields[0]=(XrXirCallableParameter){element,0,0};fields[1]=(XrXirCallableParameter){XR_XIR_BOOL,0,0};
        if (!source_hir_tuple_type(ctx,fields,2,&result)) return false;
    }
    return source_recipe_group(ctx,(XrXirInstruction){.op=operation,.type=result},operands,(uint32_t)call.arg_count+1,value);
}
