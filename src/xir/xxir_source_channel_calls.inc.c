/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_channel_calls.inc.c - Governed Channel construction and identity operations
 */
static bool source_channel_construct(SourceContext *ctx,AstNode *node,XrXirType element,
    AstNode *capacity,SourceValue *value) {
    if (source_native_type_shadowed(ctx,"Channel"))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"constructor does not bind the governed Channel declaration");
    const XrNativeTypeDeclaration *native=source_native_find(ctx,"Channel");
    if (!native || native->id!=XR_NATIVE_DECLARATION_CHANNEL)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel declaration authority is not admitted");
    SourceValue count={0}; XrXirType type=XR_XIR_UNIT;
    XrXirCallableParameter fields[2] = {0};
    if (!source_channel_declaration(ctx, XR_NATIVE_DECLARATION_CHANNEL, &ctx->channel_constructor) ||
        !source_endpoint_type(ctx, element, true, &fields[0].type) ||
        !source_endpoint_type(ctx, element, false, &fields[1].type) ||
        !source_hir_tuple_type(ctx, fields, 2, &type)) return false;
    if (capacity) {
        if (!source_plan_expression(ctx,capacity,(SourceExpectedType){true,XR_XIR_I64,false,false},&count)) return false;
    } else if (!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},&count)) return false;
    if (count.type!=XR_XIR_I64) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel capacity requires i64");
    return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_NEW,.type=type,.args={count.id,0}},value) &&
        source_query_target_token_reference(ctx,node,ctx->channel_constructor.declaration,XR_XIR_SOURCE_CALL);
}
static bool source_channel_constructor_element(SourceContext *ctx,XrTypeRef *ref,XrXirType *element) {
    if (ref && ref->kind==XR_TREF_NULL) { *element=XR_XIR_UNIT; return true; }
    return ref && source_type(ctx,ref,element);
}
static bool source_channel_context_element(SourceContext *ctx, SourceExpectedType expected, XrXirType *element) {
    const XrXirTypeNode *pair = expected.present ? xr_xir_type_node(&ctx->types, expected.type) : NULL;
    if (!pair || pair->kind != XR_XIR_TYPE_TUPLE || pair->parameter_count != 2 ||
        !xr_xir_type_is_sender(&ctx->types, pair->parameters[0].type) ||
        !xr_xir_type_is_receiver(&ctx->types, pair->parameters[1].type)) return false;
    *element = xr_xir_channel_element(&ctx->types, pair->parameters[0].type);
    return *element == xr_xir_channel_element(&ctx->types, pair->parameters[1].type);
}
static bool source_channel_context_construct(SourceContext *ctx,AstNode *node,
    SourceExpectedType expected,SourceValue *value) {
    XrXirType element;
    if (!source_channel_context_element(ctx, expected, &element))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires a contextual element type");
    return source_channel_construct(ctx,node,element,node->as.channel_new.buffer_size,value);
}
static bool source_channel_explicit_construct(SourceContext *ctx,AstNode *node,SourceValue *value) {
    NewExprNode *call=&node->as.new_expr;
    if (call->is_type_namespace || call->module_name || call->type_arg_count!=1 || !call->type_args ||
        call->arg_count<0 || call->arg_count>1 || (call->arg_count && !call->arguments) ||
        (call->arg_count && call->arg_accesses && call->arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires one element type and an optional ordinary capacity");
    XrXirType element=XR_XIR_UNIT;
    return source_channel_constructor_element(ctx,call->type_args[0],&element) &&
        source_channel_construct(ctx,node,element,call->arg_count ? call->arguments[0] : NULL,value);
}
static bool source_channel_inferred_construct(SourceContext *ctx,AstNode *node,
    SourceExpectedType expected,SourceValue *value) {
    CallExprNode *call=&node->as.call_expr;
    if (call->type_arg_count<0 || call->type_arg_count>1 || call->default_arg_count || call->arg_count<0 || call->arg_count>1 ||
        (call->arg_count && !call->arguments) || (call->arg_count && call->arg_accesses && call->arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires an optional ordinary capacity and a known element type");
    XrXirType element=XR_XIR_UNIT;
    if (call->type_arg_count) {
        if (!call->type_args || !source_channel_constructor_element(ctx,call->type_args[0],&element)) return false;
    } else {
        if (!source_channel_context_element(ctx, expected, &element))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires an explicit or contextual element type");
    }
    return source_channel_construct(ctx,node,element,call->arg_count ? call->arguments[0] : NULL,value);
}
static bool source_channel_recv_type(SourceContext *ctx,XrXirType element,XrXirType *type) {
    SourceName *symbol=source_prelude_name(ctx,"Recv");
    if (!symbol || symbol->kind!=SOURCE_NOMINAL ||
        ctx->nominals.declarations[symbol->index].native.native_id!=XR_NATIVE_DECLARATION_RECV)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Channel result requires the governed Recv declaration");
    XrXirType *argument=source_alloc(ctx,1,sizeof(*argument));if (!argument) return false;*argument=element;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
        .nominal={symbol->index,argument,1,NULL,0}},type);
}
static bool source_channel_send_type(SourceContext *ctx,XrXirType *type) {
    SourceName *symbol=source_prelude_name(ctx,"SendResult");
    if (!symbol || symbol->kind!=SOURCE_NOMINAL ||
        ctx->nominals.declarations[symbol->index].native.native_id!=XR_NATIVE_DECLARATION_SEND_RESULT)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Channel result requires the governed SendResult declaration");
    *type=symbol->type;return true;
}
static XrXirSourceType source_channel_schema_type(SourceContext *ctx, uint32_t parent, XrNativeTypeTerm term) {
    XrXirType type=XR_XIR_UNIT;
    if (term==XR_NATIVE_TERM_ELEMENT)
        return (XrXirSourceType){(XrXirType)XR_XIR_TYPE_PARAMETER_BASE,parent,true};
    if (term==XR_NATIVE_TERM_RECV_ELEMENT) {
        if (!source_channel_recv_type(ctx,(XrXirType)XR_XIR_TYPE_PARAMETER_BASE,&type)) return (XrXirSourceType){0};
        return (XrXirSourceType){type,parent,true};
    }
    if (term==XR_NATIVE_TERM_SEND_RESULT) {
        if (!source_channel_send_type(ctx,&type)) return (XrXirSourceType){0};
        return (XrXirSourceType){type,0,true};
    }
    type=term==XR_NATIVE_TERM_I64 ? XR_XIR_I64 : term==XR_NATIVE_TERM_BOOL ? XR_XIR_BOOL : XR_XIR_UNIT;
    return (XrXirSourceType){type,0,term==XR_NATIVE_TERM_I64 || term==XR_NATIVE_TERM_BOOL || term==XR_NATIVE_TERM_UNIT};
}
static bool source_channel_member_reference(SourceContext *ctx,AstNode *node, XrXirType type,
    const XrNativeMemberDeclaration *member) {
    SourceChannelDeclaration *owner = xr_xir_type_is_sender(&ctx->types, type) ? &ctx->sender : &ctx->receiver;
    if (!member->id || member->id>sizeof(owner->members)/sizeof(owner->members[0]) || member->parameter_count>2 || (member->parameter_count && !member->parameters))
        return source_fail(ctx,node,XR_XIR_BAD_STRUCTURE,"Channel identity member shape is invalid");
    uint32_t index=member->id-1;
    if (!owner->members[index]) {
        SourceName symbol={0};symbol.name=source_owned_text(ctx,member->name);
        if (!symbol.name || !source_query_declare(ctx,&symbol,XR_XIR_SOURCE_MEMBER,owner->declaration,
            (XrXirSourceRange){owner->module,(int)member->line,(int)member->column,
                (int)member->line,(int)member->column+(int)source_text_size(ctx,member->name)})) return false;
        owner->members[index]=symbol.declaration;
        XrXirSourceType *parameters=member->parameter_count ? source_alloc(ctx,member->parameter_count,sizeof(*parameters)) : NULL;
        if (member->parameter_count && !parameters) return false;
        for (uint32_t p=0;p<member->parameter_count;++p) {
            parameters[p]=source_channel_schema_type(ctx,owner->declaration,member->parameters[p].type);
            if (!parameters[p].known) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel parameter schema is not admitted");
        }
        XrXirSourceType result=source_channel_schema_type(ctx,owner->declaration,member->result);
        if (!result.known) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel result schema is not admitted");
        XrXirSourceDeclaration *record=(XrXirSourceDeclaration *)&ctx->query.declarations[symbol.declaration-1];
        record->native_identity=member->id;record->signature=source_owned_text(ctx,member->signature);
        if (!record->signature) return false;
        record->exported=true;record->generic_parent=owner->declaration;record->generic_parent_count=1;
        record->parameters=parameters;record->parameter_count=member->parameter_count;record->type=result;
    }
    return source_query_target_token_reference(ctx,node,owner->members[index],
        member->is_method ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ);
}
#include "xxir_source_channel_blocking.inc.c"
#include "xxir_source_channel_timed.inc.c"
static bool source_channel_try_call(SourceContext *ctx,AstNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value) {
    CallExprNode *call=&node->as.call_expr;bool send=member->operation==XR_NATIVE_OPERATION_CHANNEL_TRY_SEND;
    if (!member->lowered || !member->is_public || !member->is_method || member->is_static ||
        call->arg_count!=(send ? 1 : 0) || call->type_arg_count || call->default_arg_count ||
        (send && (!call->arguments || (call->arg_accesses && call->arg_accesses[0]!=XR_CALL_ARG_PLAIN))))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel operation requires its exact ordinary value arguments");
    XrXirType element=xr_xir_channel_element(&ctx->types,receiver.type),result=XR_XIR_UNIT;
    if (!(send ? source_channel_send_type(ctx,&result) : source_channel_recv_type(ctx,element,&result))) return false;
    if (!send) return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_TRY_RECV,.type=result,.args={receiver.id,0}},value) &&
        source_channel_member_reference(ctx,node,receiver.type,member);
    SourceValue operands[2]={receiver};
    if (!source_plan_expression(ctx,call->arguments[0],(SourceExpectedType){true,element,false,false},&operands[1])) return false;
    if (operands[1].type!=element) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel message differs from its declared element type");
    return source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_TRY_SEND,.type=result},
        operands,element==XR_XIR_UNIT ? 1u : 2u,value) && source_channel_member_reference(ctx,node,receiver.type,member);
}
static bool source_channel_member(SourceContext *ctx,AstNode *node,SourceValue receiver,
    bool method,SourceValue *value) {
    bool sender = xr_xir_type_is_sender(&ctx->types, receiver.type);
    XrNativeDeclarationId id = sender ? XR_NATIVE_DECLARATION_SENDER : XR_NATIVE_DECLARATION_RECEIVER;
    if (!source_channel_declaration(ctx, id, sender ? &ctx->sender : &ctx->receiver)) return false;
    const char *name=method ? node->as.call_expr.callee->as.member_access.name : node->as.member_access.name;
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(id);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,name);
    if (!member) {
        XrNativeDeclarationId other = sender ? XR_NATIVE_DECLARATION_RECEIVER : XR_NATIVE_DECLARATION_SENDER;
        if (source_native_member(ctx, xr_native_declaration_by_id(other), name))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE, sender ?
                "receiving requires a Receiver endpoint" : "sending requires a Sender endpoint");
        return source_fail(ctx,node,XR_XIR_BAD_TYPE, sender ? "unknown Sender member" : "unknown Receiver member");
    }
    if (member->is_method != method)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE, member->is_method ?
            "channel endpoint method must be called with parentheses" :
            "channel endpoint property cannot be called as a method");
    if (method && (member->operation==XR_NATIVE_OPERATION_CHANNEL_TRY_SEND || member->operation==XR_NATIVE_OPERATION_CHANNEL_TRY_RECV))
        return source_channel_try_call(ctx,node,receiver,member,value);
    if (method && (member->operation==XR_NATIVE_OPERATION_CHANNEL_SEND_TIMEOUT ||
        member->operation==XR_NATIVE_OPERATION_CHANNEL_RECV_TIMEOUT)) return source_channel_timed_call(ctx,node,receiver,member,value);
    if (method && (member->operation==XR_NATIVE_OPERATION_CHANNEL_SEND || member->operation==XR_NATIVE_OPERATION_CHANNEL_RECV ||
        member->operation==XR_NATIVE_OPERATION_CHANNEL_RECV_OR)) return source_channel_blocking_call(ctx,node,receiver,member,value);
    XrXirOp operation=XR_XIR_INVALID;XrXirType type=XR_XIR_UNIT;
    if (member->operation==XR_NATIVE_OPERATION_CHANNEL_CAPACITY) { operation=XR_XIR_CHANNEL_CAPACITY;type=XR_XIR_I64; }
    else if (member->operation==XR_NATIVE_OPERATION_CHANNEL_IS_CLOSED) { operation=XR_XIR_CHANNEL_IS_CLOSED;type=XR_XIR_BOOL; }
    else if (member->operation==XR_NATIVE_OPERATION_CHANNEL_CLOSE) operation=XR_XIR_CHANNEL_CLOSE;
    if (!member->lowered || !member->is_public || member->is_static || operation==XR_XIR_INVALID)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel member has no admitted operation contract");
    if (method && (node->as.call_expr.arg_count || node->as.call_expr.type_arg_count || node->as.call_expr.default_arg_count))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"channel endpoint method accepts no arguments");
    return source_recipe_record(ctx,(XrXirInstruction){.op=operation,.type=type,.args={receiver.id,0}},value) &&
        source_channel_member_reference(ctx,node,receiver.type,member);
}
static bool source_stream_argument_plain(const CallExprNode *call, int index) {
    return !call->arg_accesses || call->arg_accesses[index] == XR_CALL_ARG_PLAIN;
}
static AstNode *source_stream_ungrouped(AstNode *node) {
    while (node && node->type == AST_GROUPING) node = node->as.grouping;
    return node;
}
/* produce(capacity, source) moves an Iterator into a pump task. Its source
 * must be a direct call of a generator function: the Iterator it makes is
 * fresh and unstarted, and nothing else can own it, which is what makes it
 * Sendable. Its elements are i64. */
static bool source_channel_produce(SourceContext *ctx, AstNode *node, SourceValue *value) {
    CallExprNode *call = &node->as.call_expr;
    if (call->type_arg_count || call->arg_count != 2 || !call->arguments ||
        !source_stream_argument_plain(call, 0) || !source_stream_argument_plain(call, 1))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "produce takes a capacity and a generator call");
    SourceValue capacity = {0}, iterator = {0};
    if (!source_plan_expression(ctx, call->arguments[0], (SourceExpectedType){true, XR_XIR_I64, false, false},
        &capacity)) return false;
    if (capacity.type != XR_XIR_I64)
        return source_fail(ctx, call->arguments[0], XR_XIR_BAD_TYPE, "produce capacity requires i64");
    AstNode *source = source_stream_ungrouped(call->arguments[1]);
    if (!source || source->type != AST_CALL_EXPR)
        return source_fail(ctx, call->arguments[1], XR_XIR_BAD_TYPE,
            "produce requires a direct call of a generator function as its source");
    ctx->fresh_iterator = 0;
    if (!source_plan_expression(ctx, call->arguments[1], (SourceExpectedType){false, XR_XIR_UNIT, false, false},
        &iterator)) return false;
    if (!ctx->fresh_iterator || iterator.id != ctx->fresh_iterator - 1u)
        return source_fail(ctx, call->arguments[1], XR_XIR_BAD_TYPE,
            "produce requires a direct call of a generator function as its source");
    if (xr_xir_iterator_element(&ctx->types, iterator.type) != XR_XIR_I64)
        return source_fail(ctx, call->arguments[1], XR_XIR_BAD_TYPE, "produce streams i64 elements");
    XrXirType receiver = XR_XIR_UNIT;
    return source_endpoint_type(ctx, XR_XIR_I64, false, &receiver) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CHANNEL_PRODUCE, .type=receiver,
            .args={capacity.id, iterator.id}}, value);
}
/* merge([a, b, ...]) forwards every source receiver into one stream. The
 * sources are listed in place, so the stream knows each of them. */
static bool source_channel_merge(SourceContext *ctx, AstNode *node, SourceValue *value) {
    CallExprNode *call = &node->as.call_expr;
    if (call->type_arg_count || call->arg_count != 1 || !call->arguments || !source_stream_argument_plain(call, 0))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "merge takes one list of receivers");
    AstNode *list = source_stream_ungrouped(call->arguments[0]);
    const ArrayLiteralNode *literal = list && list->type == AST_ARRAY_LITERAL ? &list->as.array_literal : NULL;
    if (!literal || literal->is_repeat || literal->count < 1 || literal->count > 65536 || !literal->elements)
        return source_fail(ctx, call->arguments[0], XR_XIR_BAD_TYPE, "merge requires a list literal of receivers");
    uint32_t count = (uint32_t)literal->count;
    XrXirType receiver = XR_XIR_UNIT;
    if (!source_endpoint_type(ctx, XR_XIR_I64, false, &receiver)) return false;
    SourceValue *sources = source_alloc(ctx, count, sizeof(*sources));
    if (!sources) return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_plan_expression(ctx, literal->elements[i], (SourceExpectedType){true, receiver, false, false},
            &sources[i])) return false;
        if (sources[i].type != receiver)
            return source_fail(ctx, literal->elements[i], XR_XIR_BAD_TYPE, "merge sources must be Receiver<i64>");
    }
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_CHANNEL_MERGE, .type=receiver}, sources, count,
        value);
}
