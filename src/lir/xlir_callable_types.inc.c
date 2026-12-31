/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable_types.inc.c - Structural identity for callable signatures
 *
 * KEY CONCEPT:
 *   Hashing and equality read initialized fields, never padding or addresses.
 *   Every dependency precedes its receiving type in the acyclic owned pool.
 */
static bool lir_callable_array_shape(const XrLirModule *m, XrLirType type, XrLirType element, uint32_t ordinal) {
    if (!xr_lir_internal_array_type(type)) return !element;
    return element < XR_LIR_TYPE_COUNT + ordinal &&
        xr_lir_internal_array_element(m, element) &&
        (type != XR_LIR_ARRAY_CELL || !xr_lir_inline_array_ordinal(m, element));
}
XR_FUNC bool xr_lir_assertion_entry_signature(const XrLirType *parameters, uint32_t count,
    XrLirType result) {
    return result == XR_LIR_UNIT && count == 2 && parameters &&
        parameters[0] == XR_LIR_I1 && parameters[1] == XR_LIR_STRING;
}
XR_FUNC bool xr_lir_callable_invocation_source(const XrLirCallableType *signature) {
    if (!signature || signature->parameter_count != 2 || !signature->parameters ||
        signature->throws || signature->result_element || (signature->flags & XR_LIR_CALLABLE_C_ABI))
        return false;
    XrLirType parameters[] = {signature->parameters[0].type, signature->parameters[1].type};
    for (uint32_t p = 0; p < 2; ++p)
        if (signature->parameters[p].mode != XR_PARAM_READ || signature->parameters[p].escaping ||
            signature->parameters[p].array_element) return false;
    return xr_lir_assertion_entry_signature(parameters, 2, signature->result);
}

/* A signature carries an object as one counted reference. The runtime governs
 * the storage of a native handle, which has no such carrier. */
static bool lir_callable_class_shape(const XrLirModule *m, XrLirType type) {
    return type < XR_LIR_TYPE_COUNT || m->types[type - XR_LIR_TYPE_COUNT].shape.kind != XR_LIR_TYPE_CLASS ||
        !xr_lir_class_storage(m, type);
}

static bool lir_callable_signature_valid(const XrLirModule *m, const XrLirCallableType *type,
    uint32_t ordinal) {
    if (!type || type->parameter_count > 65536 ||
        (type->parameter_count && !type->parameters) ||
        (type->flags & ~(XR_LIR_CALLABLE_C_ABI | XR_LIR_CALLABLE_SENDABLE)) ||
        !xr_lir_internal_type_valid(m, type->result, true) || type->result == XR_LIR_I64_REF ||
        xr_lir_value_ref_payload(m, type->result) ||
        type->result >= XR_LIR_TYPE_COUNT + ordinal ||
        !xr_lir_internal_result_lender_valid(m, type->result, type->result_lender, type->parameter_count) ||
        !lir_callable_class_shape(m, type->result) ||
        !lir_callable_array_shape(m, type->result, type->result_element, ordinal)) return false;
    if (type->throws != (type->error_type != XR_LIR_TYPE_INVALID) ||
        (type->throws && (type->error_type >= XR_LIR_TYPE_COUNT + ordinal ||
            !xr_lir_error_carrier(m, type->error_type)))) return false;
    bool c_abi = (type->flags & XR_LIR_CALLABLE_C_ABI) != 0;
    if (c_abi && ((type->flags & XR_LIR_CALLABLE_SENDABLE) || type->throws ||
        xr_lir_inline_array_ordinal(m, type->result_element) ||
        xr_lir_nullable_array_element(m, type->result))) return false;
    for (uint32_t p = 0; p < type->parameter_count; ++p) {
        XrLirCallableParameter parameter = type->parameters[p];
        if (!xr_lir_internal_type_valid(m, parameter.type, false) ||
            parameter.type >= XR_LIR_TYPE_COUNT + ordinal ||
            !lir_callable_class_shape(m, parameter.type) ||
            !xr_param_mode_is_valid(parameter.mode) ||
            (c_abi && (xr_lir_inline_array_ordinal(m, parameter.array_element) ||
                xr_lir_nullable_array_element(m, parameter.type))) ||
            (parameter.mode == XR_PARAM_MOVE && (c_abi || !xr_lir_block_owner_type(m, parameter.type))) ||
            !lir_callable_array_shape(m, parameter.type, parameter.array_element, ordinal)) return false;
        const XrLirTypeData *carrier = xr_lir_internal_constructed_data(m, parameter.type);
        if (carrier && carrier->shape.kind == XR_LIR_TYPE_SLICE &&
            carrier->shape.element == XR_LIR_U8 && carrier->shape.count == 1 &&
            (type->parameter_count != 1 || type->result != XR_LIR_UNIT || c_abi ||
                parameter.mode != XR_PARAM_READ || parameter.escaping)) return false;
        if (parameter.escaping && (parameter.type < XR_LIR_TYPE_COUNT ||
            m->types[parameter.type - XR_LIR_TYPE_COUNT].shape.kind != XR_LIR_TYPE_CALLABLE)) return false;
        /* What a call lends is a reference to its storage, never the storage. */
        const bool reference = parameter.type == XR_LIR_I64_REF || parameter.type == XR_LIR_STRING_REF ||
            parameter.type == XR_LIR_ARRAY_REF || xr_lir_collection_ref(m, parameter.type) ||
            xr_lir_value_ref_payload(m, parameter.type);
        if (reference && c_abi) return false;
        if ((parameter.mode == XR_PARAM_REF) != reference) return false;
    }
    return true;
}

static uint32_t lir_callable_hash(uint32_t hash, const XrLirCallableType *type) {
    uint32_t fields[] = {type->flags, type->throws, type->error_type, type->result_element, type->result_lender};
    hash ^= xr_hash_bytes(fields, sizeof(fields));
    for (uint32_t p = 0; p < type->parameter_count; ++p) {
        XrLirCallableParameter parameter = type->parameters[p];
        uint32_t values[] = {hash, parameter.type, parameter.array_element,
            (uint32_t)parameter.mode, parameter.escaping};
        hash = xr_hash_bytes(values, sizeof(values));
    }
    return hash;
}

static bool lir_callable_equal(const XrLirCallableType *a, const XrLirCallableType *b) {
    if (a->flags != b->flags || a->throws != b->throws || a->error_type != b->error_type ||
        a->result != b->result || a->result_lender != b->result_lender ||
        a->result_element != b->result_element || a->parameter_count != b->parameter_count)
        return false;
    for (uint32_t p = 0; p < a->parameter_count; ++p) {
        XrLirCallableParameter left = a->parameters[p], right = b->parameters[p];
        if (left.type != right.type || left.array_element != right.array_element ||
            left.mode != right.mode || left.escaping != right.escaping) return false;
    }
    return true;
}

XR_FUNC XrLirStatus xr_lir_callable_type_view(const XrLirModule *m, XrLirType type,
    XrLirCallableType *output) {
    if (!m || !output || m->failure != XR_LIR_OK || type < XR_LIR_TYPE_COUNT ||
        type - XR_LIR_TYPE_COUNT >= m->type_count ||
        m->types[type - XR_LIR_TYPE_COUNT].shape.kind != XR_LIR_TYPE_CALLABLE)
        return XR_LIR_INVALID_ARGUMENT;
    *output = m->types[type - XR_LIR_TYPE_COUNT].callable;
    return XR_LIR_OK;
}
