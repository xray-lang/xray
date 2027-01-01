/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_loans.inc.c - Bindings that lend their storage to one call
 *
 * KEY CONCEPT:
 *   A ref parameter needs the address of its argument, and a promoted binding
 *   or a field of an unfinished object has none. Its owner moves into a
 *   physical Cell in front of the call and back out on every way behind it, so
 *   the rest of the function keeps the owner as a plain state. Nothing else can
 *   name the binding meanwhile.
 */
/* The binding that argument A of OP borrows whole, or UINT32_MAX. */
static uint32_t lower_lent_binding(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op, uint32_t a) {
    if (lower_edits_in_cell(c, f, op)) return a ? UINT32_MAX : lower_operand_at(f, op, 0);
    if ((op->op != XR_XIR_CALL && op->op != XR_XIR_CALL_INDIRECT && op->op != XR_XIR_INVOKE &&
        op->op != XR_XIR_INVOKE_INDIRECT) || a >= op->args[1]) return UINT32_MAX;
    uint32_t argument = f->operands[op->args[0] + a], value = xr_xir_borrowed_binding(f, argument);
    /* A `ref` formal is passed on as it is. Its Array needs a Cell for that
     * time all the same when this function keeps it. */
    const bool passed = value < f->parameter_count && xr_xir_type_is_cell(c->source->types, f->parameters[value]);
    return value == argument && !passed && !lower_boxed(c, f, value) && lower_part(c, f, op, a) == UINT32_MAX ?
        UINT32_MAX : value;
}
/* The state whose owner argument A of OP needs in a Cell, or UINT32_MAX. */
static uint32_t lower_lent_state(const LowerFunction *f, const XrXirInstruction *op, uint32_t a, uint32_t *value) {
    const Lower *c = f->owner;
    *value = lower_lent_binding(c, f->source, op, a);
    return *value != UINT32_MAX && ((f->promoted_arrays && f->promoted_arrays[*value]) ||
        lower_unfinished_field(f->source, *value) || xr_lir_inline_ref_payload(c->module,
            lower_cell_type(c, lower_binding_contents(c, f->source, *value)))) ? f->cell_for[*value] : UINT32_MAX;
}
static bool lower_lends(const LowerFunction *f, const XrXirInstruction *op) {
    uint32_t value;
    uint32_t count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a)
        if (lower_lent_state(f, op, a, &value) != UINT32_MAX) return true;
    return false;
}
/* A call reads and replaces what it borrows. */
static void lower_loan_liveness(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    uint32_t value, count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t cell = lower_lent_state(f, op, a, &value);
        if (cell == UINT32_MAX) continue;
        size_t at = (size_t)b * f->cell_count + cell;
        if (!f->define[at]) f->use[at] = 1;
        f->define[at] = 1;
    }
}
/* Moves the owner of state CELL into a Cell that stands for binding VALUE. */
static bool lower_loan_open(LowerFunction *f, uint32_t b, uint32_t cell, uint32_t value) {
    Lower *c = f->owner;
    XrLirValue owner = f->current[cell];
    XR_CHECK(owner.id && !f->loans[cell].id, "an exclusive borrow finds the binding with its value");
    XrXirType contents = xr_xir_contents(c->source->types, xr_xir_operand_type(f->source, value));
    XrLirInstruction make = {.op=XR_LIR_CELL_NEW, .type=lower_cell_type(c, contents),
        .operands=&owner, .operand_count=1, .source=lower_source(c)};
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &make, &f->loans[cell])) ||
        (lower_managed_type(c, lower_value_type(f, owner)) && !lower_owner_drop(f, b, &owner))) return false;
    if (!f->boxes) f->boxes = lower_alloc(c, f->value_count, sizeof(*f->boxes));
    if (!f->boxes) return false;
    f->boxes[value] = lower_boxed(c, f->source, value) ? f->values[value] : (XrLirValue){0};
    f->values[value] = f->loans[cell];
    f->current[cell] = (XrLirValue){0};
    return true;
}
static bool lower_loans_open(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    uint32_t value, count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t cell = lower_lent_state(f, op, a, &value);
        if (cell != UINT32_MAX && !lower_loan_open(f, b, cell, value)) return false;
    }
    return true;
}
/* BLOCK takes the contents of state CELL back from the Cell they were lent in.
 * An integer has no owner to move, and its Cell belongs to the frame. */
static bool lower_loan_take(LowerFunction *f, XrLirBlock block, uint32_t cell, XrLirValue *owner) {
    const XrLirInstruction take = {.op=f->cell_types[cell] == XR_LIR_I64 ? XR_LIR_CELL_READ :
            XR_LIR_CELL_TAKE, .type=f->cell_types[cell],
        .operands=&f->loans[cell], .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, block, &take, owner));
}
/* Ends the loans of OP. A call that leaves over edges took them back there. */
static bool lower_loans_close(LowerFunction *f, uint32_t b, const XrXirInstruction *op, bool edges) {
    uint32_t value, count = lower_operand_count(f->owner, f->source, op);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t cell = lower_lent_state(f, op, a, &value);
        if (cell == UINT32_MAX) continue;
        if (!edges && !lower_loan_take(f, f->blocks[b], cell, &f->current[cell])) return false;
        if (edges) f->hosts[cell] = (LowerPathRoot){0};
        f->values[value] = f->boxes[value];
        f->loans[cell] = (XrLirValue){0};
    }
    if (edges) f->key_count = 0;
    return true;
}
