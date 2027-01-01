/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable_verify.inc.c - Exact environment and indirect operand matching
 */
static bool lir_callable_result_matches(const XrLirCallableType *a, const XrLirCallableType *b) {
    if (a->parameter_count != b->parameter_count || a->result != b->result || a->result_lender != b->result_lender ||
        a->result_element != b->result_element || a->throws != b->throws ||
        a->error_type != b->error_type ||
        (a->flags & XR_LIR_CALLABLE_C_ABI) != (b->flags & XR_LIR_CALLABLE_C_ABI) ||
        ((a->flags & XR_LIR_CALLABLE_SENDABLE) & ~b->flags))
        return false;
    for (uint32_t p = 0; p < a->parameter_count; ++p) {
        XrLirCallableParameter expected = a->parameters[p], actual = b->parameters[p];
        if (expected.type != actual.type || expected.array_element != actual.array_element ||
            expected.mode != actual.mode || expected.escaping != actual.escaping) return false;
    }
    return true;
}

XR_FUNC bool xr_lir_callable_accepts(const XrLirModule *module, XrLirType expected, XrLirType actual) {
    XrLirCallableType a, b;
    return xr_lir_callable_type_view(module, expected, &a) == XR_LIR_OK &&
        xr_lir_callable_type_view(module, actual, &b) == XR_LIR_OK && lir_callable_result_matches(&a, &b);
}

/* Whether the callee may keep the function value that it gets here. */
static bool lir_callable_parameter_escapes(const XrLirFunctionData *f, uint32_t parameter) {
    uint32_t first = 0, count = f->callable_parameter_count;
    while (count) {
        uint32_t middle = first + count / 2;
        if (f->callable_parameters[middle].parameter < parameter) {
            count -= middle - first + 1;
            first = middle + 1;
        } else count = middle - first;
    }
    return first < f->callable_parameter_count &&
        f->callable_parameters[first].parameter == parameter && f->callable_parameters[first].contract.escaping;
}

XR_FUNC XrLirType xr_lir_held_callable(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    if (data && data->shape.kind == XR_LIR_TYPE_NULLABLE) data = xr_lir_internal_constructed_data(m, type = data->shape.element);
    return data && data->shape.kind == XR_LIR_TYPE_CALLABLE ? type : XR_LIR_TYPE_INVALID;
}
/* The result has the environment of the operand. */
static bool lir_callable_alias(XrLirOp op) {
    return op == XR_LIR_FUNCTION_WEAKEN || op == XR_LIR_VALUE_RETAIN || op == XR_LIR_NULLABLE_SOME || op == XR_LIR_NULLABLE_UNWRAP;
}

/* Widening a signature or retaining an environment preserves the code entry.
 * A parameter or other dynamic value has no locally known target. */
static uint32_t lir_known_call_target(const XrLirFunctionData *body, const XrLirInstructionView *call) {
    if (call->op == XR_LIR_CALL || call->op == XR_LIR_INVOKE) return call->callee;
    if ((call->op != XR_LIR_CALL_INDIRECT && call->op != XR_LIR_INVOKE_INDIRECT) || !call->operand_count)
        return 0;
    const XrLirInstructionView *reference = xr_lir_internal_value_definition(body, call->operands[0]);
    for (uint32_t n = 0; reference && lir_callable_alias(reference->op); ++n) {
        if (n == body->value_count) return 0;
        reference = xr_lir_internal_value_definition(body, reference->operands[0]);
    }
    return reference && reference->op == XR_LIR_FUNCTION_REF ? reference->callee : 0;
}

XR_FUNC bool xr_lir_internal_unowned_value(const XrLirFunctionData *f, uint32_t value) {
    for (uint32_t steps = 0; steps <= f->value_count; ++steps) {
        const XrLirValueData *row = &f->values[value - 1];
        if (row->parameter) return !row->block;
        const XrLirInstructionView *definition = xr_lir_internal_value_definition(f, value);
        if (definition->op == XR_LIR_FUNCTION_REF) return definition->bits == XR_LIR_CLOSURE_FRAME;
        if (definition->op == XR_LIR_NULLABLE_SOME || definition->op == XR_LIR_NULLABLE_UNWRAP)
            return (definition->bits & XR_LIR_NULLABLE_LENT) != 0;
        if (definition->op != XR_LIR_FUNCTION_WEAKEN) return false;
        value = definition->operands[0];
    }
    return false;
}

/* Any worker may run a sendable function value, so it shares neither a
 * mutable variable nor a function that is tied to its own worker. */
static bool lir_callable_sendable_capture(const XrLirModule *m, XrLirType type) {
    XrLirCallableType captured;
    if (type == XR_LIR_I64_CELL || xr_lir_cell_value_type(m, type, NULL)) return false;
    return xr_lir_callable_type_view(m, type, &captured) != XR_LIR_OK || (captured.flags & XR_LIR_CALLABLE_SENDABLE);
}
XR_FUNC bool xr_lir_internal_callable_instruction(const XrLirModule *m,
    const XrLirFunctionData *f, const XrLirInstructionView *v) {
    if (v->op == XR_LIR_FUNCTION_WEAKEN)
        return v->operand_count == 1 && xr_lir_callable_accepts(m, v->type, f->values[v->operands[0] - 1].type);
    if (v->op == XR_LIR_FUNCTION_REF) {
        XrLirCallableType signature, target_signature;
        if (v->bits > XR_LIR_CLOSURE_OWNED || !v->callee || v->callee > m->function_count ||
            xr_lir_callable_type_view(m, v->type, &signature) != XR_LIR_OK) return false;
        const XrLirFunctionData *target = &m->functions[v->callee - 1];
        XrLirClosureTarget closure = target->closure;
        if (!closure.callable || !xr_lir_internal_closure_target_valid(m, target) ||
            xr_lir_callable_type_view(m, closure.callable, &target_signature) != XR_LIR_OK ||
            !lir_callable_result_matches(&signature, &target_signature) ||
            v->operand_count != closure.capture_count + xr_lir_internal_state_operand(target, v)) return false;
        if ((signature.flags & XR_LIR_CALLABLE_C_ABI) && v->operand_count) return false;
        const bool sendable = (signature.flags & XR_LIR_CALLABLE_SENDABLE) != 0;
        for (uint32_t p = 0; p < closure.capture_count; ++p) {
            const XrLirValueData *actual = &f->values[v->operands[p] - 1];
            if (actual->type != target->parameter_types[p] ||
                (xr_lir_internal_array_type(actual->type) &&
                    actual->array_element != target->values[p].array_element)) return false;
            if (sendable && !lir_callable_sendable_capture(m, actual->type)) return false;
            /* A frame environment keeps bytes only. What it borrows belongs to
             * a caller, or to another value that never leaves this frame. */
            if (v->bits == XR_LIR_CLOSURE_FRAME && xr_lir_block_owner_type(m, actual->type) &&
                !xr_lir_internal_unowned_value(f, v->operands[p])) return false;
        }
        return !xr_lir_internal_state_operand(target, v) ||
            f->values[v->operands[closure.capture_count] - 1].type == XR_LIR_STATE;
    }
    if (v->op == XR_LIR_CALL_INDIRECT || v->op == XR_LIR_INVOKE_INDIRECT) {
        XrLirCallableType signature;
        if (!v->operand_count || xr_lir_callable_type_view(m,
            f->values[v->operands[0] - 1].type, &signature) != XR_LIR_OK ||
            signature.throws != (v->op == XR_LIR_INVOKE_INDIRECT) ||
            v->operand_count - 1 != signature.parameter_count || v->type != signature.result)
            return false;
        for (uint32_t p = 0; p < signature.parameter_count; ++p) {
            const XrLirValueData *argument = &f->values[v->operands[p + 1] - 1];
            bool local_integer = signature.parameters[p].type == XR_LIR_I64_REF && lir_integer_place(argument);
            if ((argument->type != signature.parameters[p].type && !local_integer &&
                    !xr_lir_callable_accepts(m, signature.parameters[p].type, argument->type)) ||
                (xr_lir_internal_array_type(argument->type) &&
                    argument->array_element != signature.parameters[p].array_element)) return false;
        }
    }
    return true;
}
