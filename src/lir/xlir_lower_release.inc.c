/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_release.inc.c - An explicit release ends one physical owner
 *
 * KEY CONCEPT:
 *   Checked XIR says where an owner ends. The end of a block only checks that
 *   nothing stays open. A value that a direct form never made owns nothing.
 */

/* The cleanups of a generator can reach the variables of the modules and all
 * that is behind them, and they find each of these whole. No binding of a
 * function is in their reach. */
static bool lower_edits_visible(const Lower *c) {
    return c->iterators.cleanups && c->state_layout.slot_count;
}
/* Whether an edit of such CONTENTS can end a generator. */
static bool lower_edit_closes(Lower *c, XrXirType contents) {
    return lower_edits_visible(c) &&
        xr_lir_internal_type_closes(c->module, lower_type(c, contents), lower_array_element(c, contents));
}
static bool lower_edit_mark(LowerFunction *f, XrLirBlock block, bool marked, bool open) {
    const XrLirInstruction mark = {.op=XR_LIR_EDIT_MARK, .type=XR_LIR_UNIT, .bits=open, .source=lower_source(f->owner)};
    return !marked || lower_build(f->owner, xr_lir_emit_effect(f->owner->module, block, &mark));
}

/* Ends HELD and leaves its slot empty. */
static bool lower_block_drop(LowerFunction *f, XrLirBlock block, XrLirValue *held) {
    XrLirInstruction drop = {.op=lower_drop_operation(lower_value_type(f, *held)), .type=XR_LIR_UNIT,
        .operands=held, .operand_count=1, .source=lower_source(f->owner)};
    bool good = lower_build(f->owner, xr_lir_emit_effect(f->owner->module, block, &drop));
    *held = (XrLirValue){0};
    return good;
}
static bool lower_owner_drop(LowerFunction *f, uint32_t b, XrLirValue *held) {
    return lower_block_drop(f, f->blocks[b], held);
}

/* What an edge carries for a cell that this way gave up: an owner that holds
 * nothing. The block behind it releases what the other ways bring. */
static bool lower_empty_value(Lower *c, XrLirBlock block, XrLirType type, XrLirType element, XrLirValue *output) {
    if (!xr_lir_block_owner_type(c->module, type)) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "Cell edge has no SSA state");
        return false;
    }
    const XrLirInstruction empty = {.op=XR_LIR_OWNER_EMPTY, .type=type,
        .bits=type == XR_LIR_ARRAY ? element : 0, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, block, &empty, output));
}
static bool lower_owner_empty(LowerFunction *f, XrLirBlock block, uint32_t cell, XrLirValue *output) {
    return lower_empty_value(f->owner, block, f->cell_types[cell], f->cell_elements[cell], output);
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

/* A direct form can read a binding without taking an owner of its own. What
 * takes the owner has it under a new name. */
static bool lower_reads_binding(const LowerFunction *f, uint32_t value, uint32_t id) {
    const XrXirInstruction *read = lower_place_definition(f->source, value);
    if (!read || read->op == XR_XIR_VALUE_TAKE || read->op == XR_XIR_PLACE_TAKE || lower_grouped_operands(read->op) || !lower_operand_count(f->owner, f->source, read)) return false;
    uint32_t from = read->args[0], place = lower_state_read(f->source, read) ? f->cell_for[from] :
        read->op == XR_XIR_PLACE_READ && f->array_places ? f->array_places[from] : UINT32_MAX;
    return (place != UINT32_MAX && f->current[place].id == id) || (from < f->value_count && f->values[from].id == id);
}

/* A binding that kept its storage gives up its content. The storage itself
 * follows its last use, and a later write fills it again. */
static bool lower_physical_release(LowerFunction *f, uint32_t b, uint32_t value, XrXirType element, bool perhaps) {
    XrLirValue cell = {0}, held = {0};
    if (f->frame_bindings && f->frame_bindings[value] &&
        xr_xir_type_is_fixed_array(f->owner->source->types, element)) {
        if (!lower_value(f, value, &cell)) return false;
        const XrLirInstruction drop = {.op=XR_LIR_VALUE_CELL_DROP, .type=XR_LIR_UNIT,
            .operands=&cell, .operand_count=1, .source=lower_source(f->owner)};
        return lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &drop));
    }
    if (!lower_released_type(f->owner, element)) return true;
    if (!lower_value(f, value, &cell)) return false;
    XrLirInstruction take = {.op=XR_LIR_CELL_TAKE, .type=lower_type(f->owner, element), .bits=perhaps,
        .operands=&cell, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[b], &take, &held)) &&
        lower_owner_drop(f, b, &held);
}

/* The storage type of the binding that instruction OP makes, or invalid for
 * a binding without storage of its own. */
static XrLirType lower_storage_type(const LowerFunction *f, const XrXirInstruction *op) {
    Lower *c = f->owner;
    uint32_t value = f->source->parameter_count + (uint32_t)(op - f->source->instructions);
    if (op->op != XR_XIR_LOCAL_NEW) return XR_LIR_TYPE_INVALID;
    XrXirType contents = lower_binding_contents(c, f->source, value);
    XrLirType type = lower_cell_type(c, contents);
    if (lower_managed_storage(f, op)) return lower_array_element(c, contents) ? XR_LIR_ARRAY_CELL : type;
    if (!lower_binding_storage(f, op)) return XR_LIR_TYPE_INVALID;
    if (xr_xir_type_is_fixed_array(c->source->types, contents)) return type;
    return lower_owned_cell(c, c->function, value) ? lower_owned_cell_type(c, op->type) : XR_LIR_I64_CELL;
}

/* A release can stand where some way in made no storage for its binding. The
 * function then starts with empty storage, and the binding fills it. */
static bool lower_early_storage(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    c->block = 0;
    c->instruction = UINT32_MAX;
    for (uint32_t b = 0; b < source->block_count; ++b)
        for (uint32_t i = source->blocks[b].first; f->reachable[b] && i < source->blocks[b].first + source->blocks[b].count; ++i) {
            const XrXirInstruction *op = &source->instructions[i];
            if (op->op != XR_XIR_RELEASE || !op->immediate || op->args[0] < source->parameter_count) continue;
            uint32_t value = op->args[0];
            const XrXirInstruction *made = &source->instructions[value - source->parameter_count];
            XrLirType type = lower_storage_type(f, made);
            if (!type || f->values[value].id || lower_owned_cell(c, c->function, value)) continue;
            XrXirType element = lower_binding_contents(c, source, value);
            bool before = false;
            if (!lower_released_type(c, element)) continue;
            if (!lower_made_before(f, value, b, &before)) return false;
            if (before) continue;
            XrLirValue empty = {0};
            if (!lower_empty_value(c, f->blocks[0], lower_type(c, element), lower_array_element(c, element), &empty)) return false;
            const XrLirInstruction storage = {.op=XR_LIR_CELL_NEW, .type=type, .operands=&empty, .operand_count=1,
                .source=lower_source(c)};
            if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[0], &storage, &f->values[value])) ||
                !lower_owner_drop(f, 0, &empty)) return false;
        }
    return true;
}

/* Makes the storage of a binding from VALUE, or fills what the function
 * started with. */
static bool lower_storage_make(LowerFunction *f, uint32_t b, const XrXirInstruction *op, XrLirType type) {
    Lower *c = f->owner;
    uint32_t result = f->source->parameter_count + (uint32_t)(op - f->source->instructions);
    XrLirValue operands[2] = {f->values[result], {0}};
    if (!lower_stored_owner(f, b, op, 0, &operands[1])) return false;
    bool fills = operands[0].id != 0;
    const XrLirInstruction make = {.op=fills ? XR_LIR_CELL_WRITE :
            xr_lir_class_payload(c->module, type, NULL) ? XR_LIR_CLASS_NEW : XR_LIR_CELL_NEW, .type=fills ? XR_LIR_UNIT : type,
        .operands=fills ? operands : &operands[1], .operand_count=fills ? 2u : 1u, .source=lower_source(c)};
    return lower_build(c, fills ? xr_lir_emit_effect(c->module, f->blocks[b], &make) :
        xr_lir_emit_value(c->module, f->blocks[b], &make, &f->values[result])) &&
        lower_stored_release(f, b, op, operands[1]);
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
    if (read->op == XR_XIR_PLACE_TAKE) return true;
    return lower_state_read(f->source, read) && lower_ends_behind(f, b, i, read->args[0]);
}

/* The error at I keeps its representation under another static type. It takes
 * the owner over from one that ends here, and is one more owner otherwise. */
static bool lower_error_renamed(LowerFunction *f, uint32_t b, uint32_t i, XrLirValue *result) {
    uint32_t value = f->source->instructions[i].args[0];
    if (!lower_value(f, value, result)) return false;
    if (!lower_managed_type(f->owner, lower_value_type(f, *result))) return true;
    if (!lower_ends_behind(f, b, i, value)) return lower_managed_copy(f, b, *result, result);
    *lower_owner_slot(f, value) = (XrLirValue){0};
    return true;
}

/* Finds the tasks whose only use is one await, and the blocks with one way in. */
static bool lower_task_waits(LowerFunction *f) {
    const XrXirFunction *body = f->source;
    LowerTaskWaits *waits = &f->waits;
    if (waits->entries) return true;
    waits->awaits = lower_alloc(f->owner, f->value_count, sizeof(*waits->awaits));
    waits->entries = lower_alloc(f->owner, body->block_count, sizeof(*waits->entries));
    uint8_t *used = lower_alloc(f->owner, f->value_count, sizeof(*used));
    uint8_t *entered = lower_alloc(f->owner, body->block_count, sizeof(*entered));
    bool good = waits->awaits && waits->entries && used && entered;
    for (uint32_t i = 0; good && i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        if (op->op == XR_XIR_RELEASE) continue;
        uint32_t count = xir_instruction_operand_count(body, op, f->owner->source), stride = op->op == XR_XIR_PHI ? 2u : 1u;
        for (uint32_t a = stride - 1; a < count; a += stride) {
            uint32_t value = lower_operand_at(body, op, a);
            waits->awaits[value] = op->op == XR_XIR_TASK_AWAIT && !used[value] ? i + 1 : 0;
            used[value] = 1;
        }
    }
    for (uint32_t b = 0; good && b < body->block_count; ++b) {
        if (!f->reachable[b]) continue;
        const XrXirInstruction *term = lower_term(f->owner, body, b);
        for (uint32_t e = 0; e < lower_edge_count(f->owner, body, term); ++e) {
            uint32_t target = term->targets[e];
            waits->entries[target] = entered[target] ? 0 : b + 1;
            entered[target] = 1;
        }
    }
    xr_free(entered);
    xr_free(used);
    return good;
}

/* Whether every way to block B passed the only use of the task VALUE, an
 * await that ended. Its record then no longer needs the reference that the
 * result holds. */
static bool lower_task_delivered(LowerFunction *f, uint32_t b, uint32_t value, bool *delivered) {
    const XrXirTypes *types = f->owner->source->types;
    *delivered = false;
    if (value < f->source->parameter_count || (f->unwind.sources && f->unwind.sources[b])) return true;
    const XrXirInstruction *spawn = &f->source->instructions[value - f->source->parameter_count];
    if (!xr_xir_op_is_spawn(spawn->op) || (!lower_task_wraps(f->owner, spawn->type) &&
            !xr_xir_type_is_owned(types, xr_xir_task_element(types, spawn->type)))) return true;
    if (!lower_task_waits(f)) return false;
    const uint32_t await = f->waits.awaits[value];
    for (uint32_t n = 0; await && n < f->ordered && f->waits.entries[b]; ++n) {
        b = f->waits.entries[b] - 1;
        const XrXirBlock *block = &f->source->blocks[b];
        if (await == block->first + block->count) return *delivered = true;
    }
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
    if (!xr_lir_task_handle(f->owner->module, lower_value_type(f, *held))) return lower_owner_drop(f, b, held);
    bool delivered = false;
    if (!lower_task_delivered(f, b, value, &delivered)) return false;
    const XrLirInstruction drop = {.op=XR_LIR_VALUE_DROP, .type=XR_LIR_UNIT, .operands=held, .operand_count=1,
        .bits=delivered ? XR_LIR_RELEASE_DELIVERED : 0, .source=lower_source(f->owner)};
    bool good = lower_build(f->owner, xr_lir_emit_effect(f->owner->module, f->blocks[b], &drop));
    *held = (XrLirValue){0};
    return good;
}

static bool lower_release(LowerFunction *f, uint32_t b, uint32_t i) {
    uint32_t value = f->source->instructions[i].args[0];
    const XrXirTypes *types = f->owner->source->types;
    XrXirType type = lower_error_operand(f->owner, f->source, value);
    const uint32_t slot = lower_module_slot(f->owner, f->owner->function, value);
    if (slot != UINT32_MAX) return lower_slot_release(f, b, slot, false);
    if (lower_byte_length_elided_root(lower_byte_length_plan(f->owner), f->source, value)) return true;
    bool shared = lower_owned_cell(f->owner, f->owner->function, value);
    if (lower_released_place(f, value) && !shared) {
        uint32_t cell = f->cell_for[value];
        XrXirType element = xr_xir_contents(types, type);
        if (cell != UINT32_MAX) return lower_state_replace(f, b, cell, element, (XrLirValue){0});
        uint32_t first = f->source->blocks[b].first, before = i;
        while (before > first && f->source->instructions[before - 1].op == XR_XIR_RELEASE) --before;
        const XrXirInstruction *read = &f->source->instructions[before - (before > first)];
        /* That read took the owner already. */
        if (read->op == XR_XIR_PLACE_READ && read->args[0] == value &&
            lower_released_type(f->owner, element)) return true;
        return lower_physical_release(f, b, value, element, f->source->instructions[i].immediate != 0);
    }
    /* A Cell that closures share gives up the name of this scope. */
    return (!shared && !lower_released_type(f->owner, type)) || lower_release_owner(f, b, value, shared);
}
