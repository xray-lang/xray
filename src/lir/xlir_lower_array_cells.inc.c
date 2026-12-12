/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_array_cells.inc.c - Retire physical Cell identities after their actual CFG uses
 *
 * KEY CONCEPT:
 *   A synchronous borrower observes the original binding. Its physical owner
 *   remains at the original constructor and retires only on the selected path.
 */
static bool lower_physical_cell(const XrLirModule *m, const XrLirFunctionData *f, uint32_t index) {
    const XrLirValueData *value = &f->values[index];
    const XrLirInstructionView *producer = xr_lir_class_ref_payload(m, value->type) ?
        xr_lir_internal_value_definition(f, index + 1) : NULL;
    return (producer && producer->op == XR_LIR_CELL_NEW) ||
        value->type == XR_LIR_ARRAY_CELL || xr_lir_map_local_cell(m, value->type) ||
        value->type == XR_LIR_SET_I64_CELL || xr_lir_late_string_cell(f, value);
}
#include "xlir_lower_view_cells.inc.c"

enum { LOWER_CELL_LIVE_USE = 1, LOWER_CELL_INVOKE_USE = 2 };

/* Terminators have not been emitted yet. Account for their actual local
 * Cells before the last-use analysis can retire the original binding. */
static bool lower_array_cells_invoke_use(LowerFunction *f, uint32_t b, uint32_t value_count) {
    Lower *c = f->owner;
    const XrXirFunction *caller = f->source;
    const XrXirInstruction *call = lower_term(c, caller, b);
    if (!call) return false;
    const LowerClassCall *method = lower_invoke_method(c, caller, call);
    if (call->op != XR_XIR_INVOKE && !method) return true;
    uint32_t target = method ? method->callee - 1 : (uint32_t)call->immediate;
    const XrXirFunction *callee = &c->source->functions[target];
    if (lower_empty_error(callee->error_type)) return true;
    LowerArrayCells *cells = &f->array_cells;
    for (uint32_t a = 0; a < callee->parameter_count; ++a) {
        if (!lower_invoke_array_ref(c, callee->parameters[a])) continue;
        uint32_t input = lower_invoke_argument(caller, call, method, a);
        uint32_t binding = f->values[input].id;
        if (!binding || binding > value_count || !cells->indices[binding - 1]) continue;
        size_t at = (size_t)b * cells->count + cells->indices[binding - 1] - 1;
        cells->use[at] |= LOWER_CELL_INVOKE_USE;
        if (!cells->define[at]) cells->use[at] |= LOWER_CELL_LIVE_USE;
    }
    return true;
}
static void lower_array_cells_scan_body(LowerArrayCells *cells, uint32_t b, const XrLirBlockData *block) {
    for (uint32_t i = 0; i < block->instruction_count; ++i) {
        const XrLirInstructionView *op = &block->instructions[i].view;
        for (uint32_t a = 0; a < op->operand_count; ++a) {
            uint32_t owner = cells->indices[op->operands[a] - 1];
            if (owner) {
                size_t at = (size_t)b * cells->count + owner - 1;
                if (!cells->define[at]) cells->use[at] = 1;
            }
        }
        uint32_t owner = op->result ? cells->indices[op->result - 1] : 0;
        if (owner && op->op == XR_LIR_CELL_NEW)
            cells->define[(size_t)b * cells->count + owner - 1] = 1;
    }
}

/* INVOKE emits its String borrow after the physical body scan. Its exact
 * local Cell must stay alive through the call into either unique landing.
 * The receiver can then retire it without forwarding the borrowed handle. */
static bool lower_string_cell_invoke_uses(LowerFunction *f, const XrLirFunctionData *function,
    uint32_t block, const XrXirInstruction *call) {
    Lower *c = f->owner;
    if (call->op != XR_XIR_INVOKE) return true;
    const XrXirFunction *callee = &c->source->functions[call->immediate];
    if (lower_empty_error(callee->error_type)) return true;
    LowerArrayCells *cells = &f->array_cells;
    for (uint32_t a = 0; a < call->args[1]; ++a) {
        if (lower_type(c, callee->parameters[a]) != XR_LIR_STRING_CELL) continue;
        uint32_t argument = f->source->operands[call->args[0] + a];
        XrLirValue cell = f->values[argument];
        if (!cell.id || !xr_lir_late_string_cell(function, &function->values[cell.id - 1])) continue;
        uint32_t owner = cells->indices[cell.id - 1];
        if (!owner) return lower_unsupported(c, "recoverable String borrow without a physical Cell lifetime");
        size_t at = (size_t)block * cells->count + owner - 1;
        if (!cells->define[at]) cells->use[at] = 1;
        for (uint32_t e = 0; e < 2; ++e)
            cells->use[(size_t)call->targets[e] * cells->count + owner - 1] = 1;
    }
    return true;
}

static bool lower_array_cells_inventory(LowerFunction *f) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    LowerArrayCells *cells = &f->array_cells;
    for (uint32_t v = 0; v < function->value_count; ++v)
        if (lower_physical_cell(c->module, function, v) && !f->cell_retired[v] &&
            xr_lir_internal_value_definition(function, v + 1)) ++cells->count;
    if (!cells->count) return true;
    cells->owners = lower_alloc(c, cells->count, sizeof(*cells->owners));
    cells->indices = lower_alloc(c, function->value_count, sizeof(*cells->indices));
    size_t pairs = (size_t)f->source->block_count * cells->count;
    if (pairs / cells->count != f->source->block_count) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "physical Cell liveness size overflow"); return false;
    }
    cells->use = lower_alloc(c, pairs, 1);
    cells->define = lower_alloc(c, pairs, 1);
    cells->live = lower_alloc(c, pairs, 1);
    if (!cells->owners || !cells->indices || !cells->use || !cells->define || !cells->live) return false;
    uint32_t count = 0;
    for (uint32_t v = 0; v < function->value_count; ++v)
        if (lower_physical_cell(c->module, function, v) && !f->cell_retired[v] &&
            xr_lir_internal_value_definition(function, v + 1)) {
            cells->owners[count] = (XrLirValue){c->module, f->function.id, v + 1};
            cells->indices[v] = ++count;
        }
    XR_DCHECK(count == cells->count, "physical Cell inventory keeps one owner per constructor");
    uint32_t capture_owner = 0;
    if (f->capture_byte_cell) {
        uint32_t value = f->values[f->capture_byte_cell - 1].id;
        if (!value || value > function->value_count || !cells->indices[value - 1])
            return lower_unsupported(c, "capture append lost its local byte buffer");
        capture_owner = cells->indices[value - 1];
    }
    for (uint32_t v = 0; v < function->value_count; ++v) {
        const XrLirInstructionView *op = xr_lir_internal_value_definition(function, v + 1);
        if (op && (op->op == XR_LIR_ARRAY_BORROW || op->op == XR_LIR_MAP_BORROW || op->op == XR_LIR_SET_BORROW ||
            xr_lir_string_role(c->module, op) == XR_LIR_STRING_OP_BORROW_CELL))
            cells->indices[v] = cells->indices[op->operands[0] - 1];
    }
    for (uint32_t b = 0; b < f->source->block_count; ++b) if (f->reachable[b]) {
        /* Callbacks can run on any exit. Their borrows stay live until
         * the last active registration for the same Cell has run. */
        for (uint32_t frontier = f->source->blocks[b].frontier; f->cleanup_refs && frontier;) {
            uint32_t parent = 0, handler = 0;
            if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK)
                return lower_unsupported(c, "invalid registered Cell frontier");
            const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
            const XrLirValue *refs = f->cleanup_refs[frontier - 1];
            for (uint32_t a = 0; refs && a < registration->args[1]; ++a) {
                uint32_t ref = refs[a].id;
                uint32_t owner = ref ? cells->indices[ref - 1] : 0;
                if (owner) cells->use[(size_t)b * cells->count + owner - 1] |= LOWER_CELL_LIVE_USE;
            }
            frontier = parent;
        }
        if (capture_owner && lower_cleanup_nil_return(c, f->source, &f->source->blocks[b])) {
            /* This return has no data use. Keep the buffer through its
             * lexical close and retire it on the exit itself. */
            cells->use[(size_t)b * cells->count + capture_owner - 1] |= LOWER_CELL_LIVE_USE;
        }
        /* A body-local guard moves ordinary execution to a fresh block whose
         * failure successors retire the buffer independently. */
        uint32_t guarded_exit = capture_owner && f->exits && f->exits[b].id && f->exits[b].id != f->blocks[b].id ?
            f->exits[b].id : 0;
        /* A failure edge splits a body into pieces joined by the normal
         * edges of their FAIL_BR terminators. */
        for (uint32_t id = f->blocks[b].id, piece = 0; id && piece <= function->block_count; ++piece) {
            const XrLirBlockData *block = &function->blocks[id - 1];
            lower_array_cells_scan_body(cells, b, block);
            uint32_t current = id;
            id = 0;
            if (block->instruction_count) {
                const XrLirInstructionView *term = &block->instructions[block->instruction_count - 1].view;
                /* This split evaluates the Cell constructor only after the
                 * allocation succeeds. Its failure block owns no Array Cell. */
                if (term->op == XR_LIR_CHECKED_EMPTY_ARRAY)
                    lower_array_cells_scan_body(cells, b, &function->blocks[term->edges[0].target - 1]);
                if (term->op == XR_LIR_FAIL_BR && block->terminated) id = term->edges[0].target;
                else if (guarded_exit && current != guarded_exit &&
                    (xr_lir_pending_cleanup_failure(term->op) || term->op == XR_LIR_CHECKED_EMPTY_ARRAY))
                    id = term->edges[0].target;
            }
        }
        const XrXirInstruction *call = lower_term(c, f->source, b);
        if (!call || !lower_string_cell_invoke_uses(f, function, b, call)) return false;
    }
    if (!lower_view_cell_uses(f)) return false;
    for (uint32_t b = 0; b < f->source->block_count; ++b)
        if (f->reachable[b] && !lower_array_cells_invoke_use(f, b, function->value_count)) return false;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t n = f->ordered; n; --n) {
            uint32_t b = f->order[n - 1];
            const XrXirInstruction *term = lower_term(c, f->source, b);
            if (!term) return false;
            for (uint32_t owner = 0; owner < count; ++owner) {
                size_t at = (size_t)b * count + owner;
                bool live_in = (cells->use[at] & LOWER_CELL_LIVE_USE) != 0;
                if (!cells->define[at]) {
                    for (uint32_t e = 0; e < lower_edge_count(f->owner,f->source,term); ++e)
                        live_in |= cells->live[(size_t)term->targets[e] * count + owner] != 0;
                    /* A handler can be the last reader even when the normal
                     * successor no longer needs this binding. */
                    uint32_t handler = lower_recovery_handler(c, f->source, b);
                    if (handler) live_in |= cells->live[(size_t)handler * count + owner] != 0;
                }
                if (live_in && !cells->live[at]) { cells->live[at] = 1; changed = true; }
            }
        }
    }
    return true;
}

static bool lower_array_cell_drop_edge(const LowerFunction *f, uint32_t block,
    const XrXirInstruction *term, uint32_t edge, uint32_t owner) {
    const LowerArrayCells *cells = &f->array_cells;
    size_t at = (size_t)block * cells->count + owner;
    if (!cells->live[at] && !cells->define[at]) return false;
    bool any = (cells->use[at] & LOWER_CELL_INVOKE_USE) != 0;
    for (uint32_t e = 0; e < lower_edge_count(f->owner,f->source,term); ++e)
        any |= cells->live[(size_t)term->targets[e] * cells->count + owner] != 0;
    if (edge == UINT32_MAX) return !any;
    return any && !cells->live[(size_t)term->targets[edge] * cells->count + owner];
}
static bool lower_array_cells_edge(const LowerFunction *f, uint32_t block, uint32_t edge) {
    if (!f->array_cells.count) return false;
    const XrXirInstruction *term = lower_term(f->owner, f->source, block);
    if (!term) return false;
    for (uint32_t owner = 0; owner < f->array_cells.count; ++owner)
        if (lower_array_cell_drop_edge(f, block, term, edge, owner)) return true;
    return false;
}

/* A local byte buffer or string can stay live on only one successor of
 * a direct, unscoped call. Its cell belongs to the caller. */
static bool lower_invoke_local_cell(const LowerFunction *f, uint32_t block,
    const XrXirInstruction *call, uint32_t owner) {
    if (call->op != XR_XIR_INVOKE || f->source->blocks[block].frontier) return false;
    const XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    const XrLirValueData *cell = &function->values[f->array_cells.owners[owner].id - 1];
    return xr_lir_byte_array_cell(cell) || xr_lir_late_string_cell(function, cell);
}

static bool lower_array_cells_invoke_retires(const LowerFunction *f, uint32_t b, const XrXirInstruction *call) {
    const LowerArrayCells *cells = &f->array_cells;
    for (uint32_t owner = 0; owner < cells->count; ++owner)
        if (((cells->use[(size_t)b * cells->count + owner] & LOWER_CELL_INVOKE_USE) ||
                lower_invoke_local_cell(f, b, call, owner)) &&
            (lower_array_cell_drop_edge(f, b, call, 0, owner) ||
             lower_array_cell_drop_edge(f, b, call, 1, owner))) return true;
    return false;
}

static bool lower_directory_cells(LowerFunction *f, uint32_t b, XrLirBlock failure, XrLirSource source) {
    const LowerArrayCells *cells = &f->array_cells;
    if (!cells->count) return true;
    const XrXirInstruction *term = lower_term(f->owner, f->source, b);
    if (!term) return false;
    for (uint32_t n = cells->count; n; --n) {
        uint32_t owner = n - 1;
        size_t at = (size_t)b * cells->count + owner;
        if (!cells->live[at] && !cells->define[at]) continue;
        XrLirValue value = cells->owners[owner];
        if (lower_value_type(f, value) != XR_LIR_ARRAY_CELL)
            return lower_unsupported(f->owner, "checked directory read requires local Array cells");
        XrLirBlock release = lower_array_cell_drop_edge(f, b, term, UINT32_MAX, owner) ? f->blocks[b] : failure;
        XrLirInstruction drop = {.op=XR_LIR_ARRAY_CELL_DROP,.type=XR_LIR_UNIT,
            .operands=&value,.operand_count=1,.source=source};
        if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, release, &drop))) return false;
    }
    return true;
}

static XrLirOp lower_cell_drop_op(const XrLirModule *m, XrLirType type) {
    if (xr_lir_class_ref_payload(m, type)) return XR_LIR_CLASS_CELL_DROP;
    return xr_lir_map_local_cell(m, type) ? XR_LIR_MAP_CELL_DROP : type == XR_LIR_SET_I64_CELL ? XR_LIR_SET_CELL_DROP :
        type == XR_LIR_STRING_CELL ? XR_LIR_STRING_CELL_DROP : XR_LIR_ARRAY_CELL_DROP;
}

/* The landing kept the handler's live bindings. A failure other than a
 * panic bypasses that handler and retires the same owners before leaving. */
static bool lower_handler_cells_exit(LowerFunction *f, uint32_t handler, XrLirBlock rest,
    XrLirValue status, XrLirSource source) {
    Lower *c = f->owner;
    const LowerArrayCells *cells = &f->array_cells;
    for (uint32_t n = cells->count; n; --n) {
        if (!cells->live[(size_t)handler * cells->count + n - 1]) continue;
        XrLirValue cell = cells->owners[n - 1];
        XrLirInstruction drop = {.op=lower_cell_drop_op(c->module, lower_value_type(f, cell)),
            .type=XR_LIR_UNIT,.operands=&cell,.operand_count=1};
        if (!lower_build(c, xr_lir_emit_effect(c->module, rest, &drop))) return false;
    }
    XrLirInstruction leave = {.op=XR_LIR_FAIL_RETURN,.type=XR_LIR_UNIT,.operands=&status,
        .operand_count=1,.source=source};
    return lower_build(c, xr_lir_set_terminator(c->module, rest, &leave));
}

/* Fills each failure pad: it drops the physical Cells its point owns, those
 * live into the point's block or made before the point in it and not yet
 * dropped, except the ones the panic handler it enters still reads, and
 * continues to the landing. */
static bool lower_fail_cell_pads(LowerFunction *f) {
    if (!f->cell_pad_count) return true;
    Lower *c = f->owner;
    const LowerArrayCells *cells = &f->array_cells;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    /* Index by constructor result, not successor liveness. A temporary
     * Array or Map retired explicitly on success still owns its Cell at
     * an earlier failure point, even when no Cell crosses a source edge. */
    uint8_t *owned = lower_alloc(c, function->value_count, 1);
    XrLirValue *arguments = NULL;
    bool good = owned != NULL;
    for (uint32_t p = 0; good && p < f->cell_pad_count; ++p) {
        const LowerCellPad *pad = &f->cell_pads[p];
        memset(owned, 0, function->value_count);
        for (uint32_t k = 0; k < cells->count; ++k)
            owned[cells->owners[k].id - 1] = cells->live[(size_t)pad->block * cells->count + k];
        bool reached = false;
        for (uint32_t id = f->blocks[pad->block].id, piece = 0; id && !reached && piece <= function->block_count; ++piece) {
            const XrLirBlockData *block = &function->blocks[id - 1];
            reached = id == pad->point.id;
            uint32_t end = block->instruction_count;
            /* The point's own result exists only on its normal edge. */
            if (reached) while (end && block->instructions[end - 1].view.op != XR_LIR_FAIL_STATUS) --end;
            if (reached && end) end -= 2;
            for (uint32_t i = 0; i < end; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (v->op == XR_LIR_CELL_NEW && lower_physical_cell(c->module, function, v->result - 1))
                    owned[v->result - 1] = 1;
                if (v->op == XR_LIR_ARRAY_CELL_DROP || v->op == XR_LIR_MAP_CELL_DROP || v->op == XR_LIR_SET_CELL_DROP ||
                    v->op == XR_LIR_STRING_CELL_DROP || v->op == XR_LIR_CLASS_CELL_DROP)
                    owned[v->operands[0] - 1] = 0;
            }
            const XrLirInstructionView *term = block->instruction_count ?
                &block->instructions[block->instruction_count - 1].view : NULL;
            id = !reached && block->terminated && term && term->op == XR_LIR_FAIL_BR ? term->edges[0].target : 0;
        }
        if (!reached) {
            good = lower_unsupported(c, "failure pad outside its block's pieces");
            break;
        }
        uint32_t handler = lower_recovery_handler(c, f->source, pad->block);
        if (pad->rest.id)
            good = lower_handler_cells_exit(f, handler, pad->rest, pad->status, pad->source);
        for (uint32_t id = function->value_count; good && id; --id) {
            if (!owned[id - 1]) continue;
            uint32_t owner = cells->count ? cells->indices[id - 1] : 0;
            if (handler && owner && cells->live[(size_t)handler * cells->count + owner - 1]) continue;
            XrLirValue value = {c->module, f->function.id, id};
            XrLirInstruction drop = {.op = lower_cell_drop_op(c->module, lower_value_type(f, value)),
                .type = XR_LIR_UNIT, .operands = &value, .operand_count = 1};
            good = lower_build(c, xr_lir_emit_effect(c->module, pad->pad, &drop));
        }
        arguments = good ? lower_alloc(c, pad->parameters, sizeof(*arguments)) : NULL;
        good = good && arguments;
        for (uint32_t a = 0; good && a < pad->parameters; ++a)
            good = lower_build(c, xr_lir_block_parameter(c->module, pad->pad, a, &arguments[a]));
        XrLirInstruction enter = {.op = XR_LIR_BR, .type = XR_LIR_UNIT, .edge_count = 1,
            .edges = {{pad->landing, arguments, pad->parameters}}};
        good = good && lower_build(c, xr_lir_set_terminator(c->module, pad->pad, &enter));
        xr_free(arguments);
        arguments = NULL;
    }
    xr_free(owned);
    return good;
}

/* INVOKE dispatch follows ordinary retirement. A call specialized from
 * INVOKE, an iterator pull or a callback can fail before retirement, while
 * the block still owns even Cells its successors no longer need. */
static bool lower_fail_terminator_cells(LowerFunction *f, uint32_t b, XrLirBlock failure) {
    const LowerArrayCells *cells = &f->array_cells;
    if (!cells->count) return true;
    const XrXirInstruction *term = lower_term(f->owner, f->source, b);
    if (!term) return false;
    uint32_t handler = lower_recovery_handler(f->owner, f->source, b);
    for (uint32_t n = cells->count; n; --n) {
        uint32_t k = n - 1;
        size_t at = (size_t)b * cells->count + k;
        if ((!cells->live[at] && !cells->define[at]) ||
            (f->cells_retired_at_exit && lower_array_cell_drop_edge(f, b, term, UINT32_MAX, k)) ||
            (handler && cells->live[(size_t)handler * cells->count + k])) continue;
        XrLirInstruction drop = {.op = lower_cell_drop_op(f->owner->module, lower_value_type(f, cells->owners[k])),
            .type = XR_LIR_UNIT, .operands = &cells->owners[k], .operand_count = 1};
        if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, failure, &drop))) return false;
    }
    return true;
}

static bool lower_array_cells_release(LowerFunction *f, uint32_t from,
    const XrLirInstruction *term, uint32_t edge, XrLirBlock block) {
    if (!f->array_cells.count) return true;
    /* A landed assertion has no ordinary successor. Retire its Cells on
     * the failure edge, after recording the panic and ending dead loans.
     * A handler can still read the original binding. */
    if (term->op == XR_LIR_PANIC_ERROR && lower_assert_lands(f, from)) return true;
    const XrXirInstruction *source = lower_term(f->owner, f->source, from);
    if (!source) return false;
    for (uint32_t n = f->array_cells.count; n; --n) {
        uint32_t owner = n - 1;
        if (!lower_array_cell_drop_edge(f, from, source, edge, owner)) continue;
        XrLirType type = lower_value_type(f, f->array_cells.owners[owner]);
        XrLirInstruction drop = {.op = lower_cell_drop_op(f->owner->module, type), .type = XR_LIR_UNIT,
            .operands = &f->array_cells.owners[owner], .operand_count = 1, .source = term->source};
        if (!lower_build(f->owner, xr_lir_emit_effect(f->owner->module, block, &drop))) return false;
    }
    return true;
}
