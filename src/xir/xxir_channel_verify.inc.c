/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_channel_verify.inc.c - Exact Channel receivers and governed message results
 */
#include "xxir_channel_select_shape.h"
static XrXirStatus channel_select_uses(const Graph *graph,const XrXirFunction *function,
    VerifyContext *context,uint32_t instruction) {
    const XrXirInstruction *op=function->instructions+instruction;
    XrXirStatus status=xir_channel_select_shape(context->module,function,op,context->control);
    if(status==XR_XIR_OK)status=type_use_context(context,context->location.function,op->type);
    for(uint32_t a=0;status==XR_XIR_OK&&a<op->args[1];++a)
        status=role_operand(function,graph,context,instruction,a,
            xr_xir_operand_type(function,function->operands[op->args[0]+a]));
    return status;
}
static XrXirStatus channel_uses(const Graph *graph, const XrXirFunction *function,
    VerifyContext *context, uint32_t instruction) {
    const XrXirInstruction *op = &function->instructions[instruction];
    const XrXirTypes *types = context->module->types;

    if (op->op == XR_XIR_CHANNEL_NEW) {
        const XrXirTypeNode *pair = xr_xir_tuple_signature(types, op->type);
        if (!pair || pair->parameter_count != 2 || !pair->parameters) return XR_XIR_BAD_TYPE;
        const XrXirCallableParameter *fields = pair->parameters;
        if (fields[0].mode != XR_PARAM_READ || fields[1].mode != XR_PARAM_READ ||
            fields[0].escaping || fields[1].escaping ||
            !xr_xir_type_is_sender(types, fields[0].type) ||
            !xr_xir_type_is_receiver(types, fields[1].type) ||
            xr_xir_channel_element(types, fields[0].type) != xr_xir_channel_element(types, fields[1].type))
            return XR_XIR_BAD_TYPE;
        XrXirStatus status = type_use_context(context, context->location.function, op->type);
        if (status != XR_XIR_OK) return status;
        return role_operand(function, graph, context, instruction, 0, XR_XIR_I64);
    }

    /* A stream's sources: an Iterator for produce, receivers for merge. Both
     * stream i64 elements. */
    if (op->op == XR_XIR_CHANNEL_PRODUCE || op->op == XR_XIR_CHANNEL_MERGE) {
        if (!xr_xir_type_is_receiver(types, op->type) || xr_xir_channel_element(types, op->type) != XR_XIR_I64)
            return XR_XIR_BAD_TYPE;
        XrXirStatus status = type_use_context(context, context->location.function, op->type);
        if (op->op == XR_XIR_CHANNEL_PRODUCE) {
            uint32_t iterator = op->args[1];
            if (iterator >= (uint64_t)function->parameter_count + function->instruction_count) return XR_XIR_BAD_VALUE;
            XrXirType source = xr_xir_operand_type(function, iterator);
            if (xr_xir_iterator_element(types, source) != XR_XIR_I64) return XR_XIR_BAD_TYPE;
            if (status == XR_XIR_OK) status = role_operand(function, graph, context, instruction, 0, XR_XIR_I64);
            if (status == XR_XIR_OK) status = role_operand(function, graph, context, instruction, 1, source);
            return status;
        }
        if (!op->args[1] || !function->operands || op->args[0] > function->operand_count ||
            op->args[1] > function->operand_count - op->args[0]) return XR_XIR_BAD_STRUCTURE;
        for (uint32_t a = 0; status == XR_XIR_OK && a < op->args[1]; ++a)
            status = role_operand(function, graph, context, instruction, a, op->type);
        return status;
    }
    bool send = op->op == XR_XIR_CHANNEL_TRY_SEND || op->op == XR_XIR_CHANNEL_SEND ||
        op->op == XR_XIR_CHANNEL_SEND_TIMEOUT;
    bool timed = op->op == XR_XIR_CHANNEL_SEND_TIMEOUT || op->op == XR_XIR_CHANNEL_RECV_TIMEOUT;
    bool fallback = op->op == XR_XIR_CHANNEL_RECV_OR;
    bool group = send || fallback || timed;
    if (group && (!op->args[1] || !function->operands || op->args[0] > function->operand_count ||
        op->args[1] > function->operand_count - op->args[0])) return XR_XIR_BAD_STRUCTURE;

    uint32_t operand = group ? function->operands[op->args[0]] : op->args[0];
    if (operand >= (uint64_t)function->parameter_count + function->instruction_count) return XR_XIR_BAD_VALUE;
    XrXirType endpoint = xr_xir_operand_type(function, operand);
    bool common = op->op == XR_XIR_CHANNEL_CAPACITY || op->op == XR_XIR_CHANNEL_IS_CLOSED ||
        op->op == XR_XIR_CHANNEL_CLOSE;
    if (common) {
        if (!xr_xir_type_is_channel(types, endpoint)) return XR_XIR_BAD_TYPE;
    } else if (send ? !xr_xir_type_is_sender(types, endpoint) : !xr_xir_type_is_receiver(types, endpoint)) {
        return XR_XIR_BAD_TYPE;
    }
    XrXirType element = xr_xir_channel_element(types, endpoint);
    XrXirStatus status = type_use_context(context, context->location.function, endpoint);
    if (status != XR_XIR_OK) return status;
    if (send || op->op == XR_XIR_CHANNEL_TRY_RECV || op->op == XR_XIR_CHANNEL_RECV || timed) {
        uint32_t answer = !send ? XR_NATIVE_DECLARATION_RECV : op->op == XR_XIR_CHANNEL_SEND ?
            XR_NATIVE_DECLARATION_SEND_RESULT : XR_NATIVE_DECLARATION_TRY_SEND_RESULT;
        if (!xr_xir_nominal_channel_result(types, op->type, answer, element)) return XR_XIR_BAD_TYPE;
        status = type_use_context(context, context->location.function, op->type);
    }
    uint32_t message = (send || fallback) && element != XR_XIR_UNIT ? 1u : 0u;
    if (group && op->args[1] != 1u + message + (timed ? 1u : 0u)) return XR_XIR_BAD_STRUCTURE;
    if (fallback && op->type != element) return XR_XIR_BAD_TYPE;
    if (status == XR_XIR_OK) status = role_operand(function, graph, context, instruction, 0, endpoint);
    if (status == XR_XIR_OK && message) status = role_operand(function, graph, context, instruction, 1, element);
    if (status == XR_XIR_OK && timed) status = role_operand(function, graph, context, instruction, 1u + message, XR_XIR_I64);
    return status;
}
