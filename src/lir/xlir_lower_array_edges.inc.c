/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_array_edges.inc.c - Retire live-out owners on the actually selected edge
 */
static bool lower_edge_copy(LowerFunction *f, XrLirBlock block, XrLirValue value, XrLirValue *out) {
    XrLirType type = lower_value_type(f, value);
    XrLirInstruction copy = {.op = lower_retain_operation(type),
        .type = type, .operands = &value, .operand_count = 1, .source = lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, block, &copy, out));
}

static bool lower_edge_owners(LowerFunction *f, XrLirBlock block, XrLirInstruction *term) {
    XrLirEdge *edge = &term->edges[0];
    XrLirValue *args = (XrLirValue *)edge->arguments;
    bool managed = false;
    for (uint32_t a = 0; a < edge->argument_count; ++a) managed |= lower_managed_type(f->owner, lower_value_type(f, args[a]));
    if (!managed) return true;
    uint32_t values = f->owner->module->functions[f->function.id - 1].value_count;
    uint8_t *seen = lower_alloc(f->owner, values, 1);
    uint8_t *copy = lower_alloc(f->owner, edge->argument_count, 1);
    bool good = seen && copy;
    /* Decide against the original IDs before emitting any new owners. */
    for (uint32_t a = 0; good && a < edge->argument_count; ++a) {
        const XrLirValueData *value = &f->owner->module->functions[f->function.id - 1].values[args[a].id - 1];
        if (!lower_managed_type(f->owner, value->type)) continue;
        copy[a] = lower_unowned_value(f, args[a]) || seen[args[a].id - 1];
        seen[args[a].id - 1] = 1;
    }
    for (uint32_t a = 0; good && a < edge->argument_count; ++a) {
        if (!copy[a]) continue;
        good = lower_edge_copy(f, block, args[a], &args[a]);
    }
    xr_free(copy);
    xr_free(seen);
    return good;
}

typedef struct LowerEdgeOwners {
    const XrLirValue *values;
    const uint32_t *positions;
    uint32_t count, values_end;
} LowerEdgeOwners;

/* Supplies in BLOCK the owners that this edge has to carry and does not hold.
 * What the operation borrowed returns here, or ends where nothing needs it. */
static bool lower_edge_empties(LowerFunction *f, uint32_t from, uint32_t ordinal, XrLirBlock block, XrLirEdge *edge) {
    const XrXirInstruction *term = lower_term(f->owner, f->source, from);
    uint32_t target = term->targets[ordinal], position = f->phis[target];
    XrLirValue *arguments = (XrLirValue *)edge->arguments;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        XrLirValue owner = {0};
        if (f->loans[cell].id && lower_part_state(f, term, cell)) continue;
        uint32_t view = f->loans[cell].id ? lower_view_loan_at(f, from, cell, true) : 0;
        if (view && lower_view_span(f, target, view - 1)->held) continue;
        if (f->loans[cell].id && !(view ? lower_view_loan_take(f, block, view - 1, &owner) :
            lower_loan_take(f, block, cell, &owner))) return false;
        if (!lower_block_state_parameter(f, target, cell)) {
            if (owner.id && !lower_ref_state_end(f, block, cell, &owner)) return false;
            continue;
        }
        if (owner.id) arguments[position] = owner;
        if (!arguments[position].id && !lower_owner_empty(f, block, cell, &arguments[position])) return false;
        ++position;
    }
    return true;
}

/* The parts that CALL borrowed return on the edge to TARGET. BLOCK holds the
 * owners that cross the edge in PARAMETERS. A binding that TARGET does not
 * read ends in BLOCK, and its parts end there alone. */
static bool lower_edge_parts(LowerFunction *f, const XrXirInstruction *call, uint32_t target, XrLirBlock block,
    const LowerEdgeOwners *owners, const XrLirValue *parameters, uint8_t *transferred, XrLirValue *arguments) {
    uint32_t count = lower_operand_count(f->owner, f->source, call);
    for (uint32_t a = 0; a < count; ++a) {
        LowerPath path;
        uint32_t part = lower_part(f->owner, f->source, call, a);
        if (part == UINT32_MAX || !lower_path(f->owner, f->source, part, &path)) continue;
        uint32_t cell = lower_path_cell(f, &path), position = f->phis[target];
        XrLirValue *state = NULL, owner = {0};
        if (cell != UINT32_MAX && !lower_block_state_parameter(f, target, cell)) {
            if (!lower_loan_take(f, block, f->cell_for[part], &owner) || !lower_path_drop(f, block, &owner) ||
                !lower_keys_drop(f, block, &path)) return false;
            continue;
        }
        for (uint32_t n = 0; cell != UINT32_MAX && n < cell; ++n) position += lower_block_state_parameter(f, target, n);
        if (cell != UINT32_MAX) state = &arguments[position];
        uint32_t crossed = state && state->id <= owners->values_end ? owners->positions[state->id - 1] : 0;
        if (crossed) {
            *state = parameters[crossed - 1];
            transferred[crossed - 1] = 1;
        }
        if (!lower_part_return(f, block, part, &path, state)) return false;
    }
    return true;
}

static bool lower_selected_edge(LowerFunction *f, uint32_t from, uint32_t ordinal,
    const LowerEdgeOwners *owners, XrLirInstruction *term) {
    Lower *c = f->owner;
    XrLirEdge *edge = &term->edges[ordinal];
    uint32_t count = owners->count;
    bool invoke = xr_lir_typed_invoke(term->op);
    /* An await of a worker that may throw produces its value on the first
     * edge and its business error on the second, and each target takes it.
     * A group join produces no value, only the business error. */
    bool await = term->op == XR_LIR_TASK_AWAIT || (term->op == XR_LIR_SCOPE_JOIN && term->edge_count == 2);
    const bool pull = f->pull.iterator.id != 0;
    const XrXirInstruction *call = invoke || await || pull ? lower_term(c, f->source, from) : NULL;
    uint32_t target = invoke || pull ? call->targets[ordinal] : 0;
    XrLirType produced = invoke ?
        (ordinal ? lower_type(c,lower_origin_error(c,f->source,call)) : term->type) :
        await ? (ordinal ? lower_type(c,lower_task_error(c,xr_xir_operand_type(f->source,call->args[0]))) : term->type) :
        XR_LIR_UNIT;
    uint32_t offset = produced != XR_LIR_UNIT;
    uint32_t forwarded = invoke || pull ? lower_invoke_parameter(f,target) != XR_LIR_TYPE_INVALID : await && offset;
    if (count > UINT32_MAX - offset || edge->argument_count > UINT32_MAX - forwarded)
        return lower_unsupported(c, "selected edge parameter capacity");
    XrLirType *types = lower_alloc(c, (size_t)count + offset, sizeof(*types));
    XrLirValue *parameters = lower_alloc(c, count, sizeof(*parameters));
    XrLirValue *arguments = lower_alloc(c, (size_t)edge->argument_count + forwarded, sizeof(*arguments));
    XrLirValue *incoming = lower_alloc(c, count, sizeof(*incoming));
    uint8_t *transferred = lower_alloc(c, count, 1);
    bool good = (!(count + offset) || types) &&
        (!count || (parameters && incoming && transferred)) &&
        (!(edge->argument_count + forwarded) || arguments);
    XrLirBlock block = {0};
    if (good && offset) types[0] = produced;
    for (uint32_t i = 0; i < count && good; ++i) {
        types[i + offset] = lower_value_type(f, owners->values[i]);
        incoming[i] = owners->values[i];
    }
    if (good) good = lower_build(c, xr_lir_add_block(c->module, f->function, types, count + offset, &block));
    XrLirValue result = {0};
    if (good && offset) {
        good = lower_build(c, xr_lir_block_parameter(c->module, block, 0, &result));
        const XrXirType handle = await ? xr_xir_operand_type(f->source, call->args[0]) : XR_XIR_UNIT;
        if (good && produced == XR_LIR_ARRAY) {
            XrLirArrayShape shape = {await ? xr_lir_task_array_element(c->module, lower_type(c, handle)) : lower_array_element(c,call->type)};
            good = lower_build(c, xr_lir_set_array_shape(c->module, result, &shape));
        }
        if (good && await && !ordinal && lower_task_wraps(c, handle)) {
            produced = lower_type(c, xr_xir_task_element(c->source->types, handle));
            good = lower_task_unwrap(c, block, produced, term->source, &result);
        }
        if (good && forwarded) arguments[0] = result;
        if (good && !forwarded && lower_managed_type(c,produced)) {
            XrLirInstruction drop = {.op=lower_drop_operation(produced), .type=XR_LIR_UNIT,
                .operands=&result, .operand_count=1, .source=term->source};
            good = lower_build(c,xr_lir_emit_effect(c->module,block,&drop));
        }
    }
    for (uint32_t i = 0; i < count && good; ++i) {
        good = lower_build(c, xr_lir_block_parameter(c->module, block, i + offset, &parameters[i]));
        if (good && types[i + offset] == XR_LIR_ARRAY) {
            XrLirArrayShape shape = {c->module->functions[f->function.id - 1].values[owners->values[i].id - 1].array_element};
            good = lower_build(c, xr_lir_set_array_shape(c->module, parameters[i], &shape));
        }
    }
    if (good && pull) {
        const uint32_t crossed = owners->positions[f->pull.iterator.id - 1];
        good = lower_pull_edge(f, block, call, ordinal, crossed ? parameters[crossed - 1] : f->pull.iterator,
            forwarded ? &arguments[0] : NULL);
    }
    if (good && (term->op == XR_LIR_CONDBR || (invoke && lower_leaves_loans(f, from, call))))
        good = lower_edge_empties(f, from, ordinal, block, edge) && (!invoke ||
            lower_edge_parts(f, call, target, block, owners, parameters, transferred, (XrLirValue *)edge->arguments));
    for (uint32_t a = 0; a < edge->argument_count && good; ++a) {
        arguments[a + forwarded] = edge->arguments[a];
        /* A value of this very block came after the inventory. */
        uint32_t position = arguments[a + forwarded].id > owners->values_end ? 0 :
            owners->positions[arguments[a + forwarded].id - 1];
        if (position) {
            arguments[a + forwarded] = parameters[position - 1];
            transferred[position - 1] = 1;
        }
    }
    XrLirEdge selected = {edge->target, arguments, edge->argument_count + forwarded};
    XrLirInstruction branch = {.op = XR_LIR_BR, .type = XR_LIR_UNIT, .edge_count = 1,
        .edges = {selected}, .source = lower_source(c)};
    if (good) good = lower_edge_owners(f, block, &branch);
    for (uint32_t i = 0; i < count && good; ++i) {
        const uint32_t lent = transferred[i] ? UINT32_MAX : lower_ref_state_owned(f, owners->values[i]);
        if (lent != UINT32_MAX) {
            good = lower_ref_state_put(f, block, lent, &parameters[i]);
        } else if (!transferred[i]) {
            XrLirInstruction drop = {.op = lower_drop_operation(types[i + offset]),
                .type = XR_LIR_UNIT, .operands = &parameters[i], .operand_count = 1, .source = lower_source(c)};
            good = lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
        }
    }
    if (good) good = lower_build(c, xr_lir_set_terminator(c->module, block, &branch));
    if (good) {
        xr_free((void *)edge->arguments);
        *edge = (XrLirEdge){block, incoming, count};
        incoming = NULL;
    }
    xr_free(transferred); xr_free(incoming); xr_free(arguments); xr_free(parameters); xr_free(types);
    return good;
}

/* A borrowed formal stays valid for the whole activation, yet it has no owner
 * that a checked call can move. Retain one before the call so both selected
 * edges receive an ordinary owner; the failure edge then retires it. */
static bool lower_invoke_borrowed_owners(LowerFunction *f, uint32_t b, XrLirInstruction *term) {
    Lower *c = f->owner;
    uint32_t values = c->module->functions[f->function.id - 1].value_count;
    XrLirValue *copies = NULL;
    bool good = true;
    for (uint32_t e = 0; good && e < term->edge_count; ++e) {
        XrLirValue *args = (XrLirValue *)term->edges[e].arguments;
        for (uint32_t a = 0; good && a < term->edges[e].argument_count; ++a) {
            uint32_t original = args[a].id;
            if (!original || original > values) continue; /* an owner of the edge itself or a forwarded one */
            const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[original - 1];
            if (!lower_unowned_value(f, args[a]) || !xr_lir_block_owner_type(c->module, value->type)) continue;
            if (!copies && !(copies = lower_alloc(c, values, sizeof(*copies)))) return false;
            XrLirValue *copy = &copies[original - 1];
            if (!copy->id) good = lower_edge_copy(f, f->blocks[b], args[a], copy);
            args[a] = *copy;
        }
    }
    xr_free(copies);
    return good;
}

/* The state CELL that the cleanup of a cancelled exit reads, if it is an
 * owner that this exit has to keep for it. */
static bool lower_unwind_owner(const LowerFunction *f, uint32_t tree, uint32_t cell) {
    if (!lower_block_state_parameter(f, tree - 1, cell) || !f->current[cell].id) return false;
    const XrLirValueData *value = &f->owner->module->functions[f->function.id - 1].values[f->current[cell].id - 1];
    return lower_managed_type(f->owner, value->type) && !lower_unowned_value(f, f->current[cell]);
}
/* Whether an exit with one successor keeps an owner only for its cleanup. */
static bool lower_unwind_keeps(const LowerFunction *f, uint32_t tree, const XrLirEdge *edge) {
    if (!tree) return false;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        if (!lower_unwind_owner(f, tree, cell)) continue;
        bool passed = false;
        for (uint32_t a = 0; a < edge->argument_count; ++a) passed |= edge->arguments[a].id == f->current[cell].id;
        if (!passed) return true;
    }
    return false;
}

static bool lower_selected_edges(LowerFunction *f, uint32_t b, XrLirInstruction *term) {
    Lower *c = f->owner;
    uint32_t tree = term->edge_count ? lower_unwind_exit(f, b) : 0;
    /* The block behind an await takes the row out of the Array it receives. */
    const bool unwrap = term->op == XR_LIR_TASK_AWAIT &&
        lower_task_wraps(c, xr_xir_operand_type(f->source, lower_term(c, f->source, b)->args[0]));
    if (term->edge_count < 2 && !unwrap && !lower_unwind_keeps(f, tree, &term->edges[0]))
        return !term->edge_count || lower_edge_owners(f, f->blocks[b], term);
    bool invoke = xr_lir_typed_invoke(term->op);
    const bool pull = f->pull.iterator.id != 0;
    bool managed = invoke || unwrap || pull || lower_view_loans_leave(f, b);
    for (uint32_t cell = 0; cell < f->cell_count && tree; ++cell) managed |= lower_unwind_owner(f, tree, cell);
    for (uint32_t e = 0; e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a)
            managed |= !term->edges[e].arguments[a].id ||
                lower_managed_type(f->owner, lower_value_type(f, term->edges[e].arguments[a]));
    if (!managed) return true;
    if (invoke && !lower_invoke_borrowed_owners(f, b, term)) return false;
    size_t capacity = (size_t)term->edges[0].argument_count + term->edges[1].argument_count;
    if (capacity < term->edges[0].argument_count ||
        (invoke && term->operand_count > SIZE_MAX - capacity)) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "selected edge owner count overflow"); return false;
    }
    if (invoke) capacity += term->operand_count;
    if (tree) capacity += f->cell_count;
    capacity += pull;
    XrLirValue *owners = lower_alloc(c, capacity, sizeof(*owners));
    uint32_t values = c->module->functions[f->function.id - 1].value_count;
    uint32_t *positions = lower_alloc(c, values, sizeof(*positions));
    if ((capacity && !owners) || (values && !positions)) { xr_free(owners); xr_free(positions); return false; }
    uint32_t count = 0;
    if (invoke)
        for (uint32_t a = 0; a < term->operand_count; ++a) {
            XrLirValue id = term->operands[a];
            if (lower_operand_consumed(f, term, a)) continue;
            const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[id.id - 1];
            if (xr_lir_block_owner_type(c->module, value->type) && !lower_unowned_value(f, id) &&
                !positions[id.id - 1]) {
                owners[count] = id;
                positions[id.id - 1] = ++count;
            }
        }
    /* The block behind each edge of a pull takes something out of the Iterator. */
    if (pull && lower_managed_type(c, lower_value_type(f, f->pull.iterator)) && !lower_unowned_value(f, f->pull.iterator)) {
        owners[count] = f->pull.iterator;
        positions[f->pull.iterator.id - 1] = ++count;
    }
    bool good = true;
    /* An owner that only the cleanup reads still crosses every ordinary
     * edge, and the block behind that edge retires it. */
    for (uint32_t cell = 0; cell < f->cell_count && tree; ++cell) {
        if (!lower_unwind_owner(f, tree, cell) || positions[f->current[cell].id - 1]) continue;
        owners[count] = f->current[cell];
        positions[f->current[cell].id - 1] = ++count;
    }
    for (uint32_t e = 0; good && e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
            XrLirValue id = term->edges[e].arguments[a];
            if (!id.id) continue;
            const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[id.id - 1];
            if (!lower_managed_type(f->owner, value->type)) continue;
            if (lower_unowned_value(f, id)) continue;
            if (!positions[id.id - 1]) {
                owners[count] = id;
                positions[id.id - 1] = ++count;
            }
        }
    LowerEdgeOwners map = {owners, positions, count, values};
    /* The invoke receives its result and owners. Existing scalar state
     * reaches the original normal successor on the ordinary branch. */
    for (uint32_t e = 0; e < term->edge_count && good; ++e)
        if (!invoke || count || lower_leaves_loans(f, b, lower_term(c, f->source, b)))
            good = lower_selected_edge(f, b, e, &map, term);
    xr_free(positions); xr_free(owners);
    return good;
}
