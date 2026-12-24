/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_cell_landings.inc.c - A failed operation ends the bindings that nothing reads again
 *
 * KEY CONCEPT:
 *   A physical Cell keeps its storage as long as its frame lives, and every
 *   ordinary path empties it with an explicit release. A failure edge leaves
 *   the function or enters its cleanup from the middle of a body. Its landing
 *   empties each Cell that can still hold an owner there and that no block
 *   behind the landing uses. A landing that itself puts a borrowed part back
 *   into a Cell empties that one at its end.
 */
static bool lower_physical_cell(const XrLirModule *m, const XrLirFunctionData *f, uint32_t index) {
    XrLirType type = f->values[index].type;
    if (type != XR_LIR_ARRAY_CELL && type != XR_LIR_STRING_CELL && type != XR_LIR_SET_I64_CELL &&
        !xr_lir_map_local_cell(m, type) && !xr_lir_class_ref_payload(m, type)) return false;
    const XrLirInstructionView *producer = xr_lir_internal_value_definition(f, index + 1);
    return producer && producer->op == XR_LIR_CELL_NEW;
}

static XrLirOp lower_cell_drop_op(const XrLirModule *m, XrLirType type) {
    if (xr_lir_class_ref_payload(m, type)) return XR_LIR_CLASS_CELL_DROP;
    return xr_lir_map_local_cell(m, type) ? XR_LIR_MAP_CELL_DROP : type == XR_LIR_SET_I64_CELL ? XR_LIR_SET_CELL_DROP :
        type == XR_LIR_STRING_CELL ? XR_LIR_STRING_CELL_DROP : XR_LIR_ARRAY_CELL_DROP;
}

typedef struct LowerCellLandings {
    const XrLirFunctionData *function;
    uint32_t *cells;       /* by value: one plus the Cell it names or borrows */
    uint8_t *held, *needed; /* by block and Cell: may hold at its start, used from its start */
    uint8_t *landings;      /* by block: whether a failure edge enters it */
    uint8_t *current;
    uint32_t count;
} LowerCellLandings;
typedef struct LowerCellReleases {
    XrLirCleanupInsertion *items;
    size_t count, capacity;
} LowerCellReleases;

/* The edge that OP takes when it fails, or UINT32_MAX. */
static uint32_t lower_failure_edge(const XrLirInstructionView *term) {
    return term->op == XR_LIR_FAIL_BR ? 1u : xr_lir_failure_landed(term) ? term->edge_count - 1 : UINT32_MAX;
}

/* What the Cells may hold behind BLOCK, given what they hold in CURRENT. */
static void lower_cells_held(LowerCellLandings *l, uint32_t block) {
    const XrLirBlockData *body = &l->function->blocks[block];
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrLirInstructionView *v = &body->instructions[i].view;
        uint32_t made = v->op == XR_LIR_CELL_NEW ? l->cells[v->result - 1] : 0;
        uint32_t used = v->operand_count ? l->cells[v->operands[0] - 1] : 0;
        if (made) l->current[made - 1] = xr_lir_internal_cell_fills(l->function, v);
        if (used && v->op == XR_LIR_CELL_WRITE) l->current[used - 1] = xr_lir_internal_cell_fills(l->function, v);
        if (used && (v->op == XR_LIR_CELL_TAKE || xr_lir_internal_cell_release(v->op))) l->current[used - 1] = 0;
    }
}

/* What the Cells may hold in CURRENT where BLOCK takes its failure edge. The
 * operation that failed made nothing. */
static void lower_cells_failed(LowerCellLandings *l, uint32_t block) {
    const XrLirBlockData *body = &l->function->blocks[block];
    if (body->instruction_count < 3 || body->instructions[body->instruction_count - 1].view.op != XR_LIR_FAIL_BR) return;
    const XrLirInstructionView *failed = &body->instructions[body->instruction_count - 3].view;
    if (failed->op == XR_LIR_CELL_NEW && l->cells[failed->result - 1]) l->current[l->cells[failed->result - 1] - 1] = 0;
}

/* Whether BLOCK uses CELL and nothing behind it does. A landing empties such a
 * Cell at its end. */
static bool lower_cell_ends(const LowerCellLandings *l, uint32_t block, uint32_t cell) {
    const XrLirBlockData *body = &l->function->blocks[block];
    const XrLirInstructionView *leave = &body->instructions[body->instruction_count - 1].view;
    bool ends = l->needed[(size_t)block * l->count + cell];
    for (uint32_t e = 0; ends && e < leave->edge_count; ++e)
        ends = !l->needed[(size_t)(leave->edges[e].target - 1) * l->count + cell];
    return ends;
}

/* Solves both facts over the finished control flow of the function. A landing
 * empties what no block behind it uses, so such a Cell holds nothing from there
 * on. Several landings can enter one cleanup, and a Cell of one of them does
 * not exist for the others. */
static void lower_cell_landing_facts(LowerCellLandings *l) {
    const XrLirFunctionData *f = l->function;
    for (uint32_t b = 0; b < f->block_count; ++b) {
        uint8_t *made = l->current, *needed = &l->needed[(size_t)b * l->count];
        memset(made, 0, l->count);
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            for (uint32_t a = 0; a < v->operand_count; ++a) {
                uint32_t cell = l->cells[v->operands[a] - 1];
                if (cell && !made[cell - 1]) needed[cell - 1] = 1;
            }
            if (v->op == XR_LIR_CELL_NEW && l->cells[v->result - 1]) made[l->cells[v->result - 1] - 1] = 1;
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = f->block_count; b-- > 0;) {
            const XrLirBlockData *block = &f->blocks[b];
            const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
            for (uint32_t c = 0; c < l->count; ++c) l->current[c] = 0;
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (v->op == XR_LIR_CELL_NEW && l->cells[v->result - 1]) l->current[l->cells[v->result - 1] - 1] = 1;
            }
            uint8_t *needed = &l->needed[(size_t)b * l->count];
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                const uint8_t *behind = &l->needed[(size_t)(term->edges[e].target - 1) * l->count];
                for (uint32_t c = 0; c < l->count; ++c)
                    if (behind[c] && !l->current[c] && !needed[c]) needed[c] = 1, changed = true;
            }
        }
    }
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
            const uint32_t failure = lower_failure_edge(term);
            memcpy(l->current, &l->held[(size_t)b * l->count], l->count);
            lower_cells_held(l, b);
            for (uint32_t c = 0; l->landings[b] && c < l->count; ++c) l->current[c] &= !lower_cell_ends(l, b, c);
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                if (e == failure) continue;
                uint8_t *held = &l->held[(size_t)(term->edges[e].target - 1) * l->count];
                for (uint32_t c = 0; c < l->count; ++c)
                    if (l->current[c] && !held[c]) held[c] = 1, changed = true;
            }
            if (failure == UINT32_MAX) continue;
            lower_cells_failed(l, b);
            const size_t landing = (size_t)(term->edges[failure].target - 1) * l->count;
            for (uint32_t c = 0; c < l->count; ++c)
                if (l->current[c] && l->needed[landing + c] && !l->held[landing + c]) l->held[landing + c] = 1, changed = true;
        }
    }
}

/* Lists the releases that LANDING needs in front of ORDINAL, for the Cells
 * marked in l->current. */
static bool lower_cell_releases(LowerFunction *f, const LowerCellLandings *l, uint32_t landing, uint32_t ordinal,
    LowerCellReleases *list) {
    Lower *c = f->owner;
    for (uint32_t v = l->function->value_count; v; --v) {
        uint32_t cell = lower_physical_cell(c->module, l->function, v - 1) ? l->cells[v - 1] : 0;
        if (!cell || !l->current[cell - 1]) continue;
        void *grown = lower_view_reserve(c, list->items, list->count, &list->capacity, sizeof(*list->items));
        if (!grown) return false;
        list->items = grown;
        list->items[list->count++] = (XrLirCleanupInsertion){
            .op=lower_cell_drop_op(c->module, l->function->values[v - 1].type), .ordinal=ordinal,
            .block={c->module, f->function.id, landing}, .target={c->module, f->function.id, v}};
    }
    return true;
}

static bool lower_cell_landings(LowerFunction *f) {
    Lower *c = f->owner;
    LowerCellLandings l = {.function=&c->module->functions[f->function.id - 1]};
    bool fails = false, good = true;
    for (uint32_t b = 0; b < l.function->block_count; ++b) {
        const XrLirBlockData *block = &l.function->blocks[b];
        if (!block->terminated) return lower_unsupported(c, "unfinished control flow behind a failure");
        fails |= lower_failure_edge(&block->instructions[block->instruction_count - 1].view) != UINT32_MAX;
    }
    for (uint32_t v = 0; fails && v < l.function->value_count; ++v) l.count += lower_physical_cell(c->module, l.function, v);
    if (!l.count) return true;
    size_t pairs = (size_t)l.function->block_count * l.count;
    if (pairs / l.count != l.function->block_count) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "failure landing size overflow");
        return false;
    }
    l.cells = lower_alloc(c, l.function->value_count, sizeof(*l.cells));
    l.held = lower_alloc(c, pairs, 1);
    l.needed = lower_alloc(c, pairs, 1);
    l.landings = lower_alloc(c, l.function->block_count, 1);
    l.current = lower_alloc(c, l.count, 1);
    LowerCellReleases list = {0};
    good = l.cells && l.held && l.needed && l.landings && l.current;
    for (uint32_t v = 0, n = 0; good && v < l.function->value_count; ++v)
        if (lower_physical_cell(c->module, l.function, v)) l.cells[v] = ++n;
    for (uint32_t v = 0; good && v < l.function->value_count; ++v) {
        const XrLirInstructionView *made = xr_lir_internal_value_definition(l.function, v + 1);
        if (made && (made->op == XR_LIR_ARRAY_BORROW || made->op == XR_LIR_MAP_BORROW || made->op == XR_LIR_SET_BORROW ||
            xr_lir_string_role(c->module, made) == XR_LIR_STRING_OP_BORROW_CELL)) l.cells[v] = l.cells[made->operands[0] - 1];
    }
    for (uint32_t b = 0; good && b < l.function->block_count; ++b) {
        const XrLirBlockData *block = &l.function->blocks[b];
        const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
        uint32_t edge = lower_failure_edge(term);
        if (edge != UINT32_MAX) l.landings[term->edges[edge].target - 1] = 1;
    }
    if (good) lower_cell_landing_facts(&l);
    for (uint32_t b = 0; good && b < l.function->block_count; ++b) {
        const XrLirBlockData *block = &l.function->blocks[b];
        const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
        uint32_t edge = lower_failure_edge(term);
        if (edge == UINT32_MAX) continue;
        memcpy(l.current, &l.held[(size_t)b * l.count], l.count);
        lower_cells_held(&l, b);
        lower_cells_failed(&l, b);
        uint32_t landing = term->edges[edge].target;
        const uint8_t *needed = &l.needed[(size_t)(landing - 1) * l.count];
        for (uint32_t n = 0; n < l.count; ++n) l.current[n] &= !needed[n];
        good = lower_cell_releases(f, &l, landing, 0, &list);
        memcpy(l.current, &l.held[(size_t)(landing - 1) * l.count], l.count);
        lower_cells_held(&l, landing - 1);
        for (uint32_t n = 0; n < l.count; ++n) l.current[n] &= lower_cell_ends(&l, landing - 1, n);
        good = good && lower_cell_releases(f, &l, landing, l.function->blocks[landing - 1].instruction_count - 1, &list);
    }
    if (good && list.count)
        good = lower_build(c, xr_lir_internal_cleanup_batch(c->module, f->function, list.items, list.count));
    xr_free(list.items);
    xr_free(l.cells);
    xr_free(l.held);
    xr_free(l.needed);
    xr_free(l.landings);
    xr_free(l.current);
    return good;
}
