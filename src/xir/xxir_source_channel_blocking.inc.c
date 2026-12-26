/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_channel_blocking.inc.c - Owned blocking Channel results
 */
static bool source_channel_blocking_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    bool send=member->operation==XR_NATIVE_OPERATION_CHANNEL_SEND,receive=member->operation==XR_NATIVE_OPERATION_CHANNEL_RECV;
    if (!member->is_public || !member->is_method || member->is_static ||
        call.arg_count!=(receive ? 0 : 1) || call.type_arg_count ||
        (!receive && (!call.arguments || !(send ? source_channel_message_access(&call) :
            !call.arg_accesses || call.arg_accesses[0]==XR_CALL_ARG_PLAIN))))
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"E0355: this channel method does not take these arguments");
    XrXirType element=xr_xir_channel_element(&ctx->types,receiver.type),result=element;
    if ((send || receive) && !source_channel_result_type(ctx,send ? XR_NATIVE_DECLARATION_SEND_RESULT :
        XR_NATIVE_DECLARATION_RECV,element,&result)) return false;
    SourceValue operands[2]={receiver};
    if (!receive) {
        if (send ? !source_channel_message(ctx,call.arguments[0],element,&operands[1]) :
            !source_expression(ctx,call.arguments[0],(SourceExpectedType){true,element,false},&operands[1])) return false;
        if (operands[1].type!=element) return source_fail(ctx,node,XR_XIR_BAD_TYPE,"Channel argument differs from its declared element type");
    }
    XrXirInstruction op={.op=send ? XR_XIR_CHANNEL_SEND : receive ? XR_XIR_CHANNEL_RECV : XR_XIR_CHANNEL_RECV_OR,.type=result};
    bool recorded;
    if (receive) { op.args[0]=receiver.id;recorded=source_recipe_record(ctx,op,value); }
    else recorded=source_recipe_group(ctx,op,operands,element==XR_XIR_UNIT ? 1u : 2u,value);
    return recorded && source_channel_member_reference(ctx,node,receiver.type,member);
}
