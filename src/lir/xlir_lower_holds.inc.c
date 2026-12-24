/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_holds.inc.c - Which blocks can hold the owner of a binding
 *
 * KEY CONCEPT:
 *   A release of what is perhaps held also names owners that some ways to it
 *   never made, and so does a write that ends what a binding held. Liveness
 *   alone would ask every block in front of such a way for one. A block that
 *   no way enters with the owner has nothing to pass on, and the edge out of
 *   it carries an empty one.
 */
/* The physical owners that an explicit release ends. A Task handle has no
 * storage here and ends with its names. */
static bool lower_released_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return lower_managed_type(c, lower_type(c, type)) &&
        (!node || node->kind != XR_XIR_TYPE_TASK);
}

static uint32_t lower_value_cell(const LowerFunction *f, uint32_t value) {
    uint32_t cell = f->array_values ? f->array_values[value] : UINT32_MAX;
    return cell != UINT32_MAX ? cell : f->cell_for[value];
}

/* Whether a release of VALUE ends what a place of this function holds. */
static bool lower_released_place(const LowerFunction *f, uint32_t value) {
    return xr_xir_type_is_cell(f->owner->source->types, xr_xir_operand_type(f->source, value)) ||
        xr_xir_place_kind(f->source, value) == XR_XIR_PLACE_LOCAL;
}

/* Whether OP gives a promoted binding its next owner. The previous one ends
 * there, so it has to reach that write. */
static bool lower_replaces(const LowerFunction *f, const XrXirInstruction *op) {
    bool place = op->op == XR_XIR_PLACE_WRITE && f->array_places && f->array_places[op->args[0]] != UINT32_MAX;
    if (!place && (!lower_state_write(f->source, op) || f->cell_for[op->args[0]] == UINT32_MAX)) return false;
    const XrXirTypes *types = f->owner->source->types;
    XrXirType type = xr_xir_operand_type(f->source, op->args[0]);
    return lower_released_type(f->owner, xr_xir_type_is_cell(types, type) ? xr_xir_cell_element(types, type) : type);
}

static bool lower_holds_into(LowerFunction *f, uint32_t target, const uint8_t *held) {
    uint8_t *into = &f->holds[(size_t)target * f->cell_count];
    bool changed = false;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        changed |= held[cell] && !into[cell];
        into[cell] |= held[cell];
    }
    return changed;
}

/* Follows HELD through block B into every block behind it. */
static bool lower_holds_block(LowerFunction *f, uint32_t b, uint8_t *held) {
    const XrXirFunction *source = f->source;
    const XrXirBlock *block = &source->blocks[b];
    const XrXirInstruction *term = lower_term(f->owner, source, b);
    uint32_t tree = lower_unwind_target(f, b);
    bool changed = false;
    memcpy(held, &f->holds[(size_t)b * f->cell_count], f->cell_count);
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        bool ends = op->op == XR_XIR_RELEASE || op->op == XR_XIR_PLACE_TAKE;
        uint32_t made = lower_value_cell(f, source->parameter_count + i);
        if (tree && lower_unwinds(f->owner, source, op)) changed |= lower_holds_into(f, tree - 1, held);
        for (uint32_t a = 0, count = op->op == XR_XIR_PHI ? 0 : lower_operand_count(source, op); a < count; ++a) {
            uint32_t cell = lower_value_cell(f, lower_operand_at(source, op, a));
            if (cell != UINT32_MAX) held[cell] = !ends;
        }
        if (made != UINT32_MAX) held[made] = op->op != XR_XIR_LOCAL_UNINIT;
        bool publishes = false;
        uint32_t published = lower_script_local_cell(f, op, &publishes);
        if (publishes && published != UINT32_MAX) held[published] = 1;
    }
    for (uint32_t e = 0; term && e < lower_edge_count(f->owner, source, term); ++e)
        changed |= lower_holds_into(f, term->targets[e], held);
    return changed;
}

static bool lower_holds(LowerFunction *f) {
    const XrXirFunction *source = f->source;
    bool needed = f->slot_cells != NULL;
    for (uint32_t b = 0; b < source->block_count && !needed; ++b)
        for (uint32_t i = source->blocks[b].first; f->reachable[b] && i < source->blocks[b].first + source->blocks[b].count; ++i)
            needed |= (source->instructions[i].op == XR_XIR_RELEASE && source->instructions[i].immediate) ||
                lower_replaces(f, &source->instructions[i]);
    if (!needed) return true;
    f->holds = lower_alloc(f->owner, (size_t)source->block_count * f->cell_count, 1);
    uint8_t *held = lower_alloc(f->owner, f->cell_count, 1);
    if (!f->holds || !held) {
        xr_free(held);
        return false;
    }
    /* What no operation makes was there when the function started. */
    memset(f->holds, 1, f->cell_count);
    for (uint32_t i = 0; i < source->instruction_count; ++i) {
        uint32_t cell = lower_value_cell(f, source->parameter_count + i);
        if (cell != UINT32_MAX) f->holds[cell] = 0;
    }
    for (uint32_t s = 0; f->slot_cells && s < f->owner->source->declarations->slot_count; ++s)
        if (f->slot_cells[s] != UINT32_MAX) f->holds[f->slot_cells[s]] = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t n = 0; n < f->ordered; ++n) changed |= lower_holds_block(f, f->order[n], held);
    }
    xr_free(held);
    return true;
}

/* Whether every way into block B comes past the operation that makes VALUE.
 * A wait in front of it enters the unwind tree without the value. */
static bool lower_made_before(LowerFunction *f, uint32_t value, uint32_t b, bool *before) {
    const XrXirFunction *source = f->source;
    uint32_t made = value < source->parameter_count ? UINT32_MAX : value - source->parameter_count, depth = 1;
    uint8_t *seen = lower_alloc(f->owner, source->block_count, 1);
    if (!seen) return false;
    /* The traversal stack is idle while bodies are built. */
    f->stack[0] = 0;
    seen[0] = made != UINT32_MAX;
    while (made != UINT32_MAX && depth) {
        uint32_t from = f->stack[--depth], tree = lower_unwind_target(f, from);
        const XrXirBlock *block = &source->blocks[from];
        bool makes = made >= block->first && made - block->first < block->count, waits = false;
        for (uint32_t i = block->first; tree && !waits && i < (makes ? made : block->first + block->count); ++i)
            waits = lower_unwinds(f->owner, source, &source->instructions[i]);
        if (waits && !seen[tree - 1]) {
            seen[tree - 1] = 1;
            f->stack[depth++] = tree - 1;
        }
        const XrXirInstruction *term = makes ? NULL : lower_term(f->owner, source, from);
        for (uint32_t e = 0; term && e < lower_edge_count(f->owner, source, term); ++e) {
            if (seen[term->targets[e]]) continue;
            seen[term->targets[e]] = 1;
            f->stack[depth++] = term->targets[e];
        }
    }
    *before = !seen[b];
    xr_free(seen);
    return true;
}
