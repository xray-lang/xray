/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_generator.inc.c - Generator bodies and the Iterator handles that drive them
 *
 * A generator factory returns GENERATOR_NEW of its body. The body is an
 * ordinary unit function whose GENERATOR_YIELD hands an element over and parks
 * as a task wait does: its frame keeps every live owner, and a body that its
 * consumer abandons leaves the yield as a cancelled wait does, through the
 * cleanup that it registered. An element, an argument and an error that are
 * neither one word nor one reference travel in an Array, as those of a task do.
 *
 * Pulls are XIR terminators with an error edge. ADVANCE runs the body before
 * the branch. Where the generator cannot throw, the block of the pull takes the
 * element and passes it to the normal successor. Where it can, the block behind
 * each edge takes the element or the error out of the Iterator.
 */

static XrLirType lower_iterator_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return node && node->kind == XR_XIR_TYPE_ITERATOR ? lower_constructed_type(c, type) : XR_LIR_TYPE_INVALID;
}
static bool lower_iterator_throws(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return node && node->kind == XR_XIR_TYPE_ITERATOR && !lower_empty_error(node->result);
}

static bool lower_generator_body(const Lower *c, uint32_t function) {
    return function < c->source->function_count &&
        (c->source->declarations->functions[function].promises & XR_XIR_FUNCTION_GENERATOR) != 0;
}

static bool lower_iterator_pull(XrXirOp op) {
    return xr_xir_op_advances_iterator(op) || op == XR_XIR_ITERATOR_CLOSE;
}

static uint32_t lower_iterator_index(XrXirType type) {
    XR_CHECK((uint32_t)type >= XR_XIR_CONSTRUCTED_TYPE_BASE, "a pull names a planned Iterator type");
    return (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
}
static bool lower_iterator_waits(const Lower *c, XrXirType type) {
    return c->iterator_waits[lower_iterator_index(type)] != 0;
}
static bool lower_generator_cleans_up(const XrXirFunction *body) {
    for (uint32_t i = 0; i < body->instruction_count; ++i)
        if (body->instructions[i].op == XR_XIR_CLEANUP_ENTER || body->instructions[i].op == XR_XIR_CLEANUP_ENTER_ERROR) return true;
    return false;
}

/* Admission queues each specialized body once, even if many factories use
 * it. Visit producers first where possible. Yield parks the producer alone.
 * Only a real wait or a pull of a waiting producer can park the consumer. */
static bool lower_generator_inputs(Lower *c, size_t *edges, size_t *heads, LowerCallUse *uses) {
    size_t count = 0;
    for (uint32_t n = c->queued; n; --n) {
        uint32_t function = c->queue[n - 1];
        if (!lower_generator_body(c, function)) continue;
        const XrXirFunction *body = &c->source->functions[function];
        if (!uses && !c->generator_cleanups) c->generator_cleanups = lower_generator_cleans_up(body);
        uint32_t result = lower_iterator_index(body->result);
        if (c->iterator_waits[result]) continue;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            if (op->op == XR_XIR_GENERATOR_YIELD) continue;
            if (xr_xir_op_advances_iterator(op->op)) {
                XrXirType type = xr_xir_operand_type(body, op->args[0]);
                if (type == body->result || !lower_receiver_can_wait(c, body, op)) continue;
                uint32_t input = lower_iterator_index(type);
                if (!c->iterator_waits[input]) {
                    if (count == SIZE_MAX) {
                        lower_error(c, XR_LIR_OUT_OF_MEMORY, "iterator dependency count overflow");
                        return false;
                    }
                    if (uses) {
                        XR_DCHECK(count < *edges, "waiting producers only remove pending pulls");
                        uses[count] = (LowerCallUse){result, heads[input]};
                        heads[input] = count;
                    }
                    ++count;
                    continue;
                }
            } else if (!lower_unwinds(c, body, op)) continue;
            c->iterator_waits[result] = 1;
            break;
        }
    }
    *edges = count;
    return true;
}

static bool lower_generator_waits_plan(Lower *c) {
    size_t count = c->source->types ? c->source->types->count : 0;
    size_t t = 0;
    while (t < count && c->source->types->nodes[t].kind != XR_XIR_TYPE_ITERATOR) ++t;
    if (t == count) return true;
    c->iterator_waits = lower_alloc(c, count, 1);
    if (!c->iterator_waits) return false;
    size_t edges = 0;
    if (!lower_generator_inputs(c, &edges, NULL, NULL)) return false;
    if (!edges || !memchr(c->iterator_waits, 1, count)) return true;
    size_t *heads = lower_alloc(c, count, sizeof(*heads));
    LowerCallUse *uses = lower_alloc(c, edges, sizeof(*uses));
    bool good = heads && uses;
    if (good) {
        for (size_t i = 0; i < count; ++i) heads[i] = SIZE_MAX;
        good = lower_generator_inputs(c, &edges, heads, uses) &&
            (!edges || lower_require_callers(c, count, heads, uses, c->iterator_waits, 1));
    }
    xr_free(uses);
    xr_free(heads);
    return good;
}

/* Whether the cleanup of block B ends a task scope. The end of a scope waits
 * for its members, and the consumer that gives up a generator at a yield lets
 * go of it where it may not be able to wait. */
static bool lower_unwind_joins(Lower *c, const XrXirFunction *f, uint32_t b, bool *joins) {
    uint32_t depth = 0;
    *joins = false;
    if (!f->blocks[b].unwind) return true;
    uint8_t *seen = lower_alloc(c, f->block_count, 1);
    uint32_t *stack = lower_alloc(c, f->block_count, sizeof(*stack));
    bool good = seen && stack;
    if (good) {
        stack[depth++] = f->blocks[b].unwind - 1;
        seen[stack[0]] = 1;
    }
    while (good && depth && !*joins) {
        const XrXirInstruction *term = lower_term(c, f, stack[--depth]);
        good = term != NULL;
        *joins = good && term->op == XR_XIR_SCOPE_JOIN;
        for (uint32_t e = 0; good && e < lower_edge_count(c, f, term); ++e) {
            if (seen[term->targets[e]]) continue;
            seen[term->targets[e]] = 1;
            stack[depth++] = term->targets[e];
        }
    }
    xr_free(stack);
    xr_free(seen);
    return good;
}
static bool lower_yield_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    const uint32_t at = (uint32_t)(op - f->instructions);
    uint32_t b = 0;
    while (at - f->blocks[b].first >= f->blocks[b].count) ++b;
    bool joins;
    if (!lower_unwind_joins(c, f, b, &joins)) return false;
    return joins ? lower_unsupported(c, "yield inside a task scope") : lower_receive_type(c, f->result);
}

static bool lower_generator_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op == XR_XIR_GENERATOR_YIELD) return lower_yield_admit(c, f, op);
    if (op->op != XR_XIR_GENERATOR_NEW)
        return lower_receive_type(c, xr_xir_operand_type(f, op->args[0]));
    if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
        !xr_xir_operand_table_range_valid(f, op) ||
        c->source->functions[op->immediate].parameter_count != op->args[1]) {
        lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked generator construction");
        return false;
    }
    const uint32_t producer = (uint32_t)op->immediate;
    const XrXirFunction *body = &c->source->functions[producer];
    for (uint32_t p = 0; p < body->parameter_count; ++p) {
        const XrXirType type = body->parameters[p];
        if (!lower_receive_type(c, type)) return false;
        if (!lower_generator_boxes(c, lower_type(c, type))) continue;
        if (!lower_receive_array_row(c, type)) return false;
        if (!lower_array_row(c, type)) return lower_unsupported(c, "generator parameter type");
        c->arrays = true;
    }
    return lower_receive_type(c, op->type) && lower_mark(c, producer);
}

static bool lower_generator_new(LowerFunction *f, uint32_t b, const XrXirInstruction *op, uint32_t result) {
    Lower *c = f->owner;
    const uint32_t count = op->args[1];
    XrLirValue *arguments = lower_alloc(c, count, sizeof(*arguments));
    if (count && !arguments) return false;
    bool good = true;
    for (uint32_t a = 0; a < count && good; ++a)
        good = lower_value(f, f->source->operands[op->args[0] + a], &arguments[a]);
    XrLirFunction body = c->functions[op->immediate];
    good = good && lower_consuming_call(f, b, op, NULL, arguments, count, &body);
    if (good && lower_task_adapts(c, op)) {
        good = lower_task_arguments(f, b, op, arguments);
        body = c->task_workers[op->immediate];
    }
    const XrLirInstruction create = {.op=XR_LIR_GENERATOR_NEW, .type=lower_type(c, op->type), .operands=arguments,
        .operand_count=count, .callee=body, .source=lower_source(c)};
    good = good && lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &create, &f->values[result]));
    xr_free(arguments);
    return good;
}

static bool lower_generator_yield(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    const XrXirType element = xr_xir_iterator_element(c->source->types, f->source->result);
    const bool present = element != XR_XIR_UNIT;
    XrLirValue value = {0};
    if (present && !lower_taken_owner(f, b, op->args[0], &value)) return false;
    if (present && lower_element_boxes(c, lower_type(c, element)) &&
        !lower_task_wrap(c, f->blocks[b], lower_array_row(c, element), lower_source(c), true, &value)) return false;
    const XrLirInstruction park = {.op=XR_LIR_GENERATOR_YIELD, .type=XR_LIR_UNIT, .operands=present ? &value : NULL,
        .operand_count=present, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &park)) && lower_fail_runtime(f, b);
}
/* The helper that an Iterator starts ends with the ERROR of the generator. */
static bool lower_generator_fail(Lower *c, XrLirBlock block, XrLirType row, XrLirSource source, XrLirValue error) {
    const XrLirInstruction park = {.op=XR_LIR_GENERATOR_YIELD, .type=XR_LIR_UNIT, .bits=XR_LIR_ITERATOR_ERROR,
        .operands=&error, .operand_count=1, .source=source};
    const XrLirInstruction leave = {.op=XR_LIR_RET, .type=XR_LIR_UNIT, .source=source};
    XrLirValue none = {0};
    return (row == XR_LIR_ERASED_ERROR || lower_task_wrap(c, block, row, source, true, &error)) &&
        lower_build(c, xr_lir_emit_effect(c->module, block, &park)) &&
        lower_synthetic_status_projected(c, (XrLirFunction){block.module, block.function}, &block, XR_LIR_UNIT, &none,
            source, NULL, 0) &&
        lower_build(c, xr_lir_set_terminator(c->module, block, &leave));
}

/* Moves what the last pull left in ITERATOR, a value of the checked TYPE, out
 * of it. */
static bool lower_iterator_take(Lower *c, XrLirBlock block, XrXirType type, XrLirIteratorLane lane, XrLirSource source,
    XrLirValue iterator, XrLirValue *output) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    const bool error = lane == XR_LIR_ITERATOR_ERROR;
    const XrLirType value = lower_type(c, error ? node->result : node->element);
    const bool boxed = error ? value != XR_LIR_ERASED_ERROR : lower_element_boxes(c, value);
    const XrLirInstruction take = {.op=XR_LIR_ITERATOR_TAKE, .type=boxed ? XR_LIR_ARRAY : value, .bits=lane,
        .operands=&iterator, .operand_count=1, .source=source};
    return lower_build(c, take.type == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, block, &take) :
            xr_lir_emit_value(c->module, block, &take, output)) &&
        (!boxed || lower_task_unwrap(c, block, value, source, output));
}

/* The block behind an edge of the pull TERM makes the value that its target
 * receives in OUTPUT. A target without one still leaves the Iterator empty. */
static bool lower_pull_edge(LowerFunction *f, XrLirBlock block, const XrXirInstruction *term, uint32_t ordinal,
    XrLirValue iterator, XrLirValue *output) {
    Lower *c = f->owner;
    XrLirValue taken = f->pull.answer;
    if (ordinal || term->op != XR_XIR_ITERATOR_HAS_NEXT) {
        taken = (XrLirValue){0};
        if (!lower_iterator_take(c, block, xr_xir_operand_type(f->source, term->args[0]),
                ordinal ? XR_LIR_ITERATOR_ERROR : XR_LIR_ITERATOR_VALUE, lower_call_point(c), iterator, &taken)) return false;
    }
    if (output) {
        *output = taken;
        return true;
    }
    if (!taken.id || !lower_managed_type(c, lower_value_type(f, taken))) return true;
    const XrLirInstruction drop = {.op=lower_drop_operation(lower_value_type(f, taken)), .type=XR_LIR_UNIT,
        .operands=&taken, .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, block, &drop));
}

/* Ends the block with the pull TERM. ANSWERED holds the operand of the branch. */
static bool lower_iterator_terminator(LowerFunction *f, uint32_t b, const XrXirInstruction *term,
    XrLirInstruction *branch, XrLirValue *answered) {
    Lower *c = f->owner;
    XrLirValue args[2] = {{0}}, live[2] = {{0}}, produced = {0};
    const XrXirType type = xr_xir_operand_type(f->source, term->args[0]);
    const XrLirSource site = lower_call_point(c);
    const bool nth = term->op == XR_XIR_ITERATOR_NTH, close = term->op == XR_XIR_ITERATOR_CLOSE;
    if (!lower_value(f, term->args[0], &args[0]) || (nth && !lower_value(f, term->args[1], &args[1]))) return false;
    branch->edge_count = 1;
    if (close) {
        const XrLirInstruction leave = {.op=XR_LIR_ITERATOR_CLOSE, .type=XR_LIR_UNIT, .operands=args, .operand_count=1,
            .source=site};
        return lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &leave)) &&
            lower_invoke_forward(f, b, term->targets[0], produced, &branch->edges[0]);
    }
    const uint64_t pull = nth ? XR_LIR_PULL_NTH : term->op == XR_XIR_ITERATOR_NEXT ? XR_LIR_PULL_NEXT : XR_LIR_PULL_HAS_NEXT;
    const XrLirInstruction advance = {.op=XR_LIR_ITERATOR_ADVANCE, .type=XR_LIR_I1, .operands=args,
        .bits=pull | (lower_unwinds(c, f->source, term) ? XR_LIR_PULL_WAITS : 0), .operand_count=1u + nth, .source=site};
    live[0] = args[0];
    if (!lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &advance, &live[1])) ||
        !lower_fail_runtime_forward(f, b, live, 2)) return false;
    if (lower_edge_count(c, f->source, term) == 1) {
        if (pull == XR_LIR_PULL_HAS_NEXT) produced = live[1];
        else if (!lower_iterator_take(c, f->blocks[b], type, XR_LIR_ITERATOR_VALUE, site, live[0], &produced)) return false;
        return lower_invoke_forward(f, b, term->targets[0], produced, &branch->edges[0]);
    }
    const XrLirInstruction test = {.op=XR_LIR_ITERATOR_ANSWERED, .type=XR_LIR_I1, .operands=live, .operand_count=1,
        .source=site};
    branch->op = XR_LIR_CONDBR;
    branch->operands = answered;
    branch->operand_count = 1;
    branch->edge_count = 2;
    f->pull = (LowerPull){live[0], live[1]};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &test, answered)) &&
        lower_edge_arguments(f, b, term->targets[0], &branch->edges[0], LOWER_EDGE_SPLIT) &&
        lower_edge_arguments(f, b, term->targets[1], &branch->edges[1], LOWER_EDGE_SPLIT);
}
