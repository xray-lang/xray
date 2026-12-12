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
/* A synthetic copy at a terminator runs after the body and its failure
 * pads have been closed. Its sole failure is a physical retain failure:
 * no guest handler may take it. A selected edge has already retired both
 * the source's dead Cells and its own dead Cells. A direct copy precedes
 * either retirement. */
static bool lower_copy_retire(LowerFunction *f, uint32_t b, uint32_t edge, XrLirBlock failure,
    const LowerGuardOwners *owners, bool returned) {
    Lower *c = f->owner;
    const LowerArrayCells *cells = &f->array_cells;
    const XrXirInstruction *term = lower_term(c, f->source, b);
    if (!term) return false;
    for (uint32_t k = cells->count; k-- > 0;) {
        size_t at = (size_t)b * cells->count + k;
        if (!cells->live[at] && !cells->define[at]) continue;
        if (edge != UINT32_MAX && (lower_array_cell_drop_edge(f, b, term, UINT32_MAX, k) ||
            lower_array_cell_drop_edge(f, b, term, edge, k))) continue;
        XrLirInstruction drop = {.op=lower_cell_drop_op(c->module, lower_value_type(f, cells->owners[k])),
            .type=XR_LIR_UNIT,.operands=&cells->owners[k],.operand_count=1};
        if (!lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    uint32_t frontier = f->source->blocks[b].frontier;
    if (!lower_recovery_role(f, failure, frontier) || !lower_recovery_unwind(f, failure, frontier, 0,
        (LowerCleanupTransfer){owners->values, owners->count - 1, 1})) return false;
    /* The last owner (the copy) did not come into existence. */
    for (uint32_t a = owners->count - 1; a-- > 0;) {
        XrLirValue value = {0};
        XrLirInstruction drop = {.op=lower_fail_release(f, owners->types[a]),.type=XR_LIR_UNIT,
            .operands=&value,.operand_count=1};
        if (!lower_build(c, xr_lir_block_parameter(c->module, failure, a + 1, &value)) ||
            !lower_build(c, xr_lir_emit_effect(c->module, failure, &drop))) return false;
    }
    XrLirSource source = lower_source(c);
    /* Return already released persistent Task owners. For a single jump,
     * its region exit released owners which do not reach the destination. */
    uint32_t only = LOWER_NO_BLOCK;
    if (term->op == XR_XIR_JUMP || term->op == XR_XIR_CLEANUP_LEAVE) only = term->targets[0];
    if (!returned && (!lower_task_releases(f, b, c->instruction, failure, XR_LIR_TASK_UNWIND_RELEASE,
            source, 0, LOWER_NO_BLOCK, only, NULL) ||
        !lower_fail_task_temporaries(f, b, c->instruction, failure, source))) return false;
    if (f->lexical.count && !lower_lexical_unwind_to(f, failure,
        edge == UINT32_MAX ? f->lexical.term_scope[b] : f->lexical.outgoing[b], 0)) return false;
    XrLirValue status = {0};
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
        .source=source};
    return lower_build(c, xr_lir_block_parameter(c->module, failure, 0, &status)) &&
        lower_build(c, xr_lir_set_terminator(c->module, failure, &leave));
}

/* Copies in a selected bridge only forward the bridge's own operands.
 * Rewriting the source block here would change its other successor. */
static bool lower_copy_status(LowerFunction *f, uint32_t b, uint32_t edge, XrLirBlock *block,
    XrLirValue copy, XrLirInstruction *term, XrLirValue *parameters, uint32_t count) {
    Lower *c = f->owner;
    XrLirType type = lower_value_type(f, copy);
    if (!lower_task_recovered(f) ||
        !(type == XR_LIR_ARRAY || xr_lir_map_value_type(c->module, type) || type == XR_LIR_SET_I64))
        return true;
    LowerGuardOwners owners = {0};
    bool admitted = false;
    bool good = lower_fail_owners(f, *block, copy.id, &owners, &admitted);
    if (good && (!admitted || !owners.count || owners.values[owners.count - 1].id != copy.id))
        good = lower_unsupported(c, "collection copy with a borrowed or held owner");
    XrLirBlock normal = {0}, failure = {0};
    XrLirType *types = good ? lower_alloc(c, owners.count, sizeof(*types)) : NULL;
    if (types) {
        types[0] = XR_LIR_U8;
        for (uint32_t a = 1; a < owners.count; ++a) types[a] = owners.types[a - 1];
    }
    good = good && types &&
        lower_build(c, xr_lir_add_block(c->module, f->function, owners.types, owners.count, &normal)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, types, owners.count, &failure)) &&
        lower_fail_shapes(f, normal, owners.values, owners.count, 0) &&
        lower_fail_shapes(f, failure, owners.values, owners.count - 1, 1) &&
        /* The registration belongs to the final branch. A failed retain
         * while preparing its arguments still precedes that registration. */
        lower_recovery_role(f, edge == UINT32_MAX && lower_term(c, f->source, b)->op == XR_XIR_CLEANUP_REGISTER ?
            *block : normal, f->source->blocks[b].frontier) &&
        lower_copy_retire(f, b, edge, failure, &owners, term->op == XR_LIR_RET);
    if (good) {
        XrLirSource source = lower_source(c);
        XrLirValue status = {0};
        XrLirInstruction read = {.op=XR_LIR_FAIL_STATUS,.type=XR_LIR_U8,.source=source};
        XrLirInstruction branch = {.op=XR_LIR_FAIL_BR,.type=XR_LIR_UNIT,.operands=&status,.operand_count=1,
            .edge_count=2,.edges={{normal, owners.values, owners.count}, {failure, owners.values, owners.count - 1}},
            .source=source};
        good = lower_build(c, xr_lir_emit_value(c->module, *block, &read, &status)) &&
            lower_build(c, xr_lir_set_terminator(c->module, *block, &branch));
    }
    for (uint32_t a = 0; good && a < owners.count; ++a) {
        XrLirValue continued = {0};
        good = lower_build(c, xr_lir_block_parameter(c->module, normal, a, &continued));
        owners.forward[owners.values[a].id - 1] = continued.id;
    }
    if (good) {
        lower_guard_forward(&owners, parameters, count);
        lower_guard_forward(&owners, (XrLirValue *)term->operands, term->operand_count);
        for (uint32_t e = 0; e < term->edge_count; ++e)
            lower_guard_forward(&owners, (XrLirValue *)term->edges[e].arguments, term->edges[e].argument_count);
        *block = normal;
    }
    xr_free(types);
    xr_free(owners.types);
    xr_free(owners.values);
    xr_free(owners.forward);
    return good;
}

static bool lower_edge_owners(LowerFunction *f, uint32_t b, uint32_t ordinal, XrLirBlock *block,
    XrLirInstruction *term, XrLirValue *parameters, uint32_t count) {
    XrLirEdge *edge = &term->edges[0];
    XrLirValue *args = (XrLirValue *)edge->arguments;
    bool managed = false;
    for (uint32_t a = 0; a < edge->argument_count; ++a) managed |= lower_managed_type(f->owner, lower_value_type(f, args[a]));
    if (!managed) return true;
    uint32_t values = f->owner->module->functions[f->function.id - 1].value_count;
    uint8_t *seen = lower_alloc(f->owner, values, 1);
    uint8_t *copy = lower_alloc(f->owner, edge->argument_count, 1);
    bool good = seen && copy;
    /* Decide against the original IDs, before a copy can split the block. */
    for (uint32_t a = 0; good && a < edge->argument_count; ++a) {
        const XrLirValueData *value = &f->owner->module->functions[f->function.id - 1].values[args[a].id - 1];
        if (!lower_managed_type(f->owner, value->type)) continue;
        copy[a] = (value->parameter && !value->block) || seen[args[a].id - 1];
        seen[args[a].id - 1] = 1;
    }
    for (uint32_t a = 0; good && a < edge->argument_count; ++a) {
        if (!copy[a]) continue;
        good = lower_edge_copy(f, *block, args[a], &args[a]) &&
            lower_copy_status(f, b, ordinal, block, args[a], term, parameters, count);
    }
    xr_free(copy);
    xr_free(seen);
    return good;
}

typedef struct LowerEdgeOwners {
    const XrLirValue *values;
    const uint32_t *positions;
    uint32_t count;
} LowerEdgeOwners;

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
    const XrXirInstruction *call = invoke || await ? lower_term(c, f->source, from) : NULL;
    uint32_t target = invoke ? call->targets[ordinal] : 0;
    XrLirType produced = invoke ?
        (ordinal ? lower_type(c,lower_origin_error(c,f->source,call)) : term->type) :
        await ? (ordinal ? lower_type(c,lower_task_error(c,xr_xir_operand_type(f->source,call->args[0]))) : term->type) :
        XR_LIR_UNIT;
    uint32_t offset = produced != XR_LIR_UNIT;
    uint32_t forwarded = invoke ? lower_invoke_parameter(f,target) != XR_LIR_TYPE_INVALID : await && offset;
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
    uint32_t frontier = f->source->blocks[from].frontier;
    if (good && frontier) {
        /* Splitting a conditional edge leaves its registered cleanups active. */
        const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
        uint32_t cleanup = lower_cleanup_target(f, registration).id;
        good = lower_build(c, xr_lir_internal_cleanup_block(c->module, block, cleanup, 0, NULL, 0));
    }
    XrLirValue result = {0};
    if (good && offset) {
        good = lower_build(c, xr_lir_block_parameter(c->module, block, 0, &result));
        if (good && produced == XR_LIR_ARRAY) {
            XrLirArrayShape shape = {lower_array_element(c,call->type)};
            good = lower_build(c, xr_lir_set_array_shape(c->module, result, &shape));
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
    if (good) good = lower_array_cells_release(f, from, term, ordinal, block);
    for (uint32_t a = 0; a < edge->argument_count && good; ++a) {
        arguments[a + forwarded] = edge->arguments[a];
        uint32_t position = owners->positions[arguments[a + forwarded].id - 1];
        if (position) {
            arguments[a + forwarded] = parameters[position - 1];
            transferred[position - 1] = 1;
        }
    }
    XrLirEdge selected = {edge->target, arguments, edge->argument_count + forwarded};
    XrLirBlock tail = block;
    XrLirInstruction branch = {.op = XR_LIR_BR, .type = XR_LIR_UNIT, .edge_count = 1,
        .edges = {selected}, .source = lower_source(c)};
    if (good) good = lower_edge_owners(f, from, ordinal, &tail, &branch, parameters, count);
    for (uint32_t i = 0; i < count && good; ++i) {
        if (!transferred[i]) {
            XrLirInstruction drop = {.op = lower_drop_operation(types[i + offset]),
                .type = XR_LIR_UNIT, .operands = &parameters[i], .operand_count = 1, .source = lower_source(c)};
            good = lower_build(c, xr_lir_emit_effect(c->module, tail, &drop));
        }
    }
    if (good) good = lower_build(c, xr_lir_set_terminator(c->module, tail, &branch));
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
            if (original > values) continue; /* a forwarded owner */
            const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[original - 1];
            if (!value->parameter || value->block || !xr_lir_invoke_edge_owner_type(c->module, value->type))
                continue;
            if (!copies && !(copies = lower_alloc(c, values, sizeof(*copies)))) return false;
            XrLirValue *copy = &copies[original - 1];
            if (!copy->id) good = lower_edge_copy(f, f->blocks[b], args[a], copy) &&
                lower_copy_status(f, b, UINT32_MAX, &f->blocks[b], *copy, term, copies, values);
            args[a] = *copy;
        }
    }
    xr_free(copies);
    return good;
}

/* The selected landing retires only a supported local Cell or an actual invoke borrow. */
static bool lower_invoke_cell_retirement(LowerFunction *f, uint32_t block) {
    Lower *c = f->owner;
    const XrXirInstruction *call = lower_term(c, f->source, block);
    if (!call || f->source->blocks[block].frontier) return false;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    for (uint32_t owner = 0; owner < f->array_cells.count; ++owner) {
        if (lower_invoke_local_cell(f, block, call, owner) ||
            xr_lir_invoke_landing_cell(c->module, &function->values[f->array_cells.owners[owner].id - 1]) ||
            (f->array_cells.use[(size_t)block * f->array_cells.count + owner] & LOWER_CELL_INVOKE_USE))
            continue;
        if (lower_array_cell_drop_edge(f, block, call, 0, owner) ||
            lower_array_cell_drop_edge(f, block, call, 1, owner)) return false;
    }
    return true;
}

static bool lower_selected_edges(LowerFunction *f, uint32_t b, XrLirInstruction *term) {
    if (term->edge_count < 2)
        return !term->edge_count || lower_edge_owners(f, b, UINT32_MAX, &f->blocks[b], term, NULL, 0);
    Lower *c = f->owner;
    bool invoke = xr_lir_typed_invoke(term->op);
    bool managed = invoke, cells = false;
    for (uint32_t e = 0; e < term->edge_count; ++e)
        cells |= lower_array_cells_edge(f, b, e);
    for (uint32_t e = 0; e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a)
            managed |= lower_managed_type(f->owner, lower_value_type(f, term->edges[e].arguments[a]));
    if (!managed && !cells) return true;
    if (invoke && cells && !lower_invoke_cell_retirement(f, b))
        return lower_unsupported(c, "managed Cell retirement across invoke successor");
    if (invoke && !lower_invoke_borrowed_owners(f, b, term)) return false;
    size_t capacity = (size_t)term->edges[0].argument_count + term->edges[1].argument_count;
    if (capacity < term->edges[0].argument_count ||
        (invoke && term->operand_count > SIZE_MAX - capacity)) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "selected edge owner count overflow"); return false;
    }
    if (invoke) capacity += term->operand_count;
    XrLirValue *owners = lower_alloc(c, capacity, sizeof(*owners));
    uint32_t values = c->module->functions[f->function.id - 1].value_count;
    uint32_t *positions = lower_alloc(c, values, sizeof(*positions));
    if ((capacity && !owners) || (values && !positions)) { xr_free(owners); xr_free(positions); return false; }
    uint32_t count = 0;
    if (invoke)
        for (uint32_t a = 0; a < term->operand_count; ++a) {
            XrLirValue id = term->operands[a];
            const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[id.id - 1];
            if (xr_lir_invoke_edge_owner_type(c->module, value->type) && (!value->parameter || value->block) &&
                !positions[id.id - 1]) {
                owners[count] = id;
                positions[id.id - 1] = ++count;
            }
        }
    bool good = true;
    for (uint32_t e = 0; good && e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
            XrLirValue id = term->edges[e].arguments[a];
            const XrLirValueData *value = &c->module->functions[f->function.id - 1].values[id.id - 1];
            if (!lower_managed_type(f->owner, value->type)) continue;
            if (invoke && !xr_lir_invoke_forward_owner_type(c->module, term->op, value->type)) {
                good = lower_unsupported(c,"non-String state across invoke successor");
                break;
            }
            if (value->parameter && !value->block) continue;
            if (!positions[id.id - 1]) {
                owners[count] = id;
                positions[id.id - 1] = ++count;
            }
        }
    if (good && invoke && !count && !cells) good = lower_unsupported(c,"invoke has no local owner");
    bool array_retirement = term->op == XR_LIR_INVOKE && cells &&
        lower_array_cells_invoke_retires(f, b, lower_term(c, f->source, b));
    LowerEdgeOwners map = {owners, positions, count};
    /* The invoke receives its result and owners. Existing scalar state
     * reaches the original normal successor on the ordinary branch. */
    for (uint32_t e = 0; e < term->edge_count && good; ++e)
        if ((managed && (!invoke || count)) || lower_array_cells_edge(f, b, e) ||
            (!e && array_retirement && term->edges[e].argument_count))
            good = lower_selected_edge(f, b, e, &map, term);
    xr_free(positions); xr_free(owners);
    return good;
}
