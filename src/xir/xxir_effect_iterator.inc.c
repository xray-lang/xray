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
/* Nothing says which generator, if any, made the Iterator that NODE stands
 * for, so a step of it may wait and may use any variable. */
static bool effect_iterator_opaque_seed(EffectCheckBuild *build, uint32_t node, uint32_t instruction) {
    effect_check_suspend_seed(build->roots, node, instruction, XIR_WAIT_ITERATOR);
    return !build->roots->module_access ||
        (effect_module_seed(build, node, EFFECT_MODULE_ACCESS, EFFECT_MODULE_UNKNOWN, 0, instruction) &&
            effect_module_seed(build, node, EFFECT_MODULE_WRITE, EFFECT_MODULE_UNKNOWN, 0, instruction));
}

/* INSTRUCTION uses the Iterator that ALIAS leads to. */
static void effect_iterator_receiver(EffectCheckAlias *alias, XrXirOp op, uint32_t instruction) {
    alias->module_transfer = EFFECT_MODULE_TRANSFER_EXECUTE;
    alias->suspension = xr_xir_op_advances_iterator(op);
    alias->instruction = instruction;
}

static bool effect_iterator_parameter_seed(EffectCheckBuild *build, uint32_t f, uint32_t p, XrXirType type) {
    const XrXirTypes *types = build->module->types;
    EffectCheckFunction row = build->roots->function[f];
    if (effect_iterator_type(types, type))
        effect_check_suspend_seed(build->roots, row.first + p, UINT32_MAX, XIR_WAIT_ITERATOR);
    else if (effect_iterator_type(types, xr_xir_contents(types, type)))
        return effect_iterator_opaque_seed(build, row.contents + p, UINT32_MAX);
    return true;
}

/* The contents of a variable are known only while every later use of it stays
 * an ordinary read or write. */
static bool effect_iterator_seed(EffectCheckBuild *build, uint32_t f, uint32_t i, const XrXirInstruction *op) {
    const XrXirTypes *types = build->module->types;
    const XrXirFunction *body = &build->module->functions[f];
    EffectCheckFunction row = build->roots->function[f];
    uint32_t value = row.parameters + i;
    if (!effect_iterator_type(types, xr_xir_contents(types, op->type)) || xr_xir_op_borrows_binding(body, op)) return true;
    XrXirPlaceKind place = xr_xir_place_op_kind(op->op);
    if (place == XR_XIR_PLACE_LOCAL) return build->iterator_bindings = true;
    if (place != XR_XIR_PLACE_NONE || !effect_iterator_type(types, op->type))
        return effect_iterator_opaque_seed(build, row.contents + value, i);
    switch (op->op) {
    case XR_XIR_PLACE_READ: case XR_XIR_PLACE_TAKE:
        if (xr_xir_op_reads_constant(build->module->declarations, body, op)) break;
        return true;
    case XR_XIR_STRING_RUNES: case XR_XIR_GENERATOR_NEW:
    case XR_XIR_COPY: case XR_XIR_OWNED_RETAIN: case XR_XIR_VALUE_TAKE: case XR_XIR_PHI: return true;
    default: break;
    }
    return effect_iterator_opaque_seed(build, row.first + value, i);
}

/* A capture, a ref argument or a part of a path can replace the Iterator
 * without a write in this body, so a variable that is used in any other way
 * holds an opaque producer. */
static bool effect_iterator_escape_seed(EffectCheckBuild *build, uint32_t f) {
    const XrXirTypes *types = build->module->types;
    const XrXirFunction *body = &build->module->functions[f];
    EffectCheckFunction row = build->roots->function[f];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        if (!effect_check_poll(build)) return false;
        const XrXirInstruction *op = &body->instructions[i];
        /* The uses of a reference to a whole variable name the variable. */
        if (xr_xir_op_borrows_binding(body, op)) continue;
        uint32_t count = xir_instruction_operand_count(body, op, build->module), first = 0, step = 1;
        const uint32_t *operands = op->args;
        switch (op->op) {
        case XR_XIR_PLACE_READ: case XR_XIR_PLACE_TAKE: case XR_XIR_PLACE_WRITE: case XR_XIR_RELEASE: first = 1; break;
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
        for (uint32_t a = first; a < count; a += step) {
            if (operands[a] >= row.values) continue;
            uint32_t binding = xr_xir_borrowed_binding(body, operands[a]);
            if (xr_xir_place_kind(body, binding) == XR_XIR_PLACE_LOCAL &&
                effect_iterator_type(types, xr_xir_contents(types, xr_xir_operand_type(body, binding))) &&
                !effect_iterator_opaque_seed(build, row.contents + binding, i)) return false;
        }
    }
    return true;
}
