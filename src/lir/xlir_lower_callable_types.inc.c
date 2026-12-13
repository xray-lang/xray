/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_callable_types.inc.c - Receive existing exact callable contracts
 */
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
    if (throws && node->result != XR_XIR_UNIT &&
        !xr_lir_fieldless_error(c->module, lower_type(c, node->element), NULL))
        return lower_unsupported(c, "throwing callable requires a fieldless nominal error");
    const XrXirTypeNode *result = xr_xir_type_node(c->source->types, node->result);
    if (result && result->kind == XR_XIR_TYPE_CALLABLE)
        return lower_unsupported(c, "owned callable result transport");
    bool class_pair = !throws && !(node->flags & XR_XIR_CALLABLE_C_ABI) &&
        xr_xir_type_is_class(c->source->types, node->result) && node->parameter_count == 1 &&
        node->parameters[0].mode == XR_PARAM_READ &&
        xr_xir_type_is_class(c->source->types, node->parameters[0].type);
    if (xr_xir_type_is_class(c->source->types, node->result) && !class_pair)
        return lower_unsupported(c, "class callable result transport");
    if (!lower_receive_type(c, node->result)) return false;
    bool c_abi = (node->flags & XR_XIR_CALLABLE_C_ABI) != 0;
    XrLirType result_type = lower_type(c, node->result);
    if (c_abi && xr_lir_nullable_array_element(c->module, result_type))
        return lower_unsupported(c, "nullable Array callable requires the Xray ABI");
    if (c_abi && (result_type == XR_LIR_MAP_STRING_BOOL || result_type == XR_LIR_MAP_STRING_F64))
        return lower_unsupported(c, "Bool Map callable requires the Xray ABI");
    XrLirCallableParameter *parameters = lower_alloc(c, node->parameter_count, sizeof(*parameters));
    if (node->parameter_count && !parameters) return false;
    /* Checked keeps rest types distinct and packs each call's tail into a final read Array.
     * Lower that parameter through the same physical signature as other read Arrays. */
    bool good = true;
    for (uint32_t p = 0; p < node->parameter_count && good; ++p) {
        XrXirCallableParameter source = node->parameters[p];
        const XrXirTypeNode *parameter = xr_xir_type_node(c->source->types, source.type);
        bool class_ref = source.mode == XR_PARAM_REF && !c_abi &&
            xr_xir_type_is_class(c->source->types, xr_xir_cell_element(c->source->types, source.type));
        bool integer_ref = source.mode == XR_PARAM_REF && !source.escaping && !c_abi && !throws &&
            node->parameter_count == 1 && (node->result == XR_XIR_I64 || node->result == XR_XIR_BOOL) &&
            xr_xir_cell_element(c->source->types, source.type) == XR_XIR_I64;
        if ((source.mode == XR_PARAM_REF && !class_ref && !integer_ref) || (parameter && parameter->kind == XR_XIR_TYPE_CALLABLE)) {
            good = lower_unsupported(c, "nested or reference callable parameter transport");
            break;
        }
        if (xr_xir_type_is_class(c->source->types, source.type) && !class_pair) {
            good = lower_unsupported(c, "class callable parameter transport");
            break;
        }
        good = lower_receive_type(c, source.type);
        parameters[p] = (XrLirCallableParameter){.type=integer_ref ? XR_LIR_I64_REF : lower_type(c, source.type),
            .array_element=lower_array_element(c, source.type), .mode=(XrParamMode)source.mode,
            .escaping=source.escaping != 0};
        bool nullable_array = xr_lir_nullable_array_element(c->module, parameters[p].type) != XR_LIR_TYPE_INVALID;
        if (!parameters[p].type || parameters[p].type == XR_LIR_U32 || parameters[p].array_element == XR_LIR_RUNE)
            good = lower_unsupported(c, "callable parameter physical type");
        else if (c_abi && nullable_array) good = lower_unsupported(c, "nullable Array callable requires the Xray ABI");
        else if (c_abi && (parameters[p].type == XR_LIR_MAP_STRING_BOOL || parameters[p].type == XR_LIR_MAP_STRING_F64))
            good = lower_unsupported(c, "Bool Map callable requires the Xray ABI");
        else if (source.mode != XR_PARAM_READ && nullable_array)
            good = lower_unsupported(c, "nullable Array callable parameters require read transport");
        else if (source.mode != XR_PARAM_READ && xr_lir_inline_array_ordinal(c->module, parameters[p].array_element))
            good = lower_unsupported(c, "owning callable parameters for inline-element Arrays");
    }
    XrLirCallableType shape = {.parameters=parameters, .parameter_count=node->parameter_count,
        .result=result_type, .result_element=lower_array_element(c, node->result),
        .flags=(node->flags & XR_XIR_CALLABLE_NO_SUSPEND ? XR_LIR_CALLABLE_NO_SUSPEND : 0u) |
            (c_abi ? XR_LIR_CALLABLE_C_ABI : 0u) |
            (!c_abi && (node->flags & XR_XIR_CALLABLE_SENDABLE) ? XR_LIR_CALLABLE_SENDABLE : 0u)};
    if (throws) {
        shape.throws = true;
        shape.error_type = lower_type(c, node->element);
    }
    if (good && (!shape.result || shape.result == XR_LIR_U32 || shape.result_element == XR_LIR_RUNE))
        good = lower_unsupported(c, "callable result physical type");
    if (good && throws && !xr_lir_internal_throwing_callable_abi(c->module, &shape)) {
        const char *carrier = "throwing callable parameter or success carrier";
        if (shape.result == XR_LIR_UNIT)
            carrier = "throwing Unit callable parameter or error carrier";
        else if (!xr_lir_fieldless_error(c->module, shape.error_type, NULL))
            carrier = "throwing callable error carrier";
        good = lower_unsupported(c, carrier);
    }
    if (good) good = lower_build(c, xr_lir_callable_type(c->module, &shape, &c->constructed_types[index]));
    xr_free(parameters);
    return good;
}
