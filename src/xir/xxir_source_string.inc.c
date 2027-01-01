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

static bool source_string_bytes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    const XrNativeMemberDeclaration *member,SourceValue *value);
static bool source_string_copy_bytes_call(SourceContext *ctx,SourceNode *node,SourceValue receiver,
    SourceValue *value);
static bool source_string_static_receiver(SourceContext *ctx,SourceNode *callee) {
    SourceNode *object=source_member_access_form(ctx, callee).object;
    return object && source_is_name(object) &&
        source_text_same(ctx,callee,source_variable_form(ctx, object).name,"string") &&
        !source_native_type_shadowed(ctx,"string");
}
static bool source_string_from_rune_call(SourceContext *ctx,SourceNode *node,SourceValue *value) {
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    if (!source_native_admit(ctx,native)) return false;
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeMemberDeclaration *member=source_native_member(ctx,native,source_member_access_form(ctx, call.callee).name);
    if (!member || member->operation!=XR_NATIVE_OPERATION_STRING_FROM_RUNE || call.type_arg_count)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"string.fromRune requires its declared static signature");
    XrXirType parameter=XR_XIR_RUNE;
    SourceValue argument={0};
    uint32_t supplied=0;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=&parameter,.minimum=1,.maximum=1,
        .values=&argument,.supplied=&supplied,.diagnostic="string.fromRune requires one rune",
        .native_owner=XR_NATIVE_DECLARATION_STRING})) return false;
    if (argument.type!=XR_XIR_RUNE)
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"string.fromRune requires one rune");
    return source_recipe_record(ctx,(XrXirInstruction){XR_XIR_TO_STRING,XR_XIR_STRING,{argument.id,0},{0},0,{0}},value);
}
static bool source_string_intrinsic_call(SourceContext *ctx, SourceNode *node,
    SourceValue receiver, const XrNativeMemberDeclaration *call, SourceValue *value) {
    bool slice=call->operation==XR_NATIVE_OPERATION_STRING_SLICE;
    uint32_t count=slice?2u:1u;
    XrXirType parameters[2]={0},result;
    if (call->parameter_count != count || !xr_xir_intrinsic_parameter(call, 1, parameters) ||
        (slice && !xr_xir_intrinsic_parameter(call, 2, parameters+1)) ||
        !xr_xir_intrinsic_type(call->result, &result))
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "intrinsic declaration is not executable");
    SourceValue arguments[3] = {receiver, {0}, {0}};
    uint32_t supplied = 0;
    if (!source_native_read_arguments(ctx,node,&(SourceNativeReadInput){.parameters=parameters,.minimum=1,.maximum=count,
        .values=&arguments[1],.supplied=&supplied,.diagnostic="this function takes other arguments",.native_owner=XR_NATIVE_DECLARATION_STRING})) return false;
    for(uint32_t p=0;p<supplied;++p) if(arguments[p+1].type!=parameters[p])
        return source_fail(ctx,node,XR_XIR_BAD_TYPE,"intrinsic argument type mismatch");
    if(slice && supplied==1 && !source_recipe_record(ctx,
        (XrXirInstruction){XR_XIR_STRING_LEN,XR_XIR_I64,{receiver.id},{0},0,{0}},arguments+2)) return false;
    XrXirInstruction instruction = {XR_XIR_CALL_INTRINSIC, result, {0}, {0}, call->operation, {0}};
    return source_recipe_group(ctx, instruction, arguments, count+1, value);
}
static bool source_string_to_string_call(SourceContext *ctx, SourceNode *node, SourceValue receiver,
    SourceValue *value) {
    const SourceCallExprForm call = source_call_expr_form(ctx, node);
    uint32_t supplied;
    if (receiver.type != XR_XIR_STRING || call.type_arg_count)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "toString takes no arguments");
    return source_native_read_arguments(ctx, node, &(SourceNativeReadInput){.supplied = &supplied,
            .diagnostic = "toString takes no arguments", .native_owner = XR_NATIVE_DECLARATION_STRING}) &&
        source_recipe_record(ctx, (XrXirInstruction){XR_XIR_COPY, XR_XIR_STRING, {receiver.id}, {0}, 0, {0}}, value);
}
/* The instruction gives -1 for text that is not there, and the member null. */
static bool source_string_position(SourceContext *ctx, SourceNode *node, SourceValue at, SourceValue *value) {
    XrXirType optional;
    SourceValue zero, found, present, absent;
    if (!source_nullable_type(ctx, XR_XIR_I64, &optional) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_CONST_INT, .type = XR_XIR_I64}, &zero) ||
        !source_binary_apply(ctx, node, XR_HIR_GREATER_EQUAL, at, zero, &found)) return false;
    SourceFunction *body = &ctx->bodies[ctx->function];
    if (!body->block_count && !begin_block(ctx)) return false;
    const uint32_t branch = body->count, yes = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_BRANCH, .type = XR_XIR_UNIT, .args = {found.id}}, NULL) ||
        !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_NULLABLE_SOME, .type = optional, .args = {at.id}}, &present))
        return false;
    const uint32_t yes_jump = body->count, no = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT}, NULL) || !begin_block(ctx) ||
        !source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_NULLABLE_NONE, .type = optional}, &absent)) return false;
    const uint32_t no_jump = body->count, join = body->block_count;
    if (!source_recipe_record(ctx, (XrXirInstruction){.op = XR_XIR_JUMP, .type = XR_XIR_UNIT}, NULL) || !begin_block(ctx))
        return false;
    body->recipes[branch].instruction.targets[0] = yes;
    body->recipes[branch].instruction.targets[1] = no;
    body->recipes[yes_jump].instruction.targets[0] = join;
    body->recipes[no_jump].instruction.targets[0] = join;
    SourceValue inputs[] = {{.type = XR_XIR_UNIT, .id = yes}, present, {.type = XR_XIR_UNIT, .id = no}, absent};
    return source_recipe_group(ctx, (XrXirInstruction){.op = XR_XIR_PHI, .type = optional}, inputs, 4, value);
}
static bool source_string_call(SourceContext *ctx, SourceNode *node, SourceValue receiver, SourceValue *value) {
    SourceCallExprForm call = source_call_expr_form(ctx, node);
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_STRING);
    const XrNativeMemberDeclaration *member = source_native_member(ctx,native,source_member_access_form(ctx, call.callee).name);
    if (!((ctx)->diagnostic.status == XR_XIR_OK)) return false;
    if (member && member->operation==XR_NATIVE_OPERATION_STRING_RUNES)
        return source_string_runes_call(ctx,node,receiver,member,value);
    bool refused;
    if (member && member->form_count && (!source_forms_refused(ctx, node, member, &refused) || refused)) return false;
    /* The type of an argument can put a library function in place of the operation. */
    if (member && (member->function || source_library_member(ctx, source_call_expr_form(ctx, node).callee)))
        return source_library_member_call(ctx,node,&receiver,(SourceSubstitution){0},value);
    if (member && member->operation==XR_NATIVE_OPERATION_STRING_BYTES)
        return source_string_bytes_call(ctx,node,receiver,member,value);
    if (member && member->operation==XR_NATIVE_OPERATION_STRING_COPY_BYTES)
        return source_string_copy_bytes_call(ctx,node,receiver,value);
    if (member && member->operation==XR_NATIVE_OPERATION_STRING_TO_STRING)
        return source_string_to_string_call(ctx,node,receiver,value);
    if (!member || !member->is_public || member->is_static || !member->parameter_count ||
        member->receiver != XR_NATIVE_RECEIVER_READ)
        return source_fail(ctx, node, XR_XIR_BAD_TYPE, "E0380: a string has no such member");
    if (xr_xir_intrinsic(member->operation)) return source_string_intrinsic_call(ctx, node, receiver, member, value);
    XrXirOp operation = XR_XIR_INVALID;
    XrXirType result = XR_XIR_BOOL;
    switch (member->operation) {
    case XR_NATIVE_OPERATION_STRING_INDEX_OF: operation = XR_XIR_STRING_INDEX_OF; result = XR_XIR_I64; break;
    case XR_NATIVE_OPERATION_STRING_LAST_INDEX_OF: operation = XR_XIR_STRING_LAST_INDEX_OF; result = XR_XIR_I64; break;
    default: return source_fail(ctx, node, XR_XIR_BAD_TYPE, "this member of string cannot be used here");
    }
    bool indexed = operation == XR_XIR_STRING_INDEX_OF;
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
    return source_string_position(ctx, node, *value, value);
}
