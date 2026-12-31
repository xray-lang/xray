/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_callable_types.inc.c - Receive existing exact callable contracts
 */
/* The storage that a call lends reaches its callee under the same type whether
 * the call names the function or goes through a function value. */
static bool lower_lent_formal(Lower *c, XrXirType type, XrLirType *carrier) {
    switch (*carrier) {
    case XR_LIR_I64_CELL: *carrier = XR_LIR_I64_REF; return true;
    case XR_LIR_MAP_STRING_I64_CELL: *carrier = XR_LIR_MAP_STRING_I64_REF; return true;
    case XR_LIR_STRING_CELL: *carrier = XR_LIR_STRING_REF; c->string_appends = true; return true;
    case XR_LIR_ARRAY_CELL:
        *carrier = XR_LIR_ARRAY_REF;
        return xr_lir_internal_array_carrier(c->module, XR_LIR_ARRAY_REF,
            lower_array_element(c, xr_xir_cell_element(c->source->types, type))) ||
            lower_unsupported(c, "ref Array parameter for this element type");
    default: return true;
    }
}
static bool lower_view_flags(Lower *c) {
    if (c->view_flags) return true;
    const XrXirStatus status = xir_compile_view_flags_new(xr_xir_compile_artifact_context(c->request->closed), c->source->types, &c->view_flags);
    if (status == XR_XIR_OK && c->view_flags) return true;
    lower_error(c, status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_VERIFY_ERROR, "cannot read what a type borrows");
    return false;
}
/* The one-based lender of what a function or a function value returns. The
 * parameters stand in the same order before and after lowering. */
static bool lower_result_lender(Lower *c, uint32_t function, XrLirType result, uint32_t *lender) {
    *lender = 0;
    if (!xr_lir_internal_slice_type(c->module, result)) return true;
    if (!lower_view_flags(c)) return false;
    *lender = xir_function_view_lender(c->source, c->view_flags, function) + 1u;
    return *lender || lower_unsupported(c, "Slice result origin is unavailable");
}
static bool lower_callable_lender(Lower *c, const XrXirTypeNode *node, XrLirType result, uint32_t *lender) {
    *lender = 0;
    if (!xr_lir_internal_slice_type(c->module, result)) return true;
    uint32_t source = XR_XIR_VIEW_NO_SOURCE;
    if (!lower_view_flags(c)) return false;
    if (xir_view_return_candidate(c->source->types, c->view_flags, node, &source) != XR_XIR_OK || source >= node->parameter_count)
        return lower_unsupported(c, "Slice result origin is unavailable");
    *lender = source + 1;
    return true;
}
static bool lower_receive_callable(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    if (!c->constructed_types) {
        c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
        if (!c->constructed_types) return false;
    }
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (c->constructed_types[index]) return true;
    bool throws = node->element != XR_XIR_NEVER;
    if (throws && (node->flags & (XR_XIR_CALLABLE_REST | XR_XIR_CALLABLE_C_ABI)))
        return lower_unsupported(c, "throwing callable requires the fixed Xray ABI");
    if (throws && (!lower_receive_type(c, node->element) || !lower_type(c, node->element)))
        return lower_unsupported(c, "throwing callable requires a concrete error carrier");
    if (!lower_receive_type(c, node->result)) return false;
    bool c_abi = (node->flags & XR_XIR_CALLABLE_C_ABI) != 0;
    XrLirType result_type = lower_type(c, node->result);
    if (c_abi && xr_lir_nullable_array_element(c->module, result_type))
        return lower_unsupported(c, "nullable Array callable requires the Xray ABI");
    if (c_abi && xr_lir_hash_table_type(c->module, result_type))
        return lower_unsupported(c, "Map or Set callable requires the Xray ABI");
    XrLirCallableParameter *parameters = lower_alloc(c, node->parameter_count, sizeof(*parameters));
    if (node->parameter_count && !parameters) return false;
    /* Checked keeps rest types distinct and packs each call's tail into a final read Array.
     * Lower that parameter through the same physical signature as other read Arrays. */
    bool good = true;
    for (uint32_t p = 0; p < node->parameter_count && good; ++p) {
        XrXirCallableParameter source = node->parameters[p];
        const bool lent = source.mode == XR_PARAM_REF;
        if (lent && c_abi) {
            good = lower_unsupported(c, "ref callable parameter requires the Xray ABI");
            break;
        }
        good = lower_receive_type(c, source.type);
        parameters[p] = (XrLirCallableParameter){.type=lower_type(c, source.type),
            .array_element=lower_array_element(c, lent ? xr_xir_cell_element(c->source->types, source.type) : source.type),
            .mode=(XrParamMode)source.mode, .escaping=source.escaping != 0};
        if (good && lent) good = lower_lent_formal(c, source.type, &parameters[p].type);
        /* Moving a value without an owner copies it. */
        if (source.mode == XR_PARAM_MOVE && !xr_lir_block_owner_type(c->module, parameters[p].type))
            parameters[p].mode = XR_PARAM_READ;
        bool nullable_array = xr_lir_nullable_array_element(c->module, parameters[p].type) != XR_LIR_TYPE_INVALID;
        if (xr_lir_class_storage(c->module, parameters[p].type))
            good = lower_unsupported(c, "native handle as a callable parameter");
        else if (!parameters[p].type)
            good = lower_unsupported(c, "callable parameter physical type");
        else if (c_abi && (nullable_array || parameters[p].mode == XR_PARAM_MOVE))
            good = lower_unsupported(c, nullable_array ? "nullable Array callable requires the Xray ABI" :
                "moved callable parameter requires the Xray ABI");
        else if (c_abi && xr_lir_hash_table_type(c->module, parameters[p].type))
            good = lower_unsupported(c, "Map or Set callable requires the Xray ABI");
    }
    XrLirCallableType shape = {.parameters=parameters, .parameter_count=node->parameter_count,
        .result=result_type, .result_element=lower_array_element(c, node->result),
        .flags=(c_abi ? XR_LIR_CALLABLE_C_ABI : 0u) |
            (!c_abi && (node->flags & XR_XIR_CALLABLE_SENDABLE) ? XR_LIR_CALLABLE_SENDABLE : 0u)};
    if (good) good = lower_callable_lender(c, node, result_type, &shape.result_lender);
    if (good && throws) {
        shape.throws = true;
        shape.error_type = lower_type(c, node->element);
        if (!xr_lir_error_carrier(c->module, shape.error_type))
            good = lower_error_refused(c, node->element, "callable error other than an error enum");
    }
    if (good && xr_lir_class_storage(c->module, shape.result))
        good = lower_unsupported(c, "native handle as a callable result");
    if (good && !shape.result)
        good = lower_unsupported(c, "callable result physical type");
    if (good) good = lower_build(c, xr_lir_callable_type(c->module, &shape, &c->constructed_types[index]));
    xr_free(parameters);
    return good;
}
