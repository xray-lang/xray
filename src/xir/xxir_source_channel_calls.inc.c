/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_channel_calls.inc.c - Governed Channel construction and identity operations
 */
static bool source_channel_construct(SourceContext *ctx,SourceNode *node,XrXirType element,
    SourceNode *capacity,SourceValue *value) {
    if (source_native_type_shadowed(ctx,"Channel"))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"this name does not stand for the built-in Channel here");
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
        if (!source_expression(ctx,capacity,(SourceExpectedType){true,XR_XIR_I64,false},&count)) return false;
    } else if (!source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CONST_INT,.type=XR_XIR_I64},&count)) return false;
    if (count.type!=XR_XIR_I64) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel capacity requires i64");
    return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_NEW,.type=type,.args={count.id,0}},value) &&
        source_query_target_token_reference(ctx,node,ctx->channel_constructor.declaration,XR_XIR_SOURCE_CALL);
}
static bool source_channel_constructor_element(SourceContext *ctx,SourceTypeRef *ref,XrXirType *element) {
    if (ref && source_type_kind(ref) == XR_HIR_SYNTAX_NULL) { *element=XR_XIR_UNIT; return true; }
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
static bool source_channel_context_construct(SourceContext *ctx,SourceNode *node,
    SourceExpectedType expected,SourceValue *value) {
    XrXirType element;
    if (!source_channel_context_element(ctx, expected, &element))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0365: the element type of this Channel is not known here: write Channel<T>(...)");
    return source_channel_construct(ctx,node,element,source_only(ctx, node),value);
}
static bool source_channel_explicit_construct(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    SourceNewExprForm call = source_new_expr_form(ctx, node);
    if (call.is_type_namespace || call.module_name || call.type_arg_count!=1 || !call.type_args ||
        call.arg_count<0 || call.arg_count>1 || (call.arg_count && !call.arguments) ||
        (call.arg_count && call.arg_accesses && call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires one element type and an optional ordinary capacity");
    XrXirType element=XR_XIR_UNIT;
    return source_channel_constructor_element(ctx,call.type_args[0],&element) &&
        (!call.arg_count || source_argument_name(ctx,node,call.arg_labels,0,"capacity")) &&
        source_channel_construct(ctx,node,element,call.arg_count ? call.arguments[0] : NULL,value);
}
static bool source_channel_inferred_construct(SourceContext *ctx,SourceNode *node,
    SourceExpectedType expected,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count<0 || call.type_arg_count>1 || call.arg_count<0 || call.arg_count>1 ||
        (call.arg_count && !call.arguments) || (call.arg_count && call.arg_accesses && call.arg_accesses[0]!=XR_CALL_ARG_PLAIN))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires an optional ordinary capacity and a known element type");
    XrXirType element=XR_XIR_UNIT;
    if (call.type_arg_count) {
        if (!call.type_args || !source_channel_constructor_element(ctx,call.type_args[0],&element)) return false;
    } else {
        if (!source_channel_context_element(ctx, expected, &element))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel construction requires an explicit or contextual element type");
    }
    return (!call.arg_count || source_argument_name(ctx,node,call.arg_labels,0,"capacity")) &&
        source_channel_construct(ctx,node,element,call.arg_count ? call.arguments[0] : NULL,value);
}
/* The type of the answer DECLARATION to an operation on messages of ELEMENT. */
static bool source_channel_result_type(SourceContext *ctx,XrNativeDeclarationId declaration,XrXirType element,
    XrXirType *type) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(declaration);
    SourceName *symbol=native ? source_prelude_name(ctx,native->name) : NULL;
    if (!symbol || symbol->kind!=SOURCE_NOMINAL ||
        ctx->nominals.declarations[symbol->index].native.native_id!=(uint32_t)declaration)
        return source_fail(ctx,NULL,XR_XIR_BAD_TYPE,"Channel result requires its governed declaration");
    XrXirType *argument=source_alloc(ctx,1,sizeof(*argument));if (!argument) return false;*argument=element;
    return source_intern_type(ctx,(XrXirTypeNode){.kind=XR_XIR_TYPE_NOMINAL,
        .nominal={symbol->index,argument,1,NULL,0}},type);
}
static bool source_channel_member_reference(SourceContext *ctx,SourceNode *node, XrXirType type,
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
            if (!source_native_shape(ctx,owner->declaration,member->parameters[p].type,&parameters[p])) return false;
        }
        XrXirSourceType result;
        if (!source_native_shape(ctx,owner->declaration,member->result,&result)) return false;
        XrXirSourceDeclaration *record=(XrXirSourceDeclaration *)&ctx->query.declarations[symbol.declaration-1];
        record->native_identity=member->id;record->signature=source_owned_text(ctx,member->signature);
        if (!record->signature) return false;
        record->exported=true;record->generic_parent=owner->declaration;record->generic_parent_count=1;
        record->parameters=parameters;record->parameter_count=member->parameter_count;record->type=result;
    }
    return source_query_target_token_reference(ctx,node,owner->members[index],
        member->is_method ? XR_XIR_SOURCE_CALL : XR_XIR_SOURCE_READ);
}
/* A send takes its message over, so the message may be moved into it. */
static bool source_channel_message_access(const SourceCallExprForm *call) {
    return !call->arg_accesses || call->arg_accesses[0]==XR_CALL_ARG_PLAIN || call->arg_accesses[0]==XR_CALL_ARG_MOVE;
}
static bool source_channel_message(SourceContext *ctx,SourceNode *message,XrXirType element,SourceValue *value) {
    return source_expression(ctx,message,(SourceExpectedType){true,element,false},value) &&
        source_handed_over(ctx,message,element);
}
#include "xxir_source_channel_blocking.inc.c"
#include "xxir_source_channel_timed.inc.c"
static bool source_channel_try_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);bool send=member->operation==XR_NATIVE_OPERATION_CHANNEL_TRY_SEND;
    if (!member->is_public || !member->is_method || member->is_static ||
        call.arg_count!=(send ? 1 : 0) || call.type_arg_count ||
        (send && (!call.arguments || !source_channel_message_access(&call))))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0355: this channel method does not take these arguments");
    XrXirType element=xr_xir_channel_element(&ctx->types,receiver.type),result=XR_XIR_UNIT;
    if (!source_channel_result_type(ctx,send ? XR_NATIVE_DECLARATION_TRY_SEND_RESULT : XR_NATIVE_DECLARATION_RECV,
        element,&result)) return false;
    if (!send) return source_recipe_record(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_TRY_RECV,.type=result,.args={receiver.id,0}},value) &&
        source_channel_member_reference(ctx,node,receiver.type,member);
    SourceValue operands[2]={receiver};
    if (!source_channel_message(ctx,call.arguments[0],element,&operands[1])) return false;
    if (operands[1].type!=element) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel message differs from its declared element type");
    return source_recipe_group(ctx,(XrXirInstruction){.op=XR_XIR_CHANNEL_TRY_SEND,.type=result},
        operands,element==XR_XIR_UNIT ? 1u : 2u,value) && source_channel_member_reference(ctx,node,receiver.type,member);
}
static bool source_channel_member(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    bool method,SourceValue *value) {
    bool sender = xr_xir_type_is_sender(&ctx->types, receiver.type);
    XrNativeDeclarationId id = sender ? XR_NATIVE_DECLARATION_SENDER : XR_NATIVE_DECLARATION_RECEIVER;
    if (!source_channel_declaration(ctx, id, sender ? &ctx->sender : &ctx->receiver)) return false;
    const char *name=method ? source_member_access_form(ctx, source_call_expr_form(ctx, node).callee).name : source_member_access_form(ctx, node).name;
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(id);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,name);
    if (!member) {
        XrNativeDeclarationId other = sender ? XR_NATIVE_DECLARATION_RECEIVER : XR_NATIVE_DECLARATION_SENDER;
        if (source_native_member(ctx, xr_native_declaration_by_id(other), name))
            return source_fail(ctx,node,XR_XIR_BAD_TYPE, sender ?
                "only a Receiver can be received from" : "only a Sender can be sent to");
        return source_fail(ctx,node,XR_XIR_BAD_TYPE, sender ? "E0380: a Sender has no such member" : "E0380: a Receiver has no such member");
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
    if (!member->is_public || member->is_static || operation==XR_XIR_INVALID)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0380: a channel has no such member");
    if (method && (source_call_expr_form(ctx, node).arg_count || source_call_expr_form(ctx, node).type_arg_count))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"channel endpoint method accepts no arguments");
    return source_recipe_record(ctx,(XrXirInstruction){.op=operation,.type=type,.args={receiver.id,0}},value) &&
        source_channel_member_reference(ctx,node,receiver.type,member);
}
static bool source_stream_argument_plain(const SourceCallExprForm *call, int index) {
    return !call->arg_accesses || call->arg_accesses[index] == XR_CALL_ARG_PLAIN;
}
/* produce(capacity, source) moves an Iterator into a pump task. Its source
 * must be a direct call of a generator function: the Iterator it makes is
 * fresh and unstarted, and nothing else can own it. What the call hands to the
 * generator must be Sendable, as the arguments of a task must. */
static bool source_channel_produce(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count || call.arg_count != 2 || !call.arguments ||
        !source_stream_argument_plain(&call, 0) || !source_stream_argument_plain(&call, 1))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "produce takes a capacity and a generator call");
    SourceValue capacity = {0}, iterator = {0};
    if (!source_expression(ctx, call.arguments[0], (SourceExpectedType){true, XR_XIR_I64, false},
        &capacity)) return false;
    if (capacity.type != XR_XIR_I64)
        return source_fail(ctx, call.arguments[0], XR_XIR_BAD_TYPE, "produce capacity requires i64");
    SourceNode *source = call.arguments[1];
    if (!source || !source_is_call(ctx, source))
        return source_fail(ctx, call.arguments[1], XR_XIR_BAD_TYPE,
            "produce requires a direct call of a generator function as its source");
    ctx->fresh_iterator = 0;
    if (!source_expression(ctx, call.arguments[1], (SourceExpectedType){false, XR_XIR_UNIT, false},
        &iterator)) return false;
    if (!ctx->fresh_iterator || iterator.id != ctx->fresh_iterator - 1u)
        return source_fail(ctx, call.arguments[1], XR_XIR_BAD_TYPE,
            "produce requires a direct call of a generator function as its source");
    const XrXirTypeNode made = *xr_xir_type_node(&ctx->types, iterator.type);
    if (made.result != XR_XIR_NEVER)
        return source_fail(ctx, call.arguments[1], XR_XIR_BAD_TYPE,
            "the generator of produce cannot throw; handle its errors inside it");
    const XrXirInstruction maker = ctx->bodies[ctx->function].recipes[
        iterator.id - ctx->functions[ctx->function].parameter_count].instruction;
    if ((maker.op == XR_XIR_CALL || maker.op == XR_XIR_GENERATOR_NEW) &&
        !source_captures_share(ctx, call.arguments[1], (uint32_t)maker.immediate, "the task of `produce`", false)) return false;
    XrXirType receiver = XR_XIR_UNIT;
    return source_endpoint_type(ctx, made.element, false, &receiver) &&
        source_recipe_record(ctx, (XrXirInstruction){.op=XR_XIR_CHANNEL_PRODUCE, .type=receiver,
            .args={capacity.id, iterator.id}}, value);
}
/* merge([a, b, ...]) forwards every source receiver into one stream of the
 * same type. The sources are listed in place, so the stream knows each of
 * them. */
static bool source_channel_merge(SourceContext *ctx, SourceNode *node, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    if (call.type_arg_count || call.arg_count != 1 || !call.arguments || !source_stream_argument_plain(&call, 0))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "merge takes one list of receivers");
    SourceNode *list = call.arguments[0];
    SourceArrayLiteralForm written = {0}, *literal = NULL;
    if (list && source_is_array(list)) { written = source_array_literal_form(ctx, list); literal = &written; }
    if (!literal || literal->is_repeat || literal->count < 1 || literal->count > 65536 || !literal->elements)
        return source_fail(ctx, call.arguments[0], XR_XIR_BAD_TYPE, "merge requires a list literal of receivers");
    uint32_t count = (uint32_t)literal->count;
    XrXirType receiver = XR_XIR_UNIT;
    SourceValue *sources = source_alloc(ctx, count, sizeof(*sources));
    if (!sources) return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (!source_expression(ctx, literal->elements[i], (SourceExpectedType){i != 0, receiver, false},
            &sources[i])) return false;
        if (!i) receiver = sources[i].type;
        if (sources[i].type != receiver || !xr_xir_type_is_receiver(&ctx->types, receiver))
            return source_fail(ctx, literal->elements[i], XR_XIR_BAD_TYPE, "merge takes receivers of one element type");
    }
    return source_recipe_group(ctx, (XrXirInstruction){.op=XR_XIR_CHANNEL_MERGE, .type=receiver}, sources, count,
        value);
}
