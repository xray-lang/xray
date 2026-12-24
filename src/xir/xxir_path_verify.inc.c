/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_path_verify.inc.c - Typed logical projection admission
 */
static XrXirStatus path_field_type(const XrXirInstruction *op,
    XrXirType parent, VerifyContext *context) {
    const XrXirTypes *types = context->module->types;
    const XrXirTypeNode *node = xr_xir_type_node(types, parent);
    if (!node || (!xr_xir_type_is_struct(types, parent) && !xr_xir_type_is_class(types, parent)) ||
        op->immediate < 0 || (uint64_t)op->immediate > UINT32_MAX) return XR_XIR_BAD_TYPE;
    uint32_t field = (uint32_t)op->immediate;
    XrXirStatus status = xir_nominal_result_access(&context->remaining, context->module, context->location.function, parent, field, XR_XIR_NOMINAL_READ, &context->result_access);
    if (status != XR_XIR_OK) return status;
    if (types->nominals->declarations) {
        const XrXirNominalDeclaration *declaration = &types->nominals->declarations[node->nominal.declaration];
        if (field >= declaration->field_count) return XR_XIR_BAD_STRUCTURE;
        return xr_xir_compile_type_substitution_matches(&context->remaining, types, node->nominal.arguments, node->nominal.argument_count, declaration->fields[field].type, op->type);
    }
    return field < node->nominal.field_count && node->nominal.fields[field] == op->type ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
static XrXirStatus path_uses(const Graph *graph, const XrXirFunction *function,
    VerifyContext *context, uint32_t index) {
    const XrXirInstruction *op = &function->instructions[index];
    XrXirType parent = xr_xir_operand_type(function, op->args[0]);
    if (xr_xir_op_reads_cell(function, op)) {
        if (!xr_xir_type_is_cell(context->module->types, parent) ||
            xr_xir_cell_element(context->module->types, parent) != op->type) return XR_XIR_BAD_TYPE;
        return value_use(function, graph, index, op->args[0], parent);
    }
    if (xr_xir_op_writes_cell(function, op)) {
        if (!xr_xir_type_is_cell(context->module->types, parent)) return XR_XIR_BAD_TYPE;
        XrXirStatus status = value_use(function, graph, index, op->args[0], parent);
        return status != XR_XIR_OK || xr_xir_cell_is_unit(context->module->types, parent) ? status :
            role_operand(function, graph, context, index, 1, xr_xir_cell_element(context->module->types, parent));
    }
    if (xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_NONE) return XR_XIR_BAD_VALUE;
    XrXirStatus status = role_operand(function, graph, context, index, 0, parent);
    if (status != XR_XIR_OK) return status;
    if (op->op == XR_XIR_PLACE_BORROW) {
        const XrXirTypes *types = context->module->types;
        if (!xr_xir_type_is_cell(types, op->type) || xr_xir_cell_element(types, op->type) != parent ||
            parent == XR_XIR_UNIT || xr_xir_type_is_class(types, parent) ||
            xr_xir_type_is_cell(types, parent)) return XR_XIR_BAD_TYPE;
        uint32_t id = op->args[0], depth = 0;
        for (;;) {

            XrXirPlaceKind kind = xr_xir_place_kind(function, id);
            if (kind != XR_XIR_PLACE_FIELD && kind != XR_XIR_PLACE_INDEX)
                return depth && (kind == XR_XIR_PLACE_CELL || kind == XR_XIR_PLACE_OBJECT) ?
                    XR_XIR_OK : XR_XIR_BAD_VALUE;
            if (++depth > function->instruction_count) return XR_XIR_BAD_STRUCTURE;
            const XrXirInstruction *step = &function->instructions[id-function->parameter_count];
            XrXirType container = xr_xir_operand_type(function, step->args[0]);
            bool object_root = kind == XR_XIR_PLACE_FIELD &&
                xr_xir_place_kind(function, step->args[0]) == XR_XIR_PLACE_OBJECT &&
                xr_xir_type_is_class(types, container);
            if (kind == XR_XIR_PLACE_FIELD ? (!xr_xir_type_is_struct(types, container) && !object_root) :
                (!xr_xir_type_is_array(types, container) && !xr_xir_type_is_map(types, container))) return XR_XIR_BAD_TYPE;
            /* Each producer already passed the same typed field/index checker.
             * This walk only restricts descriptor roots and identity boundaries. */
            id = step->args[0];
        }
    }
    if (op->op == XR_XIR_FIELD_PLACE) return path_field_type(op, parent, context);
    if (op->op == XR_XIR_INDEX_PLACE) {
        const XrXirTypes *types = context->module->types;
        bool map = xr_xir_type_is_map(types, parent);
        if (!map && !xr_xir_type_is_array(types, parent)) return XR_XIR_BAD_TYPE;
        XrXirType element = map ? xr_xir_map_element(types, parent) : xr_xir_array_element(types, parent);
        if (element != op->type) return XR_XIR_BAD_TYPE;
        return role_operand(function, graph, context, index, 1, map ? xr_xir_map_key(types, parent) : XR_XIR_I64);
    }
    if (op->op == XR_XIR_PLACE_READ) return op->type == parent ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    return role_operand(function, graph, context, index, 1, parent);
}
