/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_generator.inc.c - Generator bodies and the Iterator handles that drive them
 *
 * A generator factory returns GENERATOR_NEW of its body. The body is an
 * ordinary unit function whose GENERATOR_YIELD parks it as a task wait does:
 * its frame keeps every live owner and releases them all once if the body is
 * never resumed. Pulls are XIR invoke terminators whose error edge is dead
 * for Iterator<T, Never>; the pull runs before the branch and its result
 * enters the normal successor as that block's invoke parameter.
 *
 * These generators register no cleanup and never wait. Closing discards the
 * parked frame and its owned values without running language code. A producer
 * that never waits also never leaves a suspended call on the consumer's stack.
 */

static XrLirType lower_iterator_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (!node || node->kind != XR_XIR_TYPE_ITERATOR || node->result != XR_XIR_NEVER)
        return XR_LIR_TYPE_INVALID;
    return node->element == XR_XIR_I64 ? XR_LIR_ITERATOR_I64 :
        node->element == XR_XIR_RUNE ? XR_LIR_ITERATOR_RUNE : XR_LIR_TYPE_INVALID;
}

static bool lower_generator_body(const Lower *c, uint32_t function) {
    return function < c->source->function_count &&
        (c->source->declarations->functions[function].promises & XR_XIR_FUNCTION_GENERATOR) != 0;
}

static XrLirType lower_generator_element(const Lower *c, uint32_t function) {
    if (!lower_generator_body(c, function)) return XR_LIR_TYPE_INVALID;
    return xr_lir_iterator_element(lower_iterator_type(c, c->source->functions[function].result));
}

static bool lower_iterator_pull(XrXirOp op) {
    return op == XR_XIR_ITERATOR_HAS_NEXT || op == XR_XIR_ITERATOR_NEXT ||
        op == XR_XIR_ITERATOR_NTH || op == XR_XIR_ITERATOR_CLOSE;
}

/* The body reaches no wait of its own: no waiting operation, no call of a
 * function that may suspend, and no call through an unknown target. */
static const char *lower_generator_waits(Lower *c, const XrXirFunction *body) {
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        switch (op->op) {
        case XR_XIR_TASK_TIMEOUT: case XR_XIR_SCOPE_BEGIN: case XR_XIR_SCOPE_JOIN: case XR_XIR_SUSPEND:
        case XR_XIR_TIMER_AFTER_MS: case XR_XIR_TASK_YIELD: case XR_XIR_TASK_AWAIT: case XR_XIR_TASK_AWAIT_RESULT:
        case XR_XIR_CHANNEL_SEND: case XR_XIR_CHANNEL_RECV: case XR_XIR_CHANNEL_RECV_OR:
        case XR_XIR_CHANNEL_SEND_TIMEOUT: case XR_XIR_CHANNEL_RECV_TIMEOUT: case XR_XIR_CHANNEL_SELECT:
            return "generator body that waits";
        case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH:
            return "generator body that pulls another Iterator";
        case XR_XIR_GO: case XR_XIR_SCOPED_GO:
            return "generator body that starts a task";
        case XR_XIR_CALL_INDIRECT: case XR_XIR_INVOKE_INDIRECT: case XR_XIR_CALL_REQUIREMENT:
            return "generator body that calls a function value";
        case XR_XIR_CALL: case XR_XIR_INVOKE: case XR_XIR_CALL_DEFAULT: case XR_XIR_INVOKE_DEFAULT: {
            XrXirFunctionEffects control = {0};
            if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
                xr_xir_compile_specialization_control(c->request->closed, (uint32_t)op->immediate, &control) != XR_XIR_OK ||
                control.suspend != XR_XIR_EFFECT_NONE)
                return "generator body that calls a function that may suspend";
            break;
        }
        default: break;
        }
    }
    return NULL;
}

/* Whether a close at some yield has code to run. Closing discards the parked
 * frame, so such a body would lose that code. */
static bool lower_generator_cleanup(const XrXirFunction *body) {
    for (uint32_t b = 0; b < body->block_count; ++b) {
        const XrXirBlock *block = &body->blocks[b];
        for (uint32_t i = block->first; block->unwind && i < block->first + block->count; ++i)
            if (body->instructions[i].op == XR_XIR_GENERATOR_YIELD) return true;
    }
    return false;
}

static bool lower_generator_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_GENERATOR_NEW: {
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            !xr_xir_operand_table_range_valid(f, op)) {
            lower_error(c, XR_LIR_VERIFY_ERROR, "invalid Checked generator construction");
            return false;
        }
        uint32_t producer = (uint32_t)op->immediate;
        const XrXirFunction *body = &c->source->functions[producer];
        XrLirType element = xr_lir_iterator_element(lower_iterator_type(c, op->type));
        if (!element || lower_generator_element(c, producer) != element ||
            body->parameter_count != op->args[1])
            return lower_unsupported(c, "generator element or error type");
        if (lower_hidden_state(c, producer)) return lower_unsupported(c, "generator body that reads module state");
        for (uint32_t p = 0; p < body->parameter_count; ++p) {
            XrLirType type = lower_type(c, body->parameters[p]);
            if (type != XR_LIR_I64 && type != XR_LIR_I1 && type != XR_LIR_STRING)
                return lower_unsupported(c, "unsupported generator parameter type");
        }
        if (body->parameter_count > XR_LIR_GENERATOR_ARGUMENTS)
            return lower_unsupported(c, "generator parameter count");
        if (lower_generator_cleanup(body)) return lower_unsupported(c, "generator body that registers cleanup");
        const char *waits = lower_generator_waits(c, body);
        if (waits) return lower_unsupported(c, waits);
        return lower_mark(c, producer);
    }
    case XR_XIR_GENERATOR_YIELD: {
        XrLirType element = lower_generator_element(c, c->function);
        if (!element || lower_type(c, xr_xir_operand_type(f, op->args[0])) != element)
            return lower_unsupported(c, "generator element type");
        return true;
    }
    case XR_XIR_ITERATOR_HAS_NEXT: case XR_XIR_ITERATOR_NEXT: case XR_XIR_ITERATOR_NTH: case XR_XIR_ITERATOR_CLOSE:
        return lower_iterator_type(c, xr_xir_operand_type(f, op->args[0])) ||
            lower_unsupported(c, "Iterator element or error type");
    default:
        return lower_unsupported(c, xr_xir_op_name(op->op));
    }
}

static bool lower_generator_new(LowerFunction *f, uint32_t b, const XrXirInstruction *op, uint32_t result) {
    Lower *c = f->owner;
    uint32_t count = op->args[1];
    XrLirValue *arguments = lower_alloc(c, count, sizeof(*arguments));
    if (count && !arguments) return false;
    bool good = true;
    for (uint32_t a = 0; a < count && good; ++a)
        good = lower_value(f, f->source->operands[op->args[0] + a], &arguments[a]);
    XrLirInstruction create = {.op=XR_LIR_GENERATOR_NEW, .type=lower_iterator_type(c, op->type), .operands=arguments,
        .operand_count=count, .callee=c->functions[op->immediate], .source=lower_source(c)};
    if (good) good = lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &create, &f->values[result]));
    xr_free(arguments);
    return good;
}

/* Whether nothing reads the XIR value of a block owner after the yield at
 * instruction at: no later instruction of its block, no other block and no
 * Cell state. An owner without an XIR value of its own stays live. */
static bool lower_generator_dead_owner(LowerFunction *f, uint32_t block, uint32_t at, uint32_t id) {
    const XrXirFunction *x = f->source;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (f->current[cell].id == id) return false;
    bool named = false;
    uint32_t total = x->parameter_count + x->instruction_count;
    for (uint32_t v = 0; v < total; ++v) {
        if (f->values[v].id != id) continue;
        named = true;
        for (uint32_t i = 0; i < x->instruction_count; ++i) {
            if (i >= x->blocks[block].first && i <= at) continue;
            LowerXirReads reads = lower_xir_reads(f->owner, x, &x->instructions[i]);
            for (uint32_t r = reads.first; r < reads.count; r += reads.step)
                if (reads.args[r] == v) return false;
        }
    }
    return named;
}

/* Releases the owners that nothing reads after the yield. The parked frame
 * keeps every other one, as the frame of a waiting task does. */
static bool lower_generator_retire_owners(LowerFunction *f, uint32_t block, uint32_t at) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    uint32_t count = function->value_count;
    uint32_t *live = lower_alloc(c, (size_t)count + 1, sizeof(*live));
    if (!live) return false;
    xr_lir_internal_block_live_owners(c->module, function, &function->blocks[f->blocks[block].id - 1], live);
    bool good = true;
    for (uint32_t v = 0; v < count && good; ++v) {
        if (!live[v] || !lower_generator_dead_owner(f, block, at, v + 1)) continue;
        XrLirValue dead = {c->module, f->function.id, v + 1};
        XrLirInstruction drop = {.op=lower_drop_operation(function->values[v].type), .type=XR_LIR_UNIT,
            .operands=&dead, .operand_count=1, .source=lower_source(c)};
        good = lower_build(c, xr_lir_emit_effect(c->module, f->blocks[block], &drop));
    }
    xr_free(live);
    return good;
}

static bool lower_generator_yield(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    XrLirValue element = {0}, closing = {0};
    if (!lower_value(f, op->args[0], &element) ||
        !lower_generator_retire_owners(f, b, (uint32_t)(op - f->source->instructions))) return false;
    XrLirInstruction park = {.op=XR_LIR_GENERATOR_YIELD, .type=XR_LIR_I1, .operands=&element,
        .operand_count=1, .source=lower_source(c)};
    return lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &park, &closing)) && lower_fail_runtime(f, b);
}

/* The pull runs in the predecessor; its value is the successor's invoke parameter. */
static bool lower_iterator_terminator(LowerFunction *f, uint32_t b, const XrXirInstruction *term,
    XrLirInstruction *branch) {
    Lower *c = f->owner;
    XrLirValue args[2] = {{0}}, produced = {0};
    bool nth = term->op == XR_XIR_ITERATOR_NTH;
    if (!lower_value(f, term->args[0], &args[0]) || (nth && !lower_value(f, term->args[1], &args[1])))
        return false;
    XrLirInstruction pull = {.operands=args, .operand_count=nth ? 2 : 1, .source=lower_call_point(c)};
    XrLirType element = xr_lir_iterator_element(lower_iterator_type(c, xr_xir_operand_type(f->source, term->args[0])));
    switch (term->op) {
    case XR_XIR_ITERATOR_HAS_NEXT: pull.op = XR_LIR_ITERATOR_HAS_NEXT; pull.type = XR_LIR_I1; break;
    case XR_XIR_ITERATOR_NEXT: pull.op = XR_LIR_ITERATOR_NEXT; pull.type = element; break;
    case XR_XIR_ITERATOR_NTH: pull.op = XR_LIR_ITERATOR_NTH; pull.type = element; break;
    case XR_XIR_ITERATOR_CLOSE: pull.op = XR_LIR_ITERATOR_CLOSE; pull.type = XR_LIR_UNIT; break;
    default: return lower_unsupported(c, "unknown Iterator pull");
    }
    bool good = lower_build(c, pull.type == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, f->blocks[b], &pull) :
        xr_lir_emit_value(c->module, f->blocks[b], &pull, &produced)) && lower_fail_runtime_forward(f, b, &produced, 1);
    branch->edge_count = 1;
    return good && lower_invoke_forward(f, b, term->targets[0], produced, &branch->edges[0]);
}
