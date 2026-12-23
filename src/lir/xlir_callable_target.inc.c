/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable_target.inc.c - Authentic code signatures and capture prefixes
 */
XR_FUNC bool xr_lir_internal_callee_consumes(const XrLirModule *m, XrLirOp op, uint32_t callee,
    XrLirType callable, uint32_t a) {
    if (op == XR_LIR_SCOPED_GO && !a) return false;
    if (op == XR_LIR_CALL || op == XR_LIR_INVOKE || op == XR_LIR_GO || op == XR_LIR_SCOPED_GO)
        return callee && callee <= m->function_count &&
            xr_lir_internal_consumes(&m->functions[callee - 1], a - (op == XR_LIR_SCOPED_GO));
    if (xr_lir_channel_send(op)) return a == 1 && xr_lir_channel_owner_message(m, callable, true);
    XrLirCallableType signature;
    return a && (op == XR_LIR_CALL_INDIRECT || op == XR_LIR_INVOKE_INDIRECT) &&
        xr_lir_callable_type_view(m, callable, &signature) == XR_LIR_OK && a <= signature.parameter_count &&
        signature.parameters[a - 1].mode == XR_PARAM_MOVE;
}

/* A function value has no block owner of its own, so its formal always
 * borrows the environment that the caller's scope keeps. */
XR_FUNC bool xr_lir_internal_callable_parameters_valid(const XrLirModule *module,
    const XrLirType *parameters, uint32_t count, const XrLirFunctionCallableParameter *rows,
    uint32_t row_count, bool implicit_borrows) {
    if ((count && !parameters) || row_count > count || (rows ? !row_count : row_count != 0)) return false;
    uint32_t next = 0;
    for (uint32_t p = 0; p < count; ++p) {
        XrLirCallableType signature;
        if (parameters[p] < XR_LIR_TYPE_COUNT ||
            xr_lir_callable_type_view(module, parameters[p], &signature) != XR_LIR_OK) continue;
        if (signature.throws && !xr_lir_internal_throwing_callable_abi(module, &signature)) return false;
        if (!rows) {
            if (!implicit_borrows) return false;
            continue;
        }
        if (next == row_count) return false;
        XrLirFunctionCallableParameter row = rows[next++];
        if (row.parameter != p || row.contract.type != parameters[p] || row.contract.array_element ||
            row.contract.mode != XR_PARAM_READ || (signature.throws && row.contract.escaping)) return false;
    }
    return next == row_count;
}

XR_FUNC bool xr_lir_internal_closure_target_valid(const XrLirModule *m,
    const XrLirFunctionData *function) {
    XrLirClosureTarget target = function->closure;
    if (!target.callable) return !target.capture_count && !target.state_capture && !target.scoped_class_ref;
    if (target.scoped_class_ref && !xr_lir_scoped_class_ref_target(m, function)) return false;
    XrLirCallableType signature;
    bool assertion = function->kind == XR_LIR_FUNCTION_EXTERNAL &&
        function->extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION;
    if ((function->kind != XR_LIR_FUNCTION_DEFINITION && !assertion) ||
        xr_lir_callable_type_view(m, target.callable, &signature) != XR_LIR_OK ||
        signature.error_type != function->error ||
        target.capture_count > function->parameter_count ||
        (uint32_t)target.state_capture > function->parameter_count - target.capture_count ||
        signature.parameter_count != function->parameter_count - target.capture_count - target.state_capture ||
        signature.result != function->result || signature.result_element != function->array_result)
        return false;
    if (signature.parameter_count == 1 && signature.parameters[0].type == XR_LIR_I64_REF &&
        (target.capture_count || target.state_capture || function->generator || function->initializer_module))
        return false;
    if (signature.throws && (!xr_lir_internal_throwing_callable_abi(m, &signature) ||
        function->initializer_module || target.capture_count)) return false;
    if (assertion && (target.capture_count || target.state_capture ||
        !xr_lir_assertion_entry_signature(function->parameter_types, function->parameter_count, function->result) ||
        !xr_lir_callable_invocation_source(&signature))) return false;
    if (target.state_capture && function->parameter_types[function->parameter_count - 1] != XR_LIR_STATE)
        return false;
    for (uint32_t p = 0; p < target.capture_count; ++p)
        if (xr_lir_class_ref_payload(m, function->parameter_types[p]) ||
            function->parameter_types[p] == XR_LIR_I64_REF || function->parameter_types[p] == XR_LIR_MAP_STRING_I64_CELL ||
            function->parameter_types[p] == XR_LIR_MAP_STRING_I64_REF) return false;
    /* Whoever calls through the signature hands over exactly the owners that
     * the target adopts. Captures stay with the environment. */
    uint32_t contract = 0, moved = 0;
    for (uint32_t p = 0; p < signature.parameter_count; ++p) {
        uint32_t parameter = target.capture_count + p;
        bool owned = signature.parameters[p].mode == XR_PARAM_MOVE;
        moved += owned;
        if (owned != xr_lir_internal_consumes(function, parameter) ||
            signature.parameters[p].type != function->parameter_types[parameter] ||
            (xr_lir_internal_array_type(signature.parameters[p].type) &&
                signature.parameters[p].array_element != function->values[parameter].array_element)) return false;
        while (contract < function->callable_parameter_count &&
            function->callable_parameters[contract].parameter < parameter) ++contract;
        if (contract < function->callable_parameter_count &&
            function->callable_parameters[contract].parameter == parameter) {
            XrLirCallableParameter actual = function->callable_parameters[contract].contract;
            if (actual.mode != signature.parameters[p].mode || actual.escaping != signature.parameters[p].escaping)
                return false;
        }
    }
    return moved == function->consumed_parameter_count;
}

XR_FUNC XrLirStatus xr_lir_set_closure_target(XrLirModule *m, XrLirFunction function,
    XrLirClosureTarget target) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (function.module != m || !function.id || function.id > m->function_count || !target.callable)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirFunctionData pending = m->functions[function.id - 1];
    if (pending.closure.callable) return lir_fail(m, XR_LIR_INVALID_STATE);
    pending.closure = target;
    if (!xr_lir_internal_closure_target_valid(m, &pending)) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    m->functions[function.id - 1].closure = target;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_closure_target_view(const XrLirModule *m, XrLirFunction function,
    XrLirClosureTarget *output) {
    if (!m || m->failure != XR_LIR_OK || !output || function.module != m ||
        !function.id || function.id > m->function_count) return XR_LIR_INVALID_ARGUMENT;
    *output = m->functions[function.id - 1].closure;
    return XR_LIR_OK;
}
