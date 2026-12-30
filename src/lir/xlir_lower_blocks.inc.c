/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_blocks.inc.c - Function state, liveness and block parameters
 *
 * KEY CONCEPT:
 *   Reachability and live bindings determine the ordered parameters of each block.
 */
static void lower_function_free(LowerFunction *f) {
    xr_free(f->views.cleanups);
    xr_free(f->views.stores);
    xr_free(f->views.heads);
    xr_free(f->frame_bindings);
    xr_free(f->waits.awaits);
    xr_free(f->waits.entries);
    xr_free(f->sole_users);
    xr_free(f->reference_uses);
    xr_free(f->string_updates);
    xr_free(f->promoted_arrays);
    xr_free(f->array_values);
    xr_free(f->array_places);
    xr_free(f->value_blocks);
    xr_free(f->cell_elements);
    xr_free(f->unwind.targets);
    xr_free(f->unwind.sources);
    xr_free(f->unwind.status);
    xr_free(f->unwind.optional);
    xr_free(f->unwind.resumed);
    xr_free(f->unwind.defined);
    xr_free(f->unwind.named);
    xr_free(f->exits);
    xr_free(f->blocks);
    xr_free(f->values);
    xr_free(f->states);
    xr_free(f->current);
    xr_free(f->loans);
    xr_free(f->boxes);
    xr_free(f->hosts);
    xr_free(f->keys);
    lower_way_end(f);
    xr_free(f->view_loans.rows);
    xr_free(f->view_loans.origins);
    xr_free(f->view_loans.spans);
    xr_free(f->cell_types);
    xr_free(f->cell_for);
    xr_free(f->phis);
    xr_free(f->order);
    xr_free(f->stack);
    xr_free(f->next);
    xr_free(f->reachable);
    xr_free(f->deadline_checks);
    xr_free(f->use);
    xr_free(f->define);
    xr_free(f->live);
    xr_free(f->holds);
}

static bool lower_order(LowerFunction *f) {
    Lower *c = f->owner;
    uint32_t count = f->source->block_count;
    f->order = lower_alloc(c, count, sizeof(*f->order));
    f->stack = lower_alloc(c, count, sizeof(*f->stack));
    f->next = lower_alloc(c, count, sizeof(*f->next));
    f->reachable = lower_alloc(c, count, 1);
    f->blocks = lower_alloc(c, count, sizeof(*f->blocks));
    f->phis = lower_alloc(c, count, sizeof(*f->phis));
    if (!f->order || !f->stack || !f->next || !f->reachable || !f->blocks || !f->phis)
        return false;
    for (uint32_t b = 0; b < count && !f->unwind.targets; ++b)
        if (lower_unwind_block(c, f->source, b)) {
            f->unwind.targets = lower_alloc(c, count, sizeof(*f->unwind.targets));
            if (!f->unwind.targets) return false;
        }
    for (uint32_t b = 0; b < count && f->unwind.targets; ++b)
        f->unwind.targets[b] = lower_unwind_block(c, f->source, b);
    if (lower_automatic_test_deadline(c, c->function)) {
        f->deadline_checks = lower_alloc(c, count, 1);
        if (!f->deadline_checks) return false;
    }
    bool deadline_cycle = false;
    uint32_t depth = 1;
    f->stack[0] = 0;
    f->reachable[0] = 1;
    while (depth) {
        uint32_t b = f->stack[depth - 1];
        const XrXirInstruction *term = lower_term(c, f->source, b);
        if (!term)
            return false;
        uint32_t edges = lower_edge_count(c,f->source,term);
        /* A tree is visited first, so its blocks end the order: every wait
         * that can enter one comes before it. */
        uint32_t unwind = lower_unwind_target(f, b) != 0;
        if (f->next[b] < edges + unwind) {
            uint32_t target = unwind && !f->next[b] ? f->unwind.targets[b] - 1 : term->targets[f->next[b] - unwind];
            ++f->next[b];
            XR_DCHECK(target < count, "admission checked every reachable successor");
            /* A DFS edge to an active ancestor closes a cycle. */
            if (f->deadline_checks && f->reachable[target] == 1) {
                if (c->module->functions[f->function.id - 1].may_suspend)
                    return lower_unsupported(c, "test deadline requires a synchronous action throwing only TestFailure on a cycle");
                f->deadline_checks[b] = 1;
                deadline_cycle = true;
            }
            if (!f->reachable[target]) {
                f->reachable[target] = 1;
                f->stack[depth++] = target;
            }
        } else {
            f->order[f->ordered++] = b;
            f->reachable[b] = 2;
            --depth;
        }
    }
    if (f->deadline_checks && !deadline_cycle) {
        for (uint32_t i = 0; i < f->ordered; ++i) {
            uint32_t b = f->order[i];
            f->deadline_checks[b] = lower_term(c, f->source, b)->op == XR_XIR_RETURN;
        }
    }
    for (uint32_t i = 0; i < f->ordered / 2; ++i) {
        uint32_t saved = f->order[i];
        f->order[i] = f->order[f->ordered - i - 1];
        f->order[f->ordered - i - 1] = saved;
    }
    for (uint32_t i = 0; i < f->ordered; ++i) f->next[f->order[i]] = i;
    return lower_unwind_plan(f);
}

#include "xlir_lower_loans.inc.c"
#include "xlir_lower_view_loans.inc.c"
#include "xlir_lower_array_flow.inc.c"
#include "xlir_lower_consumed.inc.c"

static bool lower_frame_bindings(LowerFunction *f) {
    Lower *c = f->owner;
    if (!c->scalar_bindings) return true;
    f->frame_bindings = lower_alloc(c, f->value_count, 1);
    if (f->value_count && !f->frame_bindings) return false;
    const XrXirFunction *source = f->source;
    for (uint32_t p = 0; p < source->parameter_count; ++p)
        f->frame_bindings[p] = !lower_boxed(c, source, p) && (lower_type(c, source->parameters[p]) == XR_LIR_I64_CELL ||
            lower_owned_cell(c, c->function, p));
    for (uint32_t i = 0; i < source->instruction_count; ++i) {
        const XrXirInstruction *op = &source->instructions[i];
        if (lower_fixed_loan(c, source, op) != XR_XIR_NEVER) {
            uint32_t root = source->operands[op->args[0]];
            const XrXirInstruction *made = lower_place_definition(source, root);
            /* A parameter is already a reference. State keeps the actual
             * module slot. Only a local needs storage in this Frame. */
            if (made && made->op == XR_XIR_LOCAL_NEW) f->frame_bindings[root] = 1;
            continue;
        }
        bool call = op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE;
        bool indirect = op->op == XR_XIR_CALL_INDIRECT;
        if (!call && !indirect && op->op != XR_XIR_FUNCTION_REF) continue;
        uint32_t target = call ? c->functions[(uint32_t)op->immediate].id : 0;
        if (call && !target) continue;
        const XrLirFunctionData *callee = call ? &c->module->functions[target - 1] : NULL;
        for (uint32_t p = 0; p < op->args[1]; ++p) {
            uint32_t value = xr_xir_borrowed_binding(source, source->operands[op->args[0] + p]);
            if (lower_boxed(c, source, value)) continue;
            XrLirType carrier = lower_type(c, xr_xir_operand_type(source, source->operands[op->args[0] + p]));
            bool class_ref = (call && xr_lir_class_ref_payload(c->module, callee->parameter_types[p])) ||
                (indirect && xr_lir_class_ref_payload(c->module, carrier));
            if (indirect && ((!class_ref && carrier != XR_LIR_I64_CELL) ||
                lower_module_slot(c, c->function, value) != UINT32_MAX)) continue;
            if (call && ((!class_ref && callee->parameter_types[p] != XR_LIR_I64_REF) ||
                lower_module_slot(c,c->function,value) != UINT32_MAX)) continue;
            if (!class_ref && carrier != XR_LIR_I64_CELL &&
                !(value < f->value_count && lower_owned_cell(c, c->function, value))) continue;
            if (indirect && i && value == source->parameter_count + i - 1 &&
                lower_borrows_contents(source, value)) continue;
            /* A part, or a field of an unfinished object, is lent from a Cell of its own. */
            if (lower_part(c, source, op, p) != UINT32_MAX || lower_unfinished_field(source, value)) continue;
            bool found = false;
            for (uint32_t depth = 0; depth < f->value_count; ++depth) {
                if (value >= f->value_count) break;
                if (f->frame_bindings[value]) { found = true; break; }
                f->frame_bindings[value] = 1;
                if (value < source->parameter_count) { found = true; break; }
                const XrXirInstruction *producer = &source->instructions[value - source->parameter_count];
                if (producer->op == XR_XIR_LOCAL_NEW) { found = true; break; }
                if (producer->op != XR_XIR_COPY) break;
                value = producer->args[0];
            }
            if (!found) return lower_unsupported(c, call ? "scalar ref argument binding producer" : "captured scalar binding producer");
        }
    }
    return true;
}

static bool lower_cell_inventory(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint64_t values = (uint64_t) source->parameter_count + source->instruction_count;
    if (values > UINT32_MAX) {
        lower_error(c, XR_LIR_UNSUPPORTED, "Checked value index exceeds LIR capacity");
        return false;
    }
    f->value_count = (uint32_t) values;
    f->values = lower_alloc(c, f->value_count, sizeof(*f->values));
    f->cell_for = lower_alloc(c, f->value_count, sizeof(*f->cell_for));
    f->cell_types = lower_alloc(c, f->value_count, sizeof(*f->cell_types));
    f->cell_elements = lower_alloc(c, f->value_count, sizeof(*f->cell_elements));
    if ((f->value_count && (!f->values || !f->cell_for)) || !f->cell_types || !f->cell_elements)
        return false;
    for (uint32_t v = 0; v < f->value_count; ++v)
        f->cell_for[v] = UINT32_MAX;
    if (!lower_frame_bindings(f) || !lower_array_flow_inventory(f)) return false;
    for (uint32_t b = 0; b < source->block_count; ++b)
        if (f->reachable[b]) {
            const XrXirBlock *block = &source->blocks[b];
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                const XrXirInstruction *op = &source->instructions[i];
                uint32_t id = source->parameter_count + i;
                if (lower_direct_binding(c, source, id)) continue;
                if (op->op == XR_XIR_PLACE_TAKE && lower_shared_binding(f, op)) {
                    c->block = b;
                    c->instruction = i;
                    return lower_unsupported(c, "move out of a binding with another owner");
                }
                if (xr_xir_op_is_binding(op->op) && !lower_binding_storage(f, op) &&
                    !lower_managed_storage(f, op) && !lower_boxed(c, source, id) &&
                    !lower_unit_cell_access(c, source, op)) {
                    XR_DCHECK(f->cell_count < f->value_count,
                              "each state has one defining value");
                    f->cell_for[id] = f->cell_count;
                    f->cell_elements[f->cell_count] = lower_array_element(c, op->type);
                    f->cell_types[f->cell_count++] = lower_type(c, op->type);
                }
                lower_part_cells(f, op);
            }
        }
    return lower_array_flow_values(f);
}
static bool lower_cell_index(LowerFunction *f, uint32_t value, uint32_t *index) {
    if (value >= f->value_count || f->cell_for[value] == UINT32_MAX) {
        lower_unsupported(f->owner, "Cell escape, alias or nonlocal owner");
        return false;
    }
    *index = f->cell_for[value];
    XR_DCHECK(*index < f->cell_count, "state identifiers come from the local inventory");
    return true;
}

#include "xlir_lower_holds.inc.c"
static bool lower_liveness(LowerFunction *f) {
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    if (!f->cell_count)
        return true;
    if (source->block_count > SIZE_MAX / f->cell_count) {
        lower_error(c, XR_LIR_OUT_OF_MEMORY, "Cell state size overflow");
        return false;
    }
    size_t pairs = (size_t) source->block_count * f->cell_count;
    f->use = lower_alloc(c, pairs, 1);
    f->define = lower_alloc(c, pairs, 1);
    f->live = lower_alloc(c, pairs, 1);
    f->states = lower_alloc(c, pairs, sizeof(*f->states));
    f->current = lower_alloc(c, f->cell_count, sizeof(*f->current));
    f->loans = lower_alloc(c, f->cell_count, sizeof(*f->loans));
    f->hosts = lower_alloc(c, f->cell_count, sizeof(*f->hosts));
    if (f->unwind.targets) f->unwind.defined = lower_alloc(c, pairs, 1);
    if (!f->use || !f->define || !f->live || !f->states || !f->current || !f->loans || !f->hosts ||
        (f->unwind.targets && !f->unwind.defined) || !lower_holds(f))
        return false;
    for (uint32_t p = 0; f->array_values && p < source->parameter_count; ++p)
        if (f->array_values[p] != UINT32_MAX) f->define[f->array_values[p]] = 1;
    for (uint32_t p = 0; p < source->parameter_count; ++p)
        if (f->cell_for[p] != UINT32_MAX) f->define[f->cell_for[p]] = 1;
    for (uint32_t b = 0; b < source->block_count; ++b)
        if (f->reachable[b]) {
            const XrXirBlock *block = &source->blocks[b];
            bool waits = lower_unwind_target(f, b) != 0;
            lower_view_loan_define(f, b);
            for (uint32_t i = block->first; i < block->first + block->count; ++i) {
                const XrXirInstruction *op = &source->instructions[i];
                /* Whatever the tree of this block reads is initialized at each
                 * of its waits. A state written before the first one does not
                 * have to arrive from outside. */
                if (waits && lower_unwinds(c, source, op)) {
                    waits = false;
                    memcpy(&f->unwind.defined[(size_t)b * f->cell_count], &f->define[(size_t)b * f->cell_count],
                        f->cell_count);
                }
                lower_path_liveness(f, b, op);
                lower_array_flow_liveness(f, b, i);
                lower_loan_liveness(f, b, op);
                lower_view_loan_liveness(f, b, op);
                if (!lower_buffer_pointer_liveness(f, b, i)) return false;
                if (lower_buffer_scoped_call(c, op)) {
                    uint32_t cell;
                    if (!lower_cell_index(f, xr_xir_borrowed_binding(source, source->operands[op->args[0] + 2]), &cell))
                        return false;
                    size_t at = (size_t)b * f->cell_count + cell;
                    if (!f->define[at]) f->use[at] = 1;
                }
                if (lower_managed_storage(f, op) || lower_binding_storage(f, op) ||
                    lower_lent_reference(c, source, op) || lower_boxed_operation(c, source, op)) continue;
                if (!xr_xir_op_is_binding(op->op) && lower_module_slot(c, c->function, op->args[0]) != UINT32_MAX) continue;
                bool released = op->op == XR_XIR_RELEASE && lower_released_place(f, op->args[0]) &&
                    f->cell_for[op->args[0]] != UINT32_MAX;
                if (!xr_xir_op_is_binding(op->op) && !lower_state_read(source, op) && !released &&
                    !lower_state_write(source, op) && op->op != XR_XIR_STRING_APPEND)
                    continue;
                if (lower_unit_cell_access(c, source, op) ||
                    lower_direct_binding(c, source, source->parameter_count + i)) continue;
                c->block = b;
                c->instruction = i;
                uint32_t cell = 0;
                if (!lower_cell_index(
                        f, xr_xir_op_is_binding(op->op) ? source->parameter_count + i : op->args[0],
                        &cell))
                    return false;
                size_t at = (size_t) b * f->cell_count + cell;
                if (lower_state_read(source, op) || released || op->op == XR_XIR_STRING_APPEND) {
                    if (!f->define[at])
                        f->use[at] = 1;
                    /* A take reads the incoming owner and kills the binding on this path. */
                    if (op->op == XR_XIR_STRING_APPEND || released || op->op == XR_XIR_PLACE_TAKE)
                        f->define[at] = 1;
                } else {
                    if (!f->define[at] && f->holds && f->holds[at] && lower_replaces(f, op)) f->use[at] = 1;
                    f->define[at] = 1;
                }
            }
        }
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t n = f->ordered; n; --n) {
            uint32_t b = f->order[n - 1];
            const XrXirInstruction *term = lower_term(c, source, b);
            if (!term)
                return false;
            uint32_t unwind = lower_unwind_target(f, b);
            for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
                size_t at = (size_t) b * f->cell_count + cell;
                bool needed = f->use[at] != 0 || (unwind && !f->unwind.defined[at] &&
                    f->live[(size_t)(unwind - 1) * f->cell_count + cell]);
                if (!f->define[at])
                    for (uint32_t e = 0; e < lower_edge_count(f->owner,f->source,term); ++e)
                        needed =
                            needed || f->live[(size_t) term->targets[e] * f->cell_count + cell];
                if (needed && !f->live[at] && (!f->holds || f->holds[at])) {
                    f->live[at] = 1;
                    changed = true;
                }
            }
        }
    }
    return true;
}

/* A discarded result that still arrives on the normal edge must be
 * retired on entry, before another guard inventories the live owners. */
static bool lower_discard_received(const LowerFunction *f, uint32_t block) {
    const XrXirBlock *source = &f->source->blocks[block];
    const XrXirInstruction *start = &f->source->instructions[source->first];
    return start->op == XR_XIR_INVOKE_DISCARD;
}
static XrLirType lower_invoke_parameter(const LowerFunction *f, uint32_t block) {
    const XrXirBlock *source = &f->source->blocks[block];
    const XrXirInstruction *start = &f->source->instructions[source->first];
    if (start->op == XR_XIR_INVOKE_RESULT) {
        const XrXirInstruction *origin = &f->source->instructions[start->immediate];
        if (origin->op == XR_XIR_TASK_AWAIT_RESULT) return XR_LIR_TYPE_INVALID;
        return lower_type(f->owner,start->type);
    }
    if (start->op == XR_XIR_INVOKE_DISCARD) {
        const XrXirInstruction *call = &f->source->instructions[start->immediate];
        if (call->op == XR_XIR_INVOKE_INDIRECT && call->type != XR_XIR_UNIT &&
            !lower_empty_invoke(f->owner, f->source, call)) {
            const XrXirBlock *failure = &f->source->blocks[call->targets[1]];
            const XrXirInstruction *exit = lower_invoke_landing_exit(f->source, failure);
            if (exit && lower_invoke_consumes_error(f->owner, f->source, call, failure, exit))
                return lower_type(f->owner, call->type);
        }
    }
    if (start->op != XR_XIR_INVOKE_ERROR) return XR_LIR_TYPE_INVALID;
    XrXirType error = lower_origin_error(f->owner,f->source,&f->source->instructions[start->immediate]);
    return error == XR_XIR_UNIT ? XR_LIR_TYPE_INVALID : lower_type(f->owner,error);
}

/* Whether the call borrows an argument its own block has to release after it. */
static bool lower_invoke_carries_argument(const LowerFunction *f, const XrXirInstruction *call) {
    if (call->op != XR_XIR_INVOKE && call->op != XR_XIR_INVOKE_INDIRECT) return false;
    const Lower *c = f->owner;
    const LowerClassCall *method = lower_invoke_method(c, f->source, call);
    uint32_t count = call->args[1] + (method != NULL);
    for (uint32_t a = 0; a < count; ++a) {
        uint32_t argument = lower_invoke_argument(f->source, call, method, a);
        XrXirType type = xr_xir_operand_type(f->source, argument);
        if (lower_invoke_owner_parameter(c, type) &&
            !lower_invoke_borrows_formal(c, f->source, argument, type) &&
            !lower_borrowed_callable(f, argument) && !lower_call_consumes(c, f->source, call, method, a)) return true;
    }
    return false;
}

/* A checked call moves owners through the protocol of its selected edges
 * when it borrows an admitted caller-local managed operand, or when such an
 * owner is live into either successor. The decision reads only liveness, so
 * block parameters and the call terminator agree on it. A recovered
 * assertion or catch receives the same binding as its error dispatch. An
 * owner that the cleanup of a cancelled call reads crosses with the others. */
static bool lower_invoke_owner_edges(const LowerFunction *f, uint32_t b, const XrXirInstruction *call) {
    if (lower_invoke_carries_argument(f, call) || lower_leaves_loans(f, b, call)) return true;
    uint32_t tree = lower_unwind_exit(f, b);
    for (uint32_t cell = 0; cell < f->cell_count; ++cell) {
        XrLirType type = f->cell_types[cell];
        if (!xr_lir_block_owner_type(f->owner->module, type) ||
            !(f->live[(size_t)call->targets[0] * f->cell_count + cell] ||
              f->live[(size_t)call->targets[1] * f->cell_count + cell] ||
              (tree && f->live[(size_t)(tree - 1) * f->cell_count + cell]))) continue;
        return true;
    }
    return false;
}

static bool lower_block_state_parameter(const LowerFunction *f, uint32_t block, uint32_t cell) {
    if (!f->live[(size_t)block * f->cell_count + cell]) return false;
    const Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    uint32_t predecessor = lower_invoke_failure_predecessor(c, source, block);
    if (!predecessor) return true;
    const XrXirInstruction *call = lower_term(f->owner, source, predecessor - 1);
    if (!call) return false;
    return (xr_lir_block_owner_type(c->module, f->cell_types[cell]) &&
        lower_invoke_owner_edges(f, predecessor - 1, call)) || lower_call_edits(f, call, cell);
}

/* Later passes meet a definition before its uses only when no edge of the
 * control flow runs backwards, except to close a loop. The source order has
 * that property unless copies of a cleanup follow the exits that enter them. */
static bool lower_source_order(const LowerFunction *f) {
    for (uint32_t b = 0; b < f->source->block_count; ++b) {
        if (!f->reachable[b]) continue;
        const XrXirInstruction *term = lower_term(f->owner, f->source, b);
        uint32_t edges = term ? lower_edge_count(f->owner, f->source, term) : 0;
        for (uint32_t e = 0; e < edges; ++e)
            if (term->targets[e] < b && f->next[term->targets[e]] > f->next[b]) return false;
        if (lower_unwind_target(f, b) && f->unwind.targets[b] <= b) return false;
    }
    return true;
}
/* Creates the block of source block B, with a parameter for the value its
 * predecessor produces, for each PHI and for each state that lives there. */
static bool lower_block_open(LowerFunction *f, uint32_t b) {
    if (f->blocks[b].id) return true;
    Lower *c = f->owner;
    const XrXirFunction *source = f->source;
    const XrXirBlock *block = &source->blocks[b];
    uint32_t phis = 0, count = 0;
    while (!lower_optional_error_join(c,b) && phis < block->count &&
           source->instructions[block->first + phis].op == XR_XIR_PHI)
        ++phis;
    f->phis[b] = phis;
    XrLirType produced = lower_invoke_parameter(f,b);
    uint32_t offset = produced != XR_LIR_TYPE_INVALID;
    count = phis + offset;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f,b,cell)) {
            if (count == UINT32_MAX) {
                lower_error(c, XR_LIR_UNSUPPORTED, "block parameter capacity exceeded");
                return false;
            }
            ++count;
        }
    bool status = lower_unwind_receives(f, b);
    count += status;
    XrLirType *types = lower_alloc(c, count, sizeof(*types));
    if (count && !types)
        return false;
    if (produced) types[0] = produced;
    for (uint32_t p = 0; p < phis; ++p)
        types[offset+p] = lower_type(c,lower_error_operand(c,source,
            source->parameter_count + block->first + p));
    uint32_t position = phis + offset;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f,b,cell))
            types[position++] = f->cell_types[cell];
    if (status) types[position++] = XR_LIR_U8;
    XR_DCHECK(position == count, "block parameter order matches the live-in inventory");
    bool good = lower_build(
        c, xr_lir_add_block(c->module, f->function, types, count, &f->blocks[b]));
    xr_free(types);
    if (!good)
        return false;
    if (produced) {
        XrLirValue *value = &f->values[source->parameter_count + block->first];
        if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], 0, value))) return false;
        if (produced == XR_LIR_ARRAY) {
            XrLirArrayShape shape = {lower_array_element(c, source->instructions[block->first].type)};
            if (!lower_build(c, xr_lir_set_array_shape(c->module, *value, &shape))) return false;
        }
    }
    for (uint32_t p = 0; p < phis; ++p) {
        XrLirValue *value = &f->values[source->parameter_count + block->first + p];
        if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], offset+p, value)))
            return false;
        XrXirType type = source->instructions[block->first + p].type;
        if (lower_array_element(c, type)) {
            XrLirArrayShape shape = {lower_array_element(c, type)};
            if (!lower_build(c, xr_lir_set_array_shape(c->module, *value, &shape))) return false;
        }
    }
    position = phis + offset;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f,b,cell)) {
            if (f->cell_types[cell] == XR_LIR_ARRAY) {
                XrLirValue parameter = {0};
                XrLirArrayShape shape = {f->cell_elements[cell]};
                if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], position, &parameter)) ||
                    !lower_build(c, xr_lir_set_array_shape(c->module, parameter, &shape))) return false;
            }
            if (xr_lir_internal_slice_type(c->module, f->cell_types[cell])) {
                XrLirValue parameter = {0};
                if (!lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], position, &parameter)) ||
                    !lower_view_store(f, cell, parameter)) return false;
            }
            ++position;
        }
    return !status || lower_build(c, xr_lir_block_parameter(c->module, f->blocks[b], count - 1, &f->unwind.status[b]));
}
static bool lower_blocks(LowerFunction *f) {
    Lower *c = f->owner;
    bool natural = lower_source_order(f);
    for (uint32_t i = 0; i < (natural ? f->source->block_count : f->ordered); ++i) {
        uint32_t b = natural ? i : f->order[i];
        if (f->reachable[b] && !(f->unwind.optional && f->unwind.optional[b]) && !lower_block_open(f, b)) return false;
    }
    return lower_build(c, xr_lir_set_entry(c->module, f->function, f->blocks[0]));
}
