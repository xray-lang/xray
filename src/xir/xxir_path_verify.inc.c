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
    XrXirStatus status = xr_xir_compile_nominal_access(&context->remaining, context->module, context->location.function, parent, field, XR_XIR_NOMINAL_READ);
    if (status != XR_XIR_OK) return status;
    if (types->nominals->declarations) {
        const XrXirNominalDeclaration *declaration = &types->nominals->declarations[node->nominal.declaration];
        if (field >= declaration->field_count) return XR_XIR_BAD_STRUCTURE;
        return xr_xir_compile_type_substitution_matches(&context->remaining, types, node->nominal.arguments, node->nominal.argument_count, declaration->fields[field].type, op->type);
    }
    return field < node->nominal.field_count && node->nominal.fields[field] == op->type ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
/* A module binding starts in the initializer of its own module and nowhere else. */
static XrXirStatus path_initializes(const XrXirFunction *function, const VerifyContext *context, uint32_t root) {
    const XrXirDeclarations *d = context->module->declarations;
    if (!d || xr_xir_place_kind(function, root) != XR_XIR_PLACE_SLOT) return XR_XIR_BAD_VALUE;
    int64_t slot = function->instructions[root - function->parameter_count].immediate;
    if (slot < 0 || (uint64_t)slot >= d->slot_count) return XR_XIR_BAD_STRUCTURE;
    return d->modules[d->slots[slot].module].initializer == context->location.function ? XR_XIR_OK : XR_XIR_BAD_STRUCTURE;
}
/* An object lends what it keeps to the call that follows. No other instruction
 * sees the reference, so the loan ends with that call. */
static XrXirStatus path_lends_contents(const Graph *graph, const XrXirFunction *function,
    const XrXirTypes *types, uint32_t index) {
    uint32_t result = function->parameter_count + index;
    if (index + 1 >= function->instruction_count || graph->owner[index] != graph->owner[index + 1]) return XR_XIR_BAD_VALUE;
    const XrXirInstruction *use = &function->instructions[index + 1];
    if (use->op != XR_XIR_CALL_INDIRECT || use->args[1] != 1 || !function->operands ||
        use->args[0] >= function->operand_count || function->operands[use->args[0]] != result ||
        use->immediate < 0 || (uint64_t)use->immediate >= result) return XR_XIR_BAD_STRUCTURE;
    XrXirType reference = function->instructions[index].type;
    const XrXirTypeNode *signature = xr_xir_callable_signature(types, xr_xir_operand_type(function, (uint32_t)use->immediate));
    return signature && signature->parameter_count == 1 && signature->parameters &&
        signature->parameters[0].mode == XR_PARAM_REF && !signature->parameters[0].escaping &&
        signature->parameters[0].type == reference && signature->element == XR_XIR_NEVER &&
        !(signature->flags & (XR_XIR_CALLABLE_C_ABI | XR_XIR_CALLABLE_REST)) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
/* A loan is a view of one value. Whoever may write through it had to have the
 * right to write the place. */
static XrXirStatus path_loan_type(const XrXirFunction *function, VerifyContext *context,
    const XrXirInstruction *op, XrXirType parent) {
    const XrXirTypes *types = context->module->types;
    const XrXirTypeNode *loan = xr_xir_type_node(types, op->type);
    if (!xr_xir_type_is_view(types, op->type) || loan->element != parent || parent == XR_XIR_UNIT ||
        xr_xir_type_is_cell(types, parent)) return XR_XIR_BAD_TYPE;
    return loan->kind == XR_XIR_TYPE_MUT_SLICE ? place_write_authority(function, context, op->args[0]) : XR_XIR_OK;
}
static XrXirStatus path_uses(const Graph *graph, const XrXirFunction *function,
    VerifyContext *context, uint32_t index) {
    const XrXirInstruction *op = &function->instructions[index];
    const XrXirTypes *types = context->module->types;
    XrXirType parent = xr_xir_place_type(types, function, op->args[0]);
    if (xr_xir_place_kind(function, op->args[0]) == XR_XIR_PLACE_NONE &&
        !xr_xir_is_cell_root(types, function, op->args[0]))
        return op->op == XR_XIR_PLACE_READ || op->op == XR_XIR_PLACE_WRITE || op->op == XR_XIR_PLACE_INIT ? XR_XIR_BAD_TYPE : XR_XIR_BAD_VALUE;
    if (op->op == XR_XIR_PLACE_INIT) {
        XrXirStatus authority = path_initializes(function, context, op->args[0]);
        if (authority != XR_XIR_OK) return authority;
    }
    XrXirStatus status = role_operand(function, graph, context, index, 0, parent);
    if (status != XR_XIR_OK) return status;
    if (op->op == XR_XIR_PLACE_BORROW) {
        if (!xr_xir_type_is_cell(types, op->type) || xr_xir_cell_element(types, op->type) != parent ||
            xr_xir_type_is_cell(types, parent)) return XR_XIR_BAD_TYPE;
        /* A binding lends itself whole, so a capture and a `ref` argument name it. */
        if (xr_xir_place_is_binding(xr_xir_place_kind(function, xr_xir_lent_place(function, op->args[0])))) return XR_XIR_OK;
        if (xr_xir_place_is_contents(function, op->args[0])) return path_lends_contents(graph, function, types, index);
        if (parent == XR_XIR_UNIT || xr_xir_type_is_class(types, parent)) return XR_XIR_BAD_TYPE;
        /* Each step passed its own check, so only the root is left to find. */
        uint32_t id = op->args[0], depth = 0;
        for (; xr_xir_place_is_projection(xr_xir_place_kind(function, id));
            id = function->instructions[id - function->parameter_count].args[0])
            if (++depth > function->instruction_count) return XR_XIR_BAD_STRUCTURE;
        return depth && (xr_xir_place_kind(function, id) == XR_XIR_PLACE_OBJECT || xr_xir_is_root(types, function, id)) ?
            XR_XIR_OK : XR_XIR_BAD_VALUE;
    }
    if (op->op == XR_XIR_FIELD_PLACE) {
        /* An object keeps its identity, so a path to its fields starts at the object that was read. */
        if (xr_xir_type_is_class(types, parent) && xr_xir_place_kind(function, op->args[0]) != XR_XIR_PLACE_OBJECT)
            return XR_XIR_BAD_VALUE;
        return path_field_type(op, parent, context);
    }
    if (op->op == XR_XIR_PLACE_LOAN) return path_loan_type(function, context, op, parent);
    if (op->op == XR_XIR_LOAN_PLACE) {
        const XrXirInstruction *loan = op->args[1] < function->parameter_count ? NULL :
            &function->instructions[op->args[1] - function->parameter_count];
        /* One loan has one place, which it names from its first use to its last. */
        return op->type != parent ? XR_XIR_BAD_TYPE : !loan || loan->op != XR_XIR_PLACE_LOAN || loan->args[0] != op->args[0] ?
            XR_XIR_BAD_VALUE : role_operand(function, graph, context, index, 1, loan->type);
    }
    if (op->op == XR_XIR_UNWRAP_PLACE)
        return xr_xir_type_is_nullable(types, parent) && xr_xir_nullable_element(types, parent) == op->type &&
            op->type != XR_XIR_UNIT ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    if (op->op == XR_XIR_INDEX_PLACE) {
        bool map = xr_xir_type_is_map(types, parent);
        if (!map && !xr_xir_type_is_array(types, parent)) return XR_XIR_BAD_TYPE;
        XrXirType element = map ? xr_xir_map_element(types, parent) : xr_xir_array_element(types, parent);
        if (element != op->type) return XR_XIR_BAD_TYPE;
        return role_operand(function, graph, context, index, 1, map ? xr_xir_map_key(types, parent) : XR_XIR_I64);
    }
    if (op->op == XR_XIR_PLACE_READ) return op->type == parent ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    return operand_count(function, op, context->module) == 1 ? XR_XIR_OK :
        role_operand(function, graph, context, index, 1, parent);
}
