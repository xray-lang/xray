/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_array_verify.inc.c - Exact element admission through real SSA producers
 */
static bool lir_array_function_shape(const XrLirModule *m, const XrLirFunctionData *f) {
    if (f->result == XR_LIR_ARRAY_CELL || f->result == XR_LIR_ARRAY_REF || (f->result == XR_LIR_ARRAY ?
        !xr_lir_internal_array_element(m, f->array_result) : f->array_result != XR_LIR_TYPE_INVALID))
        return false;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        const XrLirValueData *value = &f->values[v];
        if (!xr_lir_internal_array_type(value->type)) {
            if (value->array_element != XR_LIR_TYPE_INVALID) return false;
            continue;
        }
        if (!xr_lir_internal_array_carrier(m, value->type, value->array_element)) return false;
    }
    if (f->kind == XR_LIR_FUNCTION_EXTERNAL) {
        if (f->result == XR_LIR_ARRAY) return false;
        for (uint32_t p = 0; p < f->parameter_count; ++p)
            if (xr_lir_internal_array_type(f->parameter_types[p])) return false;
    }
    return true;
}

static bool lir_array_call_shape(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    const XrLirFunctionData *callee = &m->functions[v->callee - 1];
    for (uint32_t p = 0; p < v->operand_count; ++p) {
        const XrLirValueData *actual = &f->values[v->operands[p] - 1];
        if (xr_lir_internal_array_type(actual->type) &&
            (!xr_lir_internal_array_element(m, actual->array_element) ||
             actual->array_element != callee->values[callee->parameters[p] - 1].array_element)) return false;
    }
    return true;
}

static bool lir_array_intrinsic_call(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v) {
    const XrLirArrayIntrinsic *shape = xr_lir_internal_array_intrinsic(m, v->intrinsic);
    if (!shape) {
        /* The result was checked against its producer above. A Map or Set
         * operation checks its own Array operands, and no other intrinsic
         * outside the Array catalog takes one. */
        if (xr_lir_internal_map_role(m, v)) return true;
        for (uint32_t p = 0; p < v->operand_count; ++p)
            if (xr_lir_internal_array_type(f->values[v->operands[p] - 1].type)) return false;
        return true;
    }
    for (uint32_t p = 0; p < v->operand_count; ++p) {
        const XrLirValueData *actual = &f->values[v->operands[p] - 1];
        uint32_t parameter = shape->variadic ? 0 : p;
        if (xr_lir_internal_array_type(actual->type) &&
            (parameter >= shape->parameter_count ||
                actual->array_element != shape->parameter_elements[parameter])) return false;
    }
    return true;
}

static bool lir_array_intrinsic_signature(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, const XrLirIntrinsic *entry, const XrLirArrayIntrinsic *shape) {
    if (!entry->scalar_sync || !xr_lir_internal_array_intrinsic_valid(m, entry, shape)) return false;
    if (!shape->variadic) {
        XrLirType parameters[3];
        const bool borrowed = v->operand_count && f->values[v->operands[0] - 1].type == XR_LIR_ARRAY_REF &&
            xr_lir_array_binding_update(shape->operation) &&
            xr_lir_array_shared_row(m, xr_lir_array_intrinsic_element(shape), shape->operation);
        for (uint32_t p = 0; borrowed && p < entry->parameter_count; ++p)
            parameters[p] = p ? entry->parameters[p] : XR_LIR_ARRAY_REF;
        return lir_signature_matches(m, f, v, borrowed ? parameters : entry->parameters, entry->parameter_count,
            entry->result);
    }
    if (v->type != entry->result) return false;
    for (uint32_t p = 0; p < v->operand_count; ++p)
        if (f->values[v->operands[p] - 1].type != entry->parameters[0]) return false;
    return true;
}

XR_FUNC bool xr_lir_internal_array_instruction(const XrLirModule *m,
    const XrLirFunctionData *f, const XrLirInstructionView *v) {
    XrLirType element = xr_lir_internal_array_result(m, f, v);
    if (xr_lir_internal_array_type(v->type) && !xr_lir_internal_array_carrier(m, v->type, element)) return false;
    if (v->result && v->result <= f->value_count && f->values[v->result - 1].array_element != element) return false;
    if (v->op == XR_LIR_CALL || v->op == XR_LIR_INVOKE) return lir_array_call_shape(m, f, v);
    if (v->op == XR_LIR_CALL_INTRINSIC) return lir_array_intrinsic_call(m, f, v);
    if (v->op == XR_LIR_RET && f->result == XR_LIR_ARRAY)
        return v->operand_count == 1 &&
            f->values[v->operands[0] - 1].array_element == f->array_result;
    if (v->op == XR_LIR_CELL_WRITE && f->values[v->operands[0] - 1].type == XR_LIR_ARRAY_CELL)
        return f->values[v->operands[0] - 1].array_element == f->values[v->operands[1] - 1].array_element;
    if (v->op == XR_LIR_ARRAY_REF_WRITE)
        return f->values[v->operands[0] - 1].array_element == f->values[v->operands[1] - 1].array_element;
    return true;
}
