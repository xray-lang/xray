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

/* The physical owners that an explicit release ends. A Task handle has no
 * storage here and ends with its names. */
static bool lower_released_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return lower_managed_type(c, lower_type(c, type)) &&
        (!node || node->kind != XR_XIR_TYPE_TASK);
}

/* Ends HELD and leaves its slot empty. */
static bool lower_owner_drop(LowerFunction *f, uint32_t b, XrLirValue *held) {
    XrLirInstruction drop = {.op=lower_drop_operation(lower_value_type(f, *held)), .type=XR_LIR_UNIT,
        .operands=held, .operand_count=1, .source=lower_source(f->owner)};
    bool good = lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &drop));
    *held = (XrLirValue){0};
    return good;
}

/* What an edge carries for a cell that this way gave up: an owner that holds
 * nothing. The block behind it releases what the other ways bring. */
static bool lower_owner_empty(LowerFunction *f, XrLirBlock block, uint32_t cell, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirType type = f->cell_types[cell];
    if (!xr_lir_block_owner_type(c->module, type)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "Cell edge has no SSA state");
        return false;
    }
    const XrLirInstruction empty = {.op=XR_LIR_OWNER_EMPTY, .type=type,
        .bits=type == XR_LIR_ARRAY ? f->cell_elements[cell] : 0, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, block, &empty, output));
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
    if (!read || lower_grouped_operands(read->op) || !lower_operand_count(f->source, read)) return false;
    uint32_t from = read->args[0], place = lower_state_read(read->op) ? f->cell_for[from] :
        read->op == XR_XIR_PLACE_READ && f->array_places ? f->array_places[from] : UINT32_MAX;
    return (place != UINT32_MAX && f->current[place].id == id) || (from < f->value_count && f->values[from].id == id);
}

/* A binding that kept its storage gives up its content. The storage itself
 * follows its last use, and a later write fills it again. */
static bool lower_physical_release(LowerFunction *f, uint32_t b, uint32_t value, XrXirType element, bool perhaps) {
    XrLirValue cell = {0}, held = {0};
    if (!lower_released_type(f->owner, element) || lower_module_cell(f->owner, f->owner->function, value) != UINT32_MAX)
        return true;
    if (perhaps) {
        /* The edge of a way that made no storage has none to pass on, so each
         * way that did make it ends it there. */
        bool before = false;
        if (!lower_made_before(f, value, b, &before)) return false;
        if (!before) return true;
    }
    if (!lower_value(f, value, &cell)) return false;
    XrLirInstruction take = {.op=XR_LIR_CELL_TAKE, .type=lower_type(f->owner, element), .bits=perhaps,
        .operands=&cell, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[b], &take, &held)) &&
        lower_owner_drop(f, b, &held);
}

/* Whether VALUE is released before anything happens behind instruction I. */
static bool lower_ends_behind(const LowerFunction *f, uint32_t b, uint32_t i, uint32_t value) {
    const XrXirInstruction *next = &f->source->instructions[i + 1];
    const XrXirInstruction *end = f->source->instructions + f->source->blocks[b].first + f->source->blocks[b].count;
    while (next < end && next->op == XR_XIR_RELEASE && next->args[0] != value) ++next;
    return next < end && next->op == XR_XIR_RELEASE;
}

/* Whether the read of a binding at I hands its owner over: it is a take, or
 * the binding is released before anything else happens. */
static bool lower_read_takes(const LowerFunction *f, uint32_t b, uint32_t i) {
    const XrXirInstruction *read = &f->source->instructions[i];
    if (read->op != XR_XIR_CELL_READ && read->op != XR_XIR_LOCAL_READ) return read->op == XR_XIR_CELL_TAKE;
    return lower_ends_behind(f, b, i, read->args[0]);
}

/* The error at I keeps its representation under another static type. It takes
 * the owner over from one that ends here, and is one more owner otherwise. */
static bool lower_error_renamed(LowerFunction *f, uint32_t b, uint32_t i, XrLirValue *result) {
    uint32_t value = f->source->instructions[i].args[0];
    if (!lower_value(f, value, result)) return false;
    if (!lower_managed_type(f->owner, lower_value_type(f, *result))) return true;
    if (!lower_ends_behind(f, b, i, value)) return lower_managed_copy(f, b, *result, result);
    *lower_owner_slot(f, value) = f->values[value] = (XrLirValue){0};
    return true;
}

/* Ends the owner that stands for VALUE. SHARED tells the name of a Cell that closures share. */
static bool lower_release_owner(LowerFunction *f, uint32_t b, uint32_t value, bool shared) {
    XrLirValue *held = lower_owner_slot(f, value);
    /* A borrowed function value has no state of its own, and the end of an
     * earlier block, which is made last, can still name it. */
    if (held->id && lower_unowned_value(f, *held)) return true;
    if (!held->id || (!shared && lower_reads_binding(f, value, held->id))) {
        *held = (XrLirValue){0};
        return true;
    }
    return lower_owner_drop(f, b, held);
}

static bool lower_release(LowerFunction *f, uint32_t b, uint32_t i) {
    uint32_t value = f->source->instructions[i].args[0];
    const XrXirTypes *types = f->owner->source->types;
    XrXirType type = lower_error_operand(f->owner, f->source, value);
    if (lower_byte_length_elided_root(lower_byte_length_plan(f->owner), f->source, value)) return true;
    bool shared = lower_owned_cell(f->owner, f->owner->function, value);
    if (lower_released_place(f, value) && !shared) {
        uint32_t cell = f->cell_for[value];
        XrXirType element = xr_xir_type_is_cell(types, type) ? xr_xir_cell_element(types, type) : type;
        if (cell != UINT32_MAX) return lower_state_replace(f, b, cell, element, (XrLirValue){0});
        uint32_t first = f->source->blocks[b].first, before = i;
        while (before > first && f->source->instructions[before - 1].op == XR_XIR_RELEASE) --before;
        const XrXirInstruction *read = &f->source->instructions[before - (before > first)];
        /* That read took the owner already. */
        if (read->op == XR_XIR_CELL_READ && read->args[0] == value) return true;
        return lower_physical_release(f, b, value, element, f->source->instructions[i].immediate != 0);
    }
    /* A Cell that closures share gives up the name of this scope. */
    return (!shared && !lower_released_type(f->owner, type)) || lower_release_owner(f, b, value, shared);
}
