/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_terminators.inc.c - Successor arguments and control transfers
 *
 * KEY CONCEPT:
 *   Each outgoing edge carries the arguments and owners of its destination.
 */
/* The metadata a report of an error of TYPE takes. An erased Error carries
 * its own, so it takes none. */
static bool lower_error_report(Lower *c, XrLirType type, uint64_t *literal) {
    XrLirLiteral metadata = {0};
    if (type != XR_LIR_ERASED_ERROR && !lower_build(c, xr_lir_error_literal(c->module, type, &metadata))) return false;
    *literal = metadata.id;
    return true;
}
/* Carries an error on as BOUND: unchanged, as part of a larger error union,
 * which takes the value over, or as an erased Error, which copies it. */
static bool lower_error_carried(Lower *c, XrLirBlock block, XrLirType bound, bool owned, XrLirValue *value) {
    XrLirType actual = c->module->functions[block.function - 1].values[value->id - 1].type;
    if (actual == bound) return true;
    bool erased = bound == XR_LIR_ERASED_ERROR;
    XrLirValue carried = {0};
    XrLirInstruction convert = {.op=erased ? XR_LIR_ERROR_SNAPSHOT : XR_LIR_SUM_WIDEN, .type=bound,
        .operands=value, .operand_count=1, .source=lower_source(c)};
    XrLirInstruction drop = {.op=lower_drop_operation(actual), .type=XR_LIR_UNIT, .operands=value,
        .operand_count=1, .source=lower_source(c)};
    if ((erased && !lower_error_report(c, actual, &convert.bits)) ||
        !lower_build(c, xr_lir_emit_value(c->module, block, &convert, &carried)) ||
        (erased && owned && lower_managed_type(c, actual) &&
            !lower_build(c, xr_lir_emit_effect(c->module, block, &drop)))) return false;
    *value = carried;
    return true;
}
static bool lower_edge_arguments(LowerFunction *f, uint32_t from, uint32_t target, XrLirEdge *edge, LowerEdgeForm emit) {
    Lower *c = f->owner;
    const XrXirBlock *block = &f->source->blocks[target];
    uint32_t count = f->phis[target];
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f,target,cell)) ++count;
    bool status = lower_unwind_receives(f, target);
    count += status;
    XrLirValue *arguments = lower_alloc(c, count, sizeof(*arguments));
    if (count && !arguments)
        return false;
    // A split can move this block's terminator, but a backedge still enters its original block.
    *edge = (XrLirEdge) {target == from ? f->active_entry : f->blocks[target], arguments, count};
    for (uint32_t p = 0; p < f->phis[target]; ++p) {
        const XrXirInstruction *phi = &f->source->instructions[block->first + p];
        if (phi->args[0] > f->source->operand_count ||
            phi->args[1] > f->source->operand_count - phi->args[0]) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked PHI range");
            return false;
        }
        bool found = false;
        for (uint32_t a = 0; a + 1 < phi->args[1]; a += 2)
            if (f->source->operands[phi->args[0] + a] == from) {
                uint32_t input = f->source->operands[phi->args[0] + a + 1];
                found = true;
                /* A query makes no owner, neither a literal nor an empty one. */
                if (!emit && lower_literal(f, input)) break;
                if (!lower_value(f, input, &arguments[p])) return false;
                XrXirType into = phi->type == XR_XIR_ERROR ?
                    lower_catch_type(c, f->source, f->source->parameter_count + block->first + p) : XR_XIR_UNIT;
                if (emit && (into == XR_XIR_ERROR || lower_is_error_union(c, into)) &&
                    !lower_error_carried(c, f->blocks[from], lower_type(c, into),
                        !lower_unowned_value(f, arguments[p]), &arguments[p])) return false;
                break;
            }
        if (!found) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "Checked PHI has no incoming edge value");
            return false;
        }
    }
    uint32_t position = f->phis[target];
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f,target,cell)) {
            XrLirValue state = f->states[(size_t) from * f->cell_count + cell];
            if (!state.id && emit == LOWER_EDGE_WHOLE && !lower_owner_empty(f, f->blocks[from], cell, &state)) return false;
            arguments[position++] = state;
        }
    if (status) arguments[position++] = f->unwind.status[f->unwind.sources[from] - 1];
    XR_DCHECK(position == count, "edge argument order matches target parameters");
    if (f->next[target] <= f->next[from])
        for (uint32_t a = 0; a < count; ++a) {
            if (!arguments[a].id) continue;
            XrLirType type = c->module->functions[f->function.id - 1].values[arguments[a].id - 1].type;
            if (type == XR_LIR_STRING_CELL || type == XR_LIR_ARRAY_CELL)
                return lower_unsupported(c, "loop-carried managed String transfer");
        }
    return true;
}
static bool lower_edge(LowerFunction *f, uint32_t from, uint32_t target, XrLirEdge *edge) {
    return lower_edge_arguments(f, from, target, edge, LOWER_EDGE_WHOLE);
}
/* Whether the owner of operand A leaves through this call. */
static bool lower_operand_consumed(const LowerFunction *f, const XrLirInstruction *call, uint32_t a) {
    return xr_lir_internal_callee_consumes(f->owner->module, call->op, call->callee.id,
        lower_value_type(f, call->operands[0]), a);
}
#include "xlir_lower_view_cells.inc.c"
#include "xlir_lower_cell_landings.inc.c"
#include "xlir_lower_array_edges.inc.c"
static bool lower_managed_copy(LowerFunction *f, uint32_t block, XrLirValue input, XrLirValue *output) {
    XrLirType type = f->owner->module->functions[f->function.id - 1].values[input.id - 1].type;
    XrLirInstruction copy = {.op=lower_retain_operation(type), .type=type,
        .operands=&input, .operand_count=1, .source=lower_source(f->owner)};
    return lower_build(f->owner, xr_lir_emit_value(f->owner->module, f->blocks[block], &copy, output));
}
static bool lower_managed_kept(const LowerFunction *f, const XrLirInstruction *term, uint32_t id) {
    /* A returned value, a propagated error and a reported failure leave
     * through their exit instead of being released here. */
    if (term->op == XR_LIR_RET || term->op == XR_LIR_RETURN_ERROR || term->op == XR_LIR_PANIC_ERROR ||
        term->op == XR_LIR_UNCAUGHT_ERROR) return term->operand_count && term->operands[0].id == id;
    for (uint32_t e = 0; e < term->edge_count; ++e)
        for (uint32_t a = 0; a < term->edges[e].argument_count; ++a)
            if (term->edges[e].arguments[a].id == id) return true;
    for (uint32_t a = 0; a < term->operand_count; ++a)
        if (term->operands[a].id == id && lower_operand_consumed(f, term, a)) return true;
    return false;
}
/* A consuming twin takes a formal that Checked XIR only borrows, so no release
 * names it. Its owner ends in the last block that uses it. Every other owner
 * that TERM leaves behind is an owner that lowering lost. */
static bool lower_managed_release(LowerFunction *f, uint32_t block, XrLirValue value, const XrLirInstruction *term) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    if (!lower_managed_type(c, function->values[value.id - 1].type) || lower_unowned_value(f, value) ||
        lower_managed_kept(f, term, value.id) ||
        !xr_lir_internal_owner_open(c->module, function, &function->blocks[f->blocks[block].id - 1], value.id)) return true;
    for (uint32_t p = 0; f->consuming && p < f->source->parameter_count; ++p)
        if (lower_formal_adopted(c, c->function, true, p) && lower_owner_slot(f, p)->id == value.id)
            return lower_owner_drop(f, block, &value);
    lower_error(c, XR_LIR_VERIFY_ERROR, "an owner is still open where its block ends");
    return false;
}
static bool lower_managed_release_block(LowerFunction *f, uint32_t block, const XrLirInstruction *term) {
    XrLirFunctionData *function = &f->owner->module->functions[f->function.id - 1];
    uint32_t block_id = f->blocks[block].id - 1;
    uint32_t parameters = function->blocks[block_id].parameter_count;
    uint32_t count = function->blocks[block_id].instruction_count;
    for (uint32_t p = 0; p < parameters; ++p) {
        XrLirValue value = {f->owner->module, f->function.id, function->blocks[block_id].parameters[p]};
        if (!lower_managed_release(f, block, value, term)) return false;
    }
    for (uint32_t i = 0; i < count; ++i) {
        XrLirValue value = {f->owner->module, f->function.id, function->blocks[block_id].instructions[i].view.result};
        if (value.id && !lower_managed_release(f, block, value, term)) return false;
    }
    return true;
}

static bool lower_invoke_forward(LowerFunction *f, uint32_t from, uint32_t target, XrLirValue produced,
    XrLirEdge *edge) {
    Lower *c=f->owner;
    if (!lower_edge(f,from,target,edge)) return false;
    if (!lower_invoke_parameter(f,target)) return true;
    if (!produced.id || edge->argument_count == UINT32_MAX) return lower_unsupported(c,"invoke result bridge");
    XrLirValue *arguments=lower_alloc(c,(size_t)edge->argument_count + 1,sizeof(*arguments));
    if (!arguments) return false;
    arguments[0]=produced;
    if (edge->argument_count) memcpy(arguments+1,edge->arguments,edge->argument_count*sizeof(*arguments));
    xr_free((void *)edge->arguments);
    edge->arguments=arguments;
    ++edge->argument_count;
    return true;
}

static bool lower_invoke_terminator(LowerFunction *f,uint32_t b,const XrXirInstruction *term) {
    Lower *c=f->owner;
    const LowerClassCall *method = lower_invoke_method(c, f->source, term);
    bool indirect = term->op == XR_XIR_INVOKE_INDIRECT && !method;
    uint32_t callee = method ? method->callee - 1 : (uint32_t)term->immediate;
    uint32_t hidden = indirect ? 0 : lower_hidden_state(c, callee);
    bool decode = !indirect && xir_strict_utf8_callable(c->source, callee);
    XrLirFunction selected = indirect || decode ? (XrLirFunction){0} : c->functions[callee];
    if (method && !lower_class_dispatch(f, &c->class_calls[c->function].calls[c->instruction], term, &selected, &hidden))
        return false;
    if (hidden && !f->state.id)
        return lower_error(c, XR_LIR_VERIFY_ERROR, "stateful invoke lacks its execution capability");
    uint32_t extra = hidden + indirect + (method != NULL);
    if (term->args[1] > UINT32_MAX - extra) return lower_unsupported(c,"invoke parameter count");
    uint32_t count = term->args[1] + extra;
    XrLirValue *arguments=lower_alloc(c,count,sizeof(*arguments));
    if (count && !arguments) return false;
    bool lends = lower_lends(f, term), leaves = lower_leaves_loans(f, b, term);
    bool good = (!lends || (lower_parts_open(f, b, term) && lower_loans_open(f, b, term))) &&
        (!indirect || lower_value(f, callee, &arguments[0]));
    if (good && lends) memcpy(&f->states[(size_t)b * f->cell_count], f->current, (size_t)f->cell_count * sizeof(*f->current));
    uint32_t parameters = term->args[1] + (method != NULL);
    for (uint32_t a = 0; a < parameters && good; ++a) {
        uint32_t argument = lower_invoke_argument(f->source, term, method, a);
        XrLirValue *output = &arguments[a + indirect];
        const XrXirType parameter = indirect ? xr_xir_operand_type(f->source, argument) :
            c->source->functions[callee].parameters[a];
        if (!indirect && lower_type(c, parameter) == XR_LIR_ARRAY_CELL) {
            good = lower_value(f, argument, output) && lower_array_borrow(f, b, output);
        } else if (lower_invoke_borrows_formal(c, f->source, argument, parameter)) {
            good = lower_build(c, xr_lir_function_parameter(c->module, f->function, argument, output));
        } else if (!indirect && lower_type(c, parameter) == XR_LIR_STRING_CELL) {
            good = lower_value(f, argument, output) && lower_string_borrow(f, b, output);
        } else if (!indirect && lower_type(c, parameter) == XR_LIR_MAP_STRING_I64_CELL) {
            good = lower_value(f, argument, output) && lower_map_borrow(f, b, output);
        } else if (!indirect && xr_lir_value_ref_payload(c->module, lower_type(c, parameter))) {
            good = lower_value(f, argument, output) &&
                lower_value_ref_borrow(f, b, lower_type(c, parameter), output, arguments, a);
        } else if (lower_invoke_owner_parameter(c, parameter)) {
            good = lower_value(f, argument, output);
        } else {
            good = lower_slice_source(f,argument,output);
        }
    }
    if (good && (indirect || lower_adopts(c, callee)))
        good = lower_consuming_call(f, b, term, method, arguments, parameters + indirect, &selected);
    if (hidden) arguments[count-1]=f->state;
    XrLirType result=lower_type(c,term->type);
    XrLirInstruction call={.op=indirect ? XR_LIR_CALL_INDIRECT : XR_LIR_CALL,
        .type=result,.callee=selected,
        .operands=arguments,.operand_count=count,.source=lower_source_at(c,true)};
    XrLirInstruction forward={.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.source=call.source};
    XrLirValue produced={0};
    XrLirBlock normal=f->blocks[b];
    bool typed = indirect ? !lower_empty_invoke(c, f->source, term) :
        !lower_empty_error(c->source->functions[callee].error_type);
    XrLirOp invoke_op = decode ? XR_LIR_STRING_DECODE : indirect ? XR_LIR_INVOKE_INDIRECT : XR_LIR_INVOKE;
    bool owned_result=lower_managed_type(c,result);
    if (good && typed && lower_invoke_owner_edges(f,b,term)) {
        /* The synchronous call borrows its operands. A receiver for each
         * possible return then transfers still-live owners or retires them. */
        call.op=invoke_op;
        call.edge_count=2;
        for (uint32_t e=0; e<2 && good; ++e)
            good=lower_edge_arguments(f,b,term->targets[e],&call.edges[e],leaves ? LOWER_EDGE_SPLIT : LOWER_EDGE_WHOLE);
        if (good) good=lower_selected_edges(f,b,&call) &&
            lower_managed_release_block(f,b,&call) &&
            (decode || lower_fail_invoke_dispatch(f,b,&call)) &&
            lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],&call)) &&
            (!lends || lower_loans_close(f,b,term,true));
        for (uint32_t e=0; e<2; ++e) xr_free((void *)call.edges[e].arguments);
        xr_free(arguments);
        return good;
    }
    if (good && typed) {
        good=lower_build(c,xr_lir_add_block(c->module,f->function,result==XR_LIR_UNIT ? NULL : &result,
                result==XR_LIR_UNIT ? 0u : 1u,&normal)) &&
            (result==XR_LIR_UNIT || lower_build(c,xr_lir_block_parameter(c->module,normal,0,&produced)));
        if (good && result==XR_LIR_ARRAY) {
            XrLirArrayShape shape = {lower_array_element(c, term->type)};
            good=lower_build(c,xr_lir_set_array_shape(c->module,produced,&shape));
        }
    } else if (good) {
        good=lower_build(c,result==XR_LIR_UNIT ? xr_lir_emit_effect(c->module,normal,&call) :
            xr_lir_emit_value(c->module,normal,&call,&produced));
        /* A resolved empty error set turns an INVOKE (including a
         * default argument) into an ordinary call. Its owned result
         * travels to the success continuation only. */
        if (good && lower_fail_call(f, b, &call))
            good = lower_fail_edge_forward(f, b, owned_result ? produced.id : 0, &produced, 1);
        if (good && leaves) {
            good = (!lends || (lower_loans_close(f, b, term, false) && lower_parts_close(f, b, term))) &&
                lower_view_loans_land(f, b, term->targets[0]);
            memcpy(&f->states[(size_t)b * f->cell_count], f->current, (size_t)f->cell_count * sizeof(*f->current));
        }
        normal = f->blocks[b];
    }
    if (good) good=lower_invoke_forward(f,b,term->targets[0],produced,&forward.edges[0]);
    const XrXirBlock *landed=&f->source->blocks[term->targets[0]];
    const XrXirInstruction *receiver=&f->source->instructions[landed->first];
    if (good && owned_result && receiver->op==XR_XIR_INVOKE_DISCARD &&
        !lower_invoke_parameter(f,term->targets[0])) {
        XrLirInstruction drop={.op=lower_drop_operation(result),.type=XR_LIR_UNIT,
            .operands=&produced,.operand_count=1,.source=call.source};
        good=lower_build(c,xr_lir_emit_effect(c->module,normal,&drop));
    }
    if (good && typed) {
        for (uint32_t a=0;a<forward.edges[0].argument_count && good;++a) {
            XrLirValue value=forward.edges[0].arguments[a];
            bool result_owner = a == 0 && owned_result && lower_invoke_parameter(f,term->targets[0]) &&
                value.id == produced.id;
            if (!result_owner && lower_managed_type(c,lower_value_type(f,value)))
                good=lower_unsupported(c,"managed state across invoke successor");
        }
        if (good) good=lower_build(c,xr_lir_set_terminator(c->module,normal,&forward));
        if (good) {
            call.op=invoke_op;
            call.edge_count=2;
            call.edges[0].target=normal;
            call.edges[1].target=f->blocks[term->targets[1]];
        }
    } else if (good) {
        good=lower_selected_edges(f,b,&forward);
    }
    XrLirInstruction *exit=typed ? &call : &forward;
    if (good) good=lower_managed_release_block(f,b,exit) &&
        (!typed || decode || lower_fail_invoke_dispatch(f,b,&call)) &&
        lower_build(c,xr_lir_set_terminator(c->module,f->blocks[b],exit));
    xr_free((void *)forward.edges[0].arguments);
    xr_free(arguments);
    return good;
}

/* A join whose error is more than the ordinal of a variant names what describes
 * the error, and that of an isolated group describes the error of a member. */
static bool lower_scope_error_literal(LowerFunction *f, uint32_t group, XrXirType error, uint64_t *bits) {
    Lower *c = f->owner;
    const XrLirFunctionData *body = &c->module->functions[f->function.id - 1];
    XrLirLiteral metadata = {0};
    XrLirType type = error == XR_XIR_NEVER ? XR_LIR_TYPE_INVALID :
        xr_lir_scope_thrown(c->module, body, group, lower_type(c, error));
    if (!type || (xr_lir_fieldless_error(c->module, type, NULL) && !xr_lir_scope_isolated(body, group))) return true;
    if (!lower_build(c, xr_lir_error_literal(c->module, type, &metadata))) return false;
    *bits |= (uint64_t)metadata.id << 32;
    return true;
}

/* An await names what describes the error of its task, unless the ordinal of a variant is all of it. */
static bool lower_received_error(Lower *c, XrLirType task, uint64_t *bits) {
    const XrLirType error = xr_lir_task_error(c->module, task);
    uint64_t literal = 0;
    if (!error || xr_lir_fieldless_error(c->module, error, NULL)) return true;
    if (!lower_error_report(c, error, &literal)) return false;
    *bits |= literal << 32;
    return true;
}

static bool lower_terminator(LowerFunction *f, uint32_t b) {
    Lower *c = f->owner;
    const XrXirBlock *block = &f->source->blocks[b];
    c->block = b;
    if (f->cell_count)
        memcpy(f->current, &f->states[(size_t)b * f->cell_count],
            (size_t)f->cell_count * sizeof(*f->current));
    lower_view_loans_enter(f, b, true);
    c->instruction = block->first + block->count - 1;
    const XrXirInstruction *term = lower_term(c, f->source, b);
    if (!term)
        return false;
    if (f->deadline_checks && f->deadline_checks[b] && !lower_deadline_check(f, b)) return false;
    if (term->op == XR_XIR_TASK_AWAIT || term->op == XR_XIR_TASK_AWAIT_RESULT || term->op == XR_XIR_SCOPE_JOIN) {
        bool joining = term->op == XR_XIR_SCOPE_JOIN;
        /* A body that ends waits for its members where a cancellation can
         * still arrive. Once they are done the join only takes the group. */
        if (joining && !term->immediate && !lower_scope_wait(f, b, term->args[0])) return false;
        XrLirValue task = {0};
        XrXirType handle = xr_xir_operand_type(f->source, term->args[0]);
        XrLirInstruction await = {.op = lower_terminator_op(term->op),
            .type = joining || term->op == XR_XIR_TASK_AWAIT_RESULT ? XR_LIR_UNIT :
                xr_lir_task_payload(c->module, lower_type(c, handle)), .source = lower_source(c),
            .operands = &task, .operand_count = 1, .edge_count = lower_edge_count(c, f->source, term)};
        /* A cancellation that unwinds through a group joins it as well, and
         * no cancellation lands from a join. */
        bool cancelled = joining && term->immediate == 2;
        if (joining && term->immediate) await.bits = cancelled ? XR_LIR_AWAIT_CANCELLED : XR_LIR_AWAIT_ABANDON;
        XrLirEdge failure = {0};
        bool landed = false;
        bool good = lower_value(f, term->args[0], &task) &&
            (joining ? lower_scope_error_literal(f, task.id, lower_task_error(c, handle), &await.bits) :
                term->op != XR_XIR_TASK_AWAIT || lower_received_error(c, lower_type(c, handle), &await.bits));
        for (uint32_t e = 0; e < await.edge_count && good; ++e)
            good = lower_edge(f, b, term->targets[e], &await.edges[e]);
        /* The failure edge carries the owners left live once the block has
         * released those its ordinary edges do not pass. */
        good = good && lower_selected_edges(f, b, &await) &&
            lower_managed_release_block(f, b, &await) &&
            (!cancelled || lower_unwind_effect(f, b, XR_LIR_UNWIND_BEGIN, NULL, 0)) &&
            (joining || lower_fail_await(f, b, &await, &failure, &landed));
        /* The failure edge follows the ordinary ones, which it never selects. */
        uint32_t ordinary = await.edge_count;
        if (landed) {
            await.bits |= XR_LIR_AWAIT_LANDED;
            await.edges[await.edge_count++] = failure;
        }
        good = good && lower_build(c, xr_lir_set_terminator(c->module, f->blocks[b], &await));
        for (uint32_t e = 0; e < ordinary; ++e) xr_free((void *)await.edges[e].arguments);
        if (landed) xr_free((void *)failure.arguments);
        return good;
    }
    if (term->op == XR_XIR_INVOKE || term->op == XR_XIR_INVOKE_INDIRECT)
        return lower_invoke_terminator(f,b,term);
    XrLirOp op = lower_checked_terminator_op(c, term->op);
    if (op == XR_LIR_OP_INVALID) return false;
    XrLirValue value = {0};
    XrLirInstruction instruction = {.op = op, .type = XR_LIR_UNIT, .source = lower_source(c)};
    bool good = true;
    if (op == XR_LIR_RET) {
        if (f->source->result != XR_XIR_UNIT && !lower_generator_body(c, c->function)) {
            /* The caller receives the owner that a return takes. */
            good = lower_taken_owner(f, b, term->args[0], &value);
            instruction.operands = &value;
            instruction.operand_count = 1;
        }
    } else if (term->op == XR_XIR_MATCH_FAIL) {
        /* It takes nothing and does not come back. */
    } else if (op == XR_LIR_RETURN_ERROR || op == XR_LIR_PANIC_ERROR) {
        XrXirType remainder=op == XR_LIR_RETURN_ERROR ?
            lower_catch_remainder(c,f->source,b,term->args[0]) : XR_XIR_UNIT;
        if (remainder) {
            uint32_t variant=0;
            good=lower_error_union_member(c,lower_error_operand(c,f->source,term->args[0]),remainder,&variant) &&
                lower_catch_member(f,b,term->args[0],remainder,variant,&value) &&
                (!lower_managed_type(c,lower_value_type(f,*lower_owner_slot(f,term->args[0]))) ||
                    lower_release_owner(f,b,term->args[0],false));
        } else good = lower_value(f,term->args[0],&value);
        XrLirType bound = op == XR_LIR_RETURN_ERROR ? lower_function_error_type(c, c->function) : XR_LIR_TYPE_INVALID;
        bool owned = good && !lower_unowned_value(f, value);
        /* The caller receives an owner, and a parameter keeps its own. An
         * erased Error copies what it is made of. */
        if (good && !owned && (bound != XR_LIR_ERASED_ERROR || lower_value_type(f, value) == bound) &&
            lower_managed_type(c, lower_value_type(f, value)))
            good = owned = lower_managed_copy(f, b, value, &value);
        if (good && bound) good = lower_error_carried(c, f->blocks[b], bound, owned, &value);
        instruction.operands = &value;
        instruction.operand_count = 1;
        if (good && op == XR_LIR_PANIC_ERROR) good = lower_error_report(c, lower_value_type(f, value), &instruction.bits);
    } else if (op == XR_LIR_FAIL_RETURN) {
        value = f->unwind.status[f->unwind.sources[b] - 1];
        instruction.operands = &value;
        instruction.operand_count = 1;
    } else if (lower_iterator_pull(term->op)) {
        good = lower_iterator_terminator(f, b, term, &instruction, &value);
    } else {
        if (op == XR_LIR_CONDBR) {
            good = lower_value(f, term->args[0], &value);
            instruction.operands = &value;
            instruction.operand_count = 1;
        }
        instruction.edge_count = lower_edge_count(c,f->source,term);
        for (uint32_t e = 0; e < instruction.edge_count && good; ++e)
            good = lower_edge_arguments(f, b, term->targets[e], &instruction.edges[e],
                op == XR_LIR_CONDBR ? LOWER_EDGE_SPLIT : LOWER_EDGE_WHOLE);
    }
    if (good) good = lower_selected_edges(f, b, &instruction);
    f->pull = (LowerPull){{0}, {0}};
    if (good) good = lower_managed_release_block(f, b, &instruction);
    if (good)
        good = lower_build(c, xr_lir_set_terminator(c->module, f->blocks[b], &instruction));
    for (uint32_t e = 0; e < 2; ++e)
        xr_free((void *) instruction.edges[e].arguments);
    return good;
}
