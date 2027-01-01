/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_ref_states.inc.c - Lent Arrays that a function keeps to itself
 *
 * KEY CONCEPT:
 *   A `ref` formal is the address of a place of the caller, and each element
 *   read or written through it goes to that place first. A function that works
 *   on many elements takes the Array out of the place and keeps it like a
 *   variable of its own. One block does that, and every way to a use leads
 *   through it. Behind the last use the Array goes back, and so it does on
 *   every way that leaves earlier: a return, a thrown error, a cancellation or
 *   the end of a cleanup. A call that comes past no use moves nothing.
 *   Between the two the place is empty. The borrow check refuses every other
 *   use of a place that is lent, and a panic ends the program, so no program
 *   can tell. Only the cleanups of a generator can come past that check.
 */
static uint8_t *lower_looped_blocks(const LowerFunction *);
static bool lower_edits_visible(const Lower *);
static bool lower_edit_closes(Lower *, XrXirType);
static bool lower_block_drop(LowerFunction *, XrLirBlock, XrLirValue *);
static bool lower_block_state_parameter(const LowerFunction *, uint32_t block, uint32_t cell);

/* Whether formal P names an Array of numbers that only the caller and this
 * function can reach. */
static bool lower_ref_state_formal(const LowerFunction *f, uint32_t p) {
    const Lower *c = f->owner;
    return p >= c->source->declarations->functions[c->function].capture_count &&
        c->module->functions[f->function.id - 1].parameter_types[p] == XR_LIR_ARRAY_REF &&
        xr_lir_array_holdable(lower_array_element(c, xr_xir_contents(c->source->types, f->source->parameters[p]))) &&
        !lower_owned_cell(c, c->function, p) && !lower_ref_captured(c, c->function, p);
}
/* Whether the function can run code that the borrow check did not follow, which
 * is the cleanup of a generator that ends here or in what is called from here. */
static bool lower_ref_states_seen(Lower *c, const XrXirFunction *f) {
    if (!lower_edits_visible(c)) return false;
    for (uint32_t value = 0; value < f->parameter_count + f->instruction_count; ++value) {
        const XrXirInstruction *op = lower_place_definition(f, value);
        if ((op && (xr_xir_instruction_may_cancel(op) || xr_xir_op_creates_task(op->op))) ||
            lower_edit_closes(c, xr_xir_contents(c->source->types, xr_xir_operand_type(f, value)))) return true;
    }
    return false;
}
/* The element operations of block B on formals that could be kept. */
static uint32_t lower_ref_state_uses(const LowerFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->source->blocks[b];
    uint32_t count = 0;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &f->source->instructions[i];
        if (op->op != XR_XIR_ARRAY_GET && op->op != XR_XIR_ARRAY_SET && op->op != XR_XIR_ARRAY_PUSH) continue;
        uint32_t p = lower_operand_at(f->source, op, 0);
        count += p < f->source->parameter_count && f->promoted_arrays[p];
    }
    return count;
}
/* Whether block B uses a formal that could be kept, or a view that it lent.
 * AT_END asks for a use that lasts until an edge is chosen. */
static bool lower_ref_state_named(const LowerFunction *f, uint32_t b, bool at_end) {
    const XrXirBlock *block = &f->source->blocks[b];
    for (uint32_t loan = 0; loan < f->view_loans.count; ++loan) {
        const LowerViewSpan *span = lower_view_span(f, b, loan);
        uint32_t p = f->view_loans.rows[loan].binding;
        if (p < f->source->parameter_count && f->promoted_arrays[p] && (span->left || (!at_end && span->held))) return true;
    }
    for (uint32_t i = at_end ? block->first + block->count - 1 : block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &f->source->instructions[i];
        for (uint32_t a = op->op == XR_XIR_PHI, count = lower_operand_count(f->owner, f->source, op); a < count;
             a += op->op == XR_XIR_PHI ? 2u : 1u) {
            uint32_t p = lower_operand_at(f->source, op, a);
            if (p < f->source->parameter_count && f->promoted_arrays[p]) return true;
        }
    }
    return false;
}
/* The ways out of block B, the cleanup of a cancelled wait included. */
static uint32_t lower_ref_state_next(const LowerFunction *f, uint32_t b, uint32_t e) {
    const XrXirInstruction *term = lower_term(f->owner, f->source, b);
    uint32_t edges = lower_edge_count(f->owner, f->source, term), tree = lower_unwind_target(f, b);
    return e < edges ? term->targets[e] : e == edges && tree ? tree - 1 : UINT32_MAX;
}
/* Fills REGION with the blocks behind START that a use can follow. START can
 * take the Arrays if every use of NAMED lies there and no other way leads in. */
static bool lower_ref_state_region(LowerFunction *f, uint32_t start, const uint8_t *named, uint8_t *region) {
    enum { BEHIND = 1, USED = 2 };
    uint32_t depth = 1;
    memset(region, 0, f->source->block_count);
    region[start] = BEHIND;
    /* The traversal stack is idle while the inventory is made. */
    f->stack[0] = start;
    while (depth) {
        uint32_t b = f->stack[--depth];
        for (uint32_t e = 0, next; (next = lower_ref_state_next(f, b, e)) != UINT32_MAX; ++e) {
            if (region[next]) continue;
            region[next] = BEHIND;
            f->stack[depth++] = next;
        }
    }
    for (uint32_t b = 0; b < f->source->block_count; ++b) {
        if (named[b] && !region[b]) return false;
        if (!named[b]) continue;
        region[b] = USED;
        /* The Array comes back from such a use behind the edge. */
        for (uint32_t e = 0, next; (next = lower_ref_state_next(f, b, e)) != UINT32_MAX; ++e)
            if (lower_ref_state_named(f, b, true)) region[next] = USED;
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t n = f->ordered; n; --n) {
            uint32_t b = f->order[n - 1];
            for (uint32_t e = 0, next; region[b] == BEHIND && (next = lower_ref_state_next(f, b, e)) != UINT32_MAX; ++e)
                if (region[next] == USED) region[b] = USED, changed = true;
        }
    }
    for (uint32_t b = 0; b < f->source->block_count; ++b) region[b] = region[b] == USED;
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n];
        for (uint32_t e = 0, next; (next = lower_ref_state_next(f, b, e)) != UINT32_MAX; ++e)
            if (region[next] && (region[b] ? next == start : next != start)) return false;
    }
    return region[start];
}
/* Whether the work on elements in REGION costs more than the two moves: a loop
 * does it, or every way through has passed three operations. */
static bool lower_ref_state_pays(LowerFunction *f, uint32_t start, const uint8_t *region, const uint8_t *looped, uint32_t *least) {
    enum { MOVES = 3 };
    uint32_t fewest = UINT32_MAX;
    for (uint32_t b = 0; b < f->source->block_count; ++b) {
        least[b] = b == start ? 0 : UINT32_MAX;
        if (region[b] && looped[b] && lower_ref_state_uses(f, b)) return true;
    }
    for (uint32_t n = 0; n < f->ordered; ++n) {
        uint32_t b = f->order[n], e = 0;
        if (!region[b] || least[b] == UINT32_MAX) continue;
        const uint32_t passed = least[b] + lower_ref_state_uses(f, b);
        for (uint32_t next; (next = lower_ref_state_next(f, b, e)) != UINT32_MAX; ++e) {
            if (passed < least[next]) least[next] = passed;
            if (!region[next] && passed < fewest) fewest = passed;
        }
        if (!e && passed < fewest) fewest = passed;
    }
    return fewest != UINT32_MAX && fewest >= MOVES;
}
/* Marks the formals that could be kept. */
static void lower_ref_states_find(LowerFunction *f) {
    bool any = false;
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) any |= f->promoted_arrays[p] = lower_ref_state_formal(f, p);
    if (any && (lower_generator_body(f->owner, f->owner->function) || lower_ref_states_seen(f->owner, f->source)))
        memset(f->promoted_arrays, 0, f->source->parameter_count);
}
/* Finds the block that takes the Arrays out and the blocks that have them, or
 * gives up the formals when that is not worth it. */
static bool lower_ref_states_place(LowerFunction *f) {
    enum { STEPS = 16 }; /* How far behind the entry the first block may lie. */
    Lower *c = f->owner;
    const uint32_t blocks = f->source->block_count, parameters = f->source->parameter_count;
    if (!parameters || !memchr(f->promoted_arrays, 1, parameters)) return true;
    uint8_t *looped = lower_looped_blocks(f), *region = lower_alloc(c, blocks, 1), *named = lower_alloc(c, blocks, 1);
    uint32_t *least = lower_alloc(c, blocks, sizeof(*least));
    f->kept = lower_alloc(c, blocks, 1);
    bool good = looped && region && named && least && f->kept, moves = true;
    for (uint32_t b = 0; good && b < blocks; ++b) named[b] = f->reachable[b] && lower_ref_state_named(f, b, false);
    bool keeps = good && lower_ref_state_region(f, 0, named, f->kept);
    for (uint32_t step = 0; keeps && moves && step < STEPS && !named[f->keeper]; ++step) {
        moves = false;
        for (uint32_t e = 0, next; !moves && (next = lower_ref_state_next(f, f->keeper, e)) != UINT32_MAX; ++e) {
            if (!f->kept[next] || !lower_ref_state_region(f, next, named, region)) continue;
            memcpy(f->kept, region, blocks);
            f->keeper = next;
            moves = true;
        }
    }
    if (good && (!keeps || !lower_ref_state_pays(f, f->keeper, f->kept, looped, least))) {
        memset(f->promoted_arrays, 0, parameters);
        memset(f->kept, 0, blocks);
        f->keeper = 0;
    }
    xr_free(looped); xr_free(region); xr_free(named); xr_free(least);
    return good;
}
/* Whether this function keeps the Array of formal P. A captured variable that
 * lives in an object can have a state as well, and stays where it is. */
static bool lower_ref_state(const LowerFunction *f, uint32_t p) {
    return f->promoted_arrays && f->promoted_arrays[p] && lower_ref_state_formal(f, p);
}
/* Whether block B has an Array that belongs in a place of the caller. */
static bool lower_ref_states_kept(const LowerFunction *f, uint32_t b) {
    for (uint32_t p = 0; f->kept && f->kept[b] && p < f->source->parameter_count; ++p) if (lower_ref_state(f, p)) return true;
    return false;
}
static void lower_ref_state_cells(LowerFunction *f) {
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        if (!lower_ref_state(f, p)) continue;
        XrXirType contents = xr_xir_cell_element(f->owner->source->types, f->source->parameters[p]);
        f->cell_for[p] = f->cell_count;
        f->cell_elements[f->cell_count] = lower_array_element(f->owner, contents);
        f->cell_types[f->cell_count++] = lower_type(f->owner, contents);
    }
}
/* A block behind the first has the Array when it starts, unless it starts
 * inside a loan and finds the Array in the Cell of that loan. */
static void lower_ref_state_liveness(LowerFunction *f) {
    for (uint32_t p = 0; f->kept && p < f->source->parameter_count; ++p)
        for (uint32_t b = 0; lower_ref_state(f, p) && b < f->source->block_count; ++b)
            if (b != f->keeper && f->kept[b] && !lower_view_loan_at(f, b, f->cell_for[p], false))
                f->live[(size_t)b * f->cell_count + f->cell_for[p]] = 1;
}
/* The formal whose Array state CELL holds, or UINT32_MAX. */
static uint32_t lower_ref_state_of(const LowerFunction *f, uint32_t cell) {
    for (uint32_t p = 0; f->kept && p < f->source->parameter_count; ++p)
        if (lower_ref_state(f, p) && f->cell_for[p] == cell) return p;
    return UINT32_MAX;
}
/* The formal whose Array is VALUE at the end of this block, or UINT32_MAX. */
static uint32_t lower_ref_state_owned(const LowerFunction *f, XrLirValue value) {
    for (uint32_t p = 0; f->kept && p < f->source->parameter_count; ++p)
        if (lower_ref_state(f, p) && f->current[f->cell_for[p]].id == value.id) return p;
    return UINT32_MAX;
}

/* Puts OWNER in the place behind formal P and ends it here. */
static bool lower_ref_state_put(LowerFunction *f, XrLirBlock block, uint32_t p, XrLirValue *owner) {
    Lower *c = f->owner;
    XrLirValue operands[2] = {{0}, *owner};
    const XrLirInstruction write = {.op=XR_LIR_ARRAY_REF_WRITE, .type=XR_LIR_UNIT, .operands=operands,
        .operand_count=2, .source=lower_source(c)};
    return lower_build(c, xr_lir_function_parameter(c->module, f->function, p, &operands[0])) &&
        lower_build(c, xr_lir_emit_effect(c->module, block, &write)) && lower_block_drop(f, block, owner);
}
/* Takes the Arrays out where block B is the one for that. A second owner in
 * the place would make the first write copy the elements. */
static bool lower_ref_states_take(LowerFunction *f, uint32_t b) {
    Lower *c = f->owner;
    if (!f->kept || b != f->keeper) return true;
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        if (!lower_ref_state(f, p)) continue;
        const uint32_t cell = f->cell_for[p];
        XrLirValue place = {0}, empty = {0};
        const XrLirInstruction read = {.op=XR_LIR_ARRAY_REF_READ, .type=XR_LIR_ARRAY, .operands=&place,
            .operand_count=1, .source=lower_source(c)};
        if (!lower_build(c, xr_lir_function_parameter(c->module, f->function, p, &place)) ||
            !lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &read, &f->current[cell])) ||
            !lower_owner_empty(f, f->blocks[b], cell, &empty) ||
            !lower_ref_state_put(f, f->blocks[b], p, &empty)) return false;
        /* The name of the formal is its state from here on. */
        f->values[p] = (XrLirValue){0};
    }
    return true;
}
/* Ends OWNER of state CELL in BLOCK: what a caller lent goes back. */
static bool lower_ref_state_end(LowerFunction *f, XrLirBlock block, uint32_t cell, XrLirValue *owner) {
    uint32_t p = lower_ref_state_of(f, cell);
    return p == UINT32_MAX ? lower_path_drop(f, block, owner) : lower_ref_state_put(f, block, p, owner);
}
/* Puts the Arrays back at the end of block B if no block behind it has them.
 * Where only some have them, the block made for each other edge does it. */
static bool lower_ref_states_leave(LowerFunction *f, uint32_t b) {
    if (!f->kept || !f->kept[b]) return true;
    for (uint32_t e = 0, next; (next = lower_ref_state_next(f, b, e)) != UINT32_MAX; ++e) if (f->kept[next]) return true;
    for (uint32_t p = 0; p < f->source->parameter_count; ++p) {
        if (!lower_ref_state(f, p)) continue;
        XrLirValue *owner = &f->current[f->cell_for[p]];
        if (owner->id && !lower_ref_state_put(f, f->blocks[b], p, owner)) return false;
        f->states[(size_t)b * f->cell_count + f->cell_for[p]] = (XrLirValue){0};
    }
    return true;
}
/* Puts the Arrays back in landing FAILURE, unless the cleanup TREE behind it
 * has them. ORIGINS names what the landing received after the status. */
static bool lower_ref_states_land(LowerFunction *f, XrLirBlock failure, uint32_t tree, const XrLirValue *origins,
    uint32_t count, uint8_t *kept) {
    Lower *c = f->owner;
    for (uint32_t p = 0; f->kept && p < f->source->parameter_count; ++p) {
        if (!lower_ref_state(f, p)) continue;
        const uint32_t cell = f->cell_for[p];
        XrLirValue owner = f->current[cell];
        if (tree && lower_block_state_parameter(f, tree - 1, cell)) continue;
        if (f->loans[cell].id) {
            if (!lower_loan_take(f, failure, cell, &owner)) return false;
        } else if (owner.id) {
            uint32_t slot = 0;
            while (slot < count && origins[slot].id != owner.id) ++slot;
            if (slot == count) return lower_error(c, XR_LIR_VERIFY_ERROR, "a cancellation lost a lent Array"), false;
            kept[slot] = 1;
            if (!lower_build(c, xr_lir_block_parameter(c->module, failure, slot + 1, &owner))) return false;
        } else continue;
        if (!lower_ref_state_put(f, failure, p, &owner)) return false;
    }
    return true;
}
