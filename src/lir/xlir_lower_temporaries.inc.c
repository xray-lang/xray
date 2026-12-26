/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_temporaries.inc.c - Owners that no Checked name holds
 *
 * KEY CONCEPT:
 *   Checked code releases what it names. Lowering one instruction can make
 *   further owners on the way to its result, and those end with it.
 */

/* A literal is part of the program, so Checked code owns no copy of it and
 * releases none. Whatever reads one makes the owner that it needs. */
static bool lower_literal(const LowerFunction *f, uint32_t id) {
    return id >= f->source->parameter_count && id < f->value_count &&
        f->source->instructions[id - f->source->parameter_count].op == XR_XIR_CONST_STRING;
}

static bool lower_literal_value(LowerFunction *f, XrLirBlock block, uint32_t id, XrLirValue *out) {
    Lower *c = f->owner;
    const XrXirInstruction *op = &f->source->instructions[id - f->source->parameter_count];
    const XrXirLiteral *input = &c->source->declarations->literals[op->immediate];
    XrLirLiteral literal = {0};
    if (!lower_build(c, xr_lir_add_literal(c->module, input->bytes, input->length, &literal))) return false;
    const XrLirInstruction owned = {.op=XR_LIR_STRING_LITERAL, .type=XR_LIR_STRING, .bits=literal.id,
        .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, block, &owned, out));
}

/* Whether a Checked value or a state of this block stands for ID. While a
 * binding is lent, the object that has it stands in the records of the loan. */
static bool lower_parts_hold(const LowerFunction *, uint32_t);
static bool lower_named(const LowerFunction *f, uint32_t id) {
    for (uint32_t v = 0; v < f->value_count; ++v) if (f->values[v].id == id) return true;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) if (f->current[cell].id == id) return true;
    return lower_parts_hold(f, id);
}

/* Ends the owners made after the first COUNT values that nothing names. */
static bool lower_temporaries_end(LowerFunction *f, uint32_t b, uint32_t count) {
    Lower *c = f->owner;
    uint32_t end = c->module->functions[f->function.id - 1].value_count;
    for (uint32_t id = count + 1; id <= end; ++id) {
        const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
        const XrLirValueData *value = &function->values[id - 1];
        XrLirValue owner = {c->module, f->function.id, id};
        if (value->held || value->block != f->blocks[b].id || !lower_managed_type(c, value->type) ||
            lower_unowned_value(f, owner) ||
            !xr_lir_internal_owner_open(c->module, function, &function->blocks[value->block - 1], id) ||
            lower_named(f, id)) continue;
        if (!lower_owner_drop(f, b, &owner)) return false;
    }
    return true;
}
