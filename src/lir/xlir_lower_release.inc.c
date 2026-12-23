/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_release.inc.c - An explicit release ends one physical owner
 *
 * KEY CONCEPT:
 *   Checked XIR says where an owner ends. The block end only retires what no
 *   release named. A value that a direct form never made owns nothing here.
 */

/* The physical owners that an explicit release ends. Tasks, functions and
 * iterators still follow their own scopes. */
static bool lower_released_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return lower_managed_type(c, lower_type(c, type)) && (!node || (node->kind != XR_XIR_TYPE_TASK &&
        node->kind != XR_XIR_TYPE_CALLABLE && node->kind != XR_XIR_TYPE_ITERATOR));
}

/* Ends HELD and leaves its slot empty. */
static bool lower_owner_drop(LowerFunction *f, uint32_t b, XrLirValue *held) {
    XrLirInstruction drop = {.op=lower_drop_operation(lower_value_type(f, *held)), .type=XR_LIR_UNIT,
        .operands=held, .operand_count=1, .source=lower_source(f->owner)};
    bool good = lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &drop));
    *held = (XrLirValue){0};
    return good;
}

/* An operation that read BINDING for itself ends that snapshot, so the next
 * write finds one owner less. */
static bool lower_snapshot_end(LowerFunction *f, uint32_t b, XrLirValue binding, XrLirValue snapshot) {
    return snapshot.id == binding.id || lower_owner_drop(f, b, &snapshot);
}

/* A binding takes its next owner before the previous one ends. */
static bool lower_state_replace(LowerFunction *f, uint32_t b, uint32_t cell, XrXirType type, XrLirValue next) {
    XrLirValue previous = f->current[cell];
    f->current[cell] = next;
    return !previous.id || !lower_released_type(f->owner, type) || lower_owner_drop(f, b, &previous);
}

/* Assigns an owner of its own to a promoted binding. The binding changes only
 * after that owner crossed the success edge, so a landing sees the old one. */
static bool lower_state_assign(LowerFunction *f, uint32_t b, uint32_t cell, uint32_t value) {
    XrLirValue input = {0}, next = {0};
    return lower_value(f, value, &input) && lower_managed_copy(f, b, input, &next) &&
        lower_fail_runtime_forward(f, b, &next, 1) &&
        lower_state_replace(f, b, cell, xr_xir_operand_type(f->source, value), next);
}

/* A direct form can read a binding without taking an owner of its own. */
static bool lower_reads_binding(const LowerFunction *f, uint32_t value, uint32_t id) {
    const XrXirInstruction *read = lower_place_definition(f->source, value);
    if (!read || lower_grouped_operands(read->op)) return false;
    uint32_t from = read->args[0], place = lower_state_read(read->op) ? f->cell_for[from] :
        read->op == XR_XIR_PLACE_READ && f->array_places ? f->array_places[from] : UINT32_MAX;
    return (place != UINT32_MAX && f->current[place].id == id) || (from < f->value_count && f->values[from].id == id);
}

static bool lower_release(LowerFunction *f, uint32_t b, uint32_t i) {
    uint32_t value = f->source->instructions[i].args[0];
    const XrXirTypes *types = f->owner->source->types;
    XrXirType type = xr_xir_operand_type(f->source, value);
    if (xr_xir_type_is_cell(types, type)) {
        uint32_t cell = f->cell_for[value];
        if (cell == UINT32_MAX) return lower_unsupported(f->owner, "release of an observed binding");
        return lower_state_replace(f, b, cell, xr_xir_cell_element(types, type), (XrLirValue){0});
    }
    if (!lower_released_type(f->owner, type)) return true;
    uint32_t state = f->array_values ? f->array_values[value] : UINT32_MAX;
    XrLirValue *held = state == UINT32_MAX ? &f->values[value] : &f->current[state];
    if (!held->id || lower_reads_binding(f, value, held->id)) {
        *held = (XrLirValue){0};
        return true;
    }
    return lower_owner_drop(f, b, held);
}
