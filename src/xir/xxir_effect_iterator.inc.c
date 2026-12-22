/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_iterator.inc.c - Suspension carried by Iterator values
 *
 * KEY CONCEPT:
 *   A pull suspends exactly when a producer that reaches its receiver may.
 *   The Iterator type names an element, never a producer, so the effect
 *   travels with the value over the ordinary flow edges. A String cursor scans
 *   immutable UTF-8 in place and carries none. A generator carries its body's
 *   effect over its creation call. Every other producer is opaque.
 */
static bool effect_iterator_type(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_ITERATOR;
}

static bool effect_iterator_cell(const XrXirTypes *types, XrXirType type) {
    return xr_xir_type_is_cell(types, type) &&
        effect_iterator_type(types, xr_xir_cell_element(types, type));
}

/* Closing releases the producer without resuming it. */
static bool effect_iterator_pull(XrXirOp op) {
    return op == XR_XIR_ITERATOR_HAS_NEXT || op == XR_XIR_ITERATOR_NEXT || op == XR_XIR_ITERATOR_NTH;
}

static void effect_iterator_parameter_seed(EffectCheckBuild *build, uint32_t f, uint32_t p, XrXirType type) {
    EffectCheckFunction row = build->roots->function[f];
    if (effect_iterator_type(build->module->types, type))
        effect_check_suspend_seed(build->roots, row.first + p, 2, UINT32_MAX);
    else if (effect_iterator_cell(build->module->types, type))
        effect_check_suspend_seed(build->roots, row.contents + p, 2, UINT32_MAX);
}

/* Returns whether the instruction creates a Cell whose contents are known only
 * while every later use of the Cell stays an ordinary read or write. */
static bool effect_iterator_seed(EffectCheckBuild *build, uint32_t f, uint32_t i, const XrXirInstruction *op) {
    const XrXirTypes *types = build->module->types;
    EffectCheckFunction row = build->roots->function[f];
    if (effect_iterator_type(types, op->type)) {
        switch (op->op) {
        case XR_XIR_STRING_RUNES: case XR_XIR_GENERATOR_NEW:
        case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_LOCAL_NEW: case XR_XIR_LOCAL_READ:
        case XR_XIR_OWNED_LOCAL_NEW: case XR_XIR_OWNED_LOCAL_READ: case XR_XIR_CELL_READ:
        case XR_XIR_CELL_TAKE: case XR_XIR_VALUE_TAKE: case XR_XIR_PHI: break;
        default: effect_check_suspend_seed(build->roots, row.first + row.parameters + i, 2, i); break;
        }
        return false;
    }
    if (!effect_iterator_cell(types, op->type)) return false;
    if (op->op == XR_XIR_CELL_NEW || op->op == XR_XIR_CELL_NEW_TAKE) return true;
    effect_check_suspend_seed(build->roots, row.contents + row.parameters + i, 2, i);
    return false;
}

/* A capture, ref argument or place can replace the Iterator without a write in
 * this body, so a Cell that leaves its body holds an opaque producer. */
static bool effect_iterator_escape_seed(EffectCheckBuild *build, uint32_t f) {
    const XrXirFunction *body = &build->module->functions[f];
    EffectCheckFunction row = build->roots->function[f];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (!effect_check_poll(build)) return false;
        const XrXirInstruction *op = &body->instructions[i];
        uint32_t count = xir_instruction_operand_count(body, op, build->module), first = 0, step = 1;
        const uint32_t *operands = op->args;
        switch (op->op) {
        case XR_XIR_CELL_READ: case XR_XIR_CELL_TAKE: case XR_XIR_CELL_WRITE:
        case XR_XIR_CELL_WRITE_TAKE: case XR_XIR_CELL_LOCAL_WRITE: first = 1; break;
        case XR_XIR_PHI: first = 1; step = 2; break;
        default: break;
        }
        if (xr_xir_op_uses_operand_table(op->op) && count) {
            if (op->args[0] > body->operand_count || count > body->operand_count - op->args[0]) {
                build->status = XR_XIR_BAD_STRUCTURE;
                return false;
            }
            operands = &body->operands[op->args[0]];
        }
        for (uint32_t a = first; a < count; a += step)
            if (operands[a] < row.values &&
                effect_iterator_cell(build->module->types, xr_xir_operand_type(body, operands[a])))
                effect_check_suspend_seed(build->roots, row.contents + operands[a], 2, i);
    }
    return true;
}
