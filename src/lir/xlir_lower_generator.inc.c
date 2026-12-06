/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_generator.inc.c - Generator bodies and the Iterator handles that drive them
 *
 * A generator factory returns GENERATOR_NEW of its body. The body is an
 * ordinary unit function whose GENERATOR_YIELD parks it; the resumed yield
 * reports whether the driver closes it, and the close path leaves the body
 * like a return. Pulls are XIR invoke terminators whose error edge is dead
 * for Iterator<T, Never>; the pull runs before the branch and its result
 * enters the normal successor as that block's invoke parameter.
 *
 * These generators never wait or register cleanup. Their parked frames
 * own any live String and Array values. Closing runs no language code:
 * retiring the frame releases those values, so a for-in loop's
 * Iterator cleanup has no observable effect when a panic skips it, and the
 * loop body needs no panic landing on its account. A producer that never
 * waits also never leaves a suspended call on the consumer's stack.
 */

static XrLirType lower_iterator_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (!node || node->kind != XR_XIR_TYPE_ITERATOR || node->result != XR_XIR_NEVER) return XR_LIR_TYPE_INVALID;
    switch (node->element) {
    case XR_XIR_I64: return XR_LIR_ITERATOR_I64;
    case XR_XIR_RUNE: return XR_LIR_ITERATOR_RUNE;
    default: return XR_LIR_TYPE_INVALID;
    }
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

/* The for-in cleanup helper: close its single Iterator parameter and return. */
static bool lower_iterator_cleanup_helper(const Lower *c, uint32_t function) {
    if (function >= c->source->function_count || !c->source->declarations->functions[function].cleanup_owner)
        return false;
    const XrXirFunction *body = &c->source->functions[function];
    if (body->parameter_count != 1 || body->result != XR_XIR_UNIT ||
        !lower_iterator_type(c, body->parameters[0]) || !body->instruction_count)
        return false;
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        switch (op->op) {
        case XR_XIR_ITERATOR_CLOSE:
            if (op->args[0] != 0) return false;
            break;
        case XR_XIR_INVOKE_ERROR: case XR_XIR_THROW: case XR_XIR_RETURN: break;
        default: return false;
        }
    }
    return true;
}

/* Every registration between this frontier and the function's root only
 * closes an Iterator whose producer has no cleanup of its own. */
static bool lower_iterator_frontier(const Lower *c, const XrXirFunction *f, uint32_t frontier) {
    if (!frontier) return false;
    while (frontier) {
        uint32_t parent = 0, handler = 0;
        if (xr_xir_cleanup_frontier(f, frontier, &parent, &handler) != XR_XIR_OK || handler) return false;
        const XrXirInstruction *registration = &f->instructions[frontier - 1];
        if (registration->op != XR_XIR_CLEANUP_REGISTER || registration->immediate < 0 ||
            !lower_iterator_cleanup_helper(c, (uint32_t)registration->immediate)) return false;
        frontier = parent;
    }
    return true;
}

/* The Iterator a for-in registration captures moves into that registration:
 * every block under it borrows the handle, and leaving the region closes and
 * then releases it. */
static bool lower_region_capture(const LowerFunction *f, uint32_t block, uint32_t value) {
    const XrXirFunction *source = f->source;
    for (uint32_t frontier = source->blocks[block].frontier; frontier;) {
        uint32_t parent = 0, handler = 0;
        if (xr_xir_cleanup_frontier(source, frontier, &parent, &handler) != XR_XIR_OK) return false;
        const XrXirInstruction *registration = &source->instructions[frontier - 1];
        if (registration->op == XR_XIR_CLEANUP_REGISTER && registration->immediate >= 0 &&
            registration->args[1] == 1 && source->operands[registration->args[0]] == value &&
            lower_iterator_cleanup_helper(f->owner, (uint32_t)registration->immediate)) return true;
        frontier = parent;
    }
    return false;
}

/* The block that registers a for-in cleanup hands its Iterator to it. */
static bool lower_registered_capture(const LowerFunction *f, uint32_t block, XrLirValue value) {
    const XrXirBlock *source = &f->source->blocks[block];
    if (!source->count) return false;
    const XrXirInstruction *term = &f->source->instructions[source->first + source->count - 1];
    if (term->op != XR_XIR_CLEANUP_REGISTER || term->immediate < 0 || term->args[1] != 1 ||
        !lower_iterator_cleanup_helper(f->owner, (uint32_t)term->immediate)) return false;
    return f->values[f->source->operands[term->args[0]]].id == value.id;
}

/* The body reaches no wait of its own: no waiting operation, no call of a
 * function that may suspend, and no call through an unknown target. */
static const char *lower_generator_waits(Lower *c, const XrXirFunction *body) {
    for (uint32_t i = 0; i < body->instruction_count; ++i) {
        const XrXirInstruction *op = &body->instructions[i];
        switch (op->op) {
        case XR_XIR_TASK_TIMEOUT: case XR_XIR_SCOPE_BEGIN: case XR_XIR_SCOPE_JOIN: case XR_XIR_SUSPEND:
        case XR_XIR_TIMER_AFTER_MS: case XR_XIR_TASK_AWAIT: case XR_XIR_TASK_AWAIT_RESULT:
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
            XrXirEffect suspend = XR_XIR_EFFECT_UNKNOWN;
            if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
                xr_xir_compile_specialization_suspend(c->request->closed, (uint32_t)op->immediate, &suspend) != XR_XIR_OK ||
                suspend != XR_XIR_EFFECT_NONE)
                return "generator body that calls a function that may suspend";
            break;
        }
        default: break;
        }
    }
    return NULL;
}

static bool lower_generator_admit(Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    switch (op->op) {
    case XR_XIR_GENERATOR_NEW: {
        if (op->immediate < 0 || (uint64_t)op->immediate >= c->source->function_count ||
            op->args[0] > f->operand_count || op->args[1] > f->operand_count - op->args[0])
            return lower_unsupported(c, "invalid generator construction");
        uint32_t producer = (uint32_t)op->immediate;
        const XrXirFunction *body = &c->source->functions[producer];
        XrLirType element = xr_lir_iterator_element(lower_iterator_type(c, op->type));
        if (!element || lower_generator_element(c, producer) != element ||
            body->parameter_count != op->args[1])
            return lower_unsupported(c, "generator element or error type");
        if (lower_hidden_state(c, producer)) return lower_unsupported(c, "generator body that reads module state");
        bool strings = false, booleans = false;
        for (uint32_t p = 0; p < body->parameter_count; ++p) {
            XrLirType type = lower_type(c, body->parameters[p]);
            if (type != XR_LIR_I64 && type != XR_LIR_I1 && type != XR_LIR_STRING)
                return lower_unsupported(c, "generator parameter with no scalar or String receiver");
            strings |= type == XR_LIR_STRING;
            booleans |= type == XR_LIR_I1;
        }
        if (strings && booleans) return lower_unsupported(c, "generator capturing both String and bool");
        if (body->parameter_count > XR_LIR_GENERATOR_ARGUMENTS)
            return lower_unsupported(c, "generator parameter count");
        for (uint32_t i = 0; i < body->instruction_count; ++i)
            if (body->instructions[i].op == XR_XIR_CLEANUP_REGISTER)
                return lower_unsupported(c, "generator body that registers cleanup");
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

/* Retire dead owners before parking. A live plain owner crosses the resume edge
 * through a block parameter, with its exact backing shape. The frame drops
 * it if the Iterator is abandoned instead of resumed. */
static bool lower_generator_park_owners(LowerFunction *f, uint32_t block, uint32_t at, XrLirBlock entry,
    XrLirSource site, LowerGuardOwners *owners) {
    Lower *c = f->owner;
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    if (f->frame_cell_count) return lower_unsupported(c, "generator holding a managed value across yield");
    owners->original_count = function->value_count;
    if (!owners->original_count) return true;
    owners->forward = lower_alloc(c, owners->original_count, sizeof(*owners->forward));
    if (!owners->forward) return false;
    xr_lir_internal_block_live_owners(c->module, function, &function->blocks[entry.id - 1], owners->forward);
    for (uint32_t v = 0; v < owners->original_count; ++v) {
        if (!owners->forward[v]) continue;
        const XrLirValueData *value = &function->values[v];
        XrLirType type = value->type;
        if (value->held) return lower_unsupported(c, "generator holding a mutable borrow across yield");
        if (!lower_generator_dead_owner(f, block, at, v + 1)) {
            if ((type != XR_LIR_STRING && type != XR_LIR_ARRAY) ||
                !xr_lir_identity_free_owner(type, value->array_element))
                return lower_unsupported(c, "generator holding an unsupported owner across yield");
            ++owners->count;
            continue;
        }
        XrLirValue dead = {c->module, f->function.id, v + 1};
        XrLirInstruction drop = {.op=lower_drop_operation(type), .type=XR_LIR_UNIT, .operands=&dead,
            .operand_count=1, .source=site};
        if (!lower_build(c, xr_lir_emit_effect(c->module, entry, &drop))) return false;
        owners->forward[v] = 0;
    }
    if (!owners->count) return true;
    owners->values = lower_alloc(c, owners->count, sizeof(*owners->values));
    owners->types = lower_alloc(c, owners->count, sizeof(*owners->types));
    if (!owners->values || !owners->types) return false;
    for (uint32_t v = 0, a = 0; v < owners->original_count; ++v) {
        if (!owners->forward[v]) continue;
        owners->values[a] = (XrLirValue){c->module, f->function.id, v + 1};
        owners->types[a++] = function->values[v].type;
    }
    return true;
}

/* The only executing successor is a resume. Close discards the parked frame. */
static bool lower_generator_yield(LowerFunction *f, uint32_t b, const XrXirInstruction *op) {
    Lower *c = f->owner;
    XrLirValue element = {0}, closing = {0};
    if (!lower_value(f, op->args[0], &element)) return false;
    if (!f->exits) {
        f->exits = lower_alloc(c, f->source->block_count, sizeof(*f->exits));
        if (!f->exits) return false;
    }
    XrLirBlock entry = f->blocks[b], resumed = {0};
    XrLirSource site = lower_source(c);
    XrLirInstruction park = {.op=XR_LIR_GENERATOR_YIELD, .type=XR_LIR_I1, .operands=&element,
        .operand_count=1, .source=site};
    LowerGuardOwners owners = {0};
    bool good = lower_generator_park_owners(f, b, (uint32_t)(op - f->source->instructions), entry, site, &owners) &&
        lower_build(c, xr_lir_emit_value(c->module, entry, &park, &closing)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, owners.types, owners.count, &resumed));
    for (uint32_t a = 0; a < owners.count && good; ++a) {
        XrLirValue continued;
        good = lower_build(c, xr_lir_block_parameter(c->module, resumed, a, &continued));
        if (good && owners.types[a] == XR_LIR_ARRAY) {
            const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
            XrLirArrayShape shape = {function->values[owners.values[a].id - 1].array_element};
            good = lower_build(c, xr_lir_set_array_shape(c->module, continued, &shape));
        }
        if (good) owners.forward[owners.values[a].id - 1] = continued.id;
    }
    if (good) {
        XrLirInstruction branch = {.op=XR_LIR_BR, .type=XR_LIR_UNIT,.edge_count=1,
            .edges={{.target=resumed,.arguments=owners.values,.argument_count=owners.count}}, .source=site};
        good = lower_build(c, xr_lir_set_terminator(c->module, entry, &branch));
    }
    if (good) {
        if (owners.count) {
            lower_guard_forward(&owners, f->values, f->source->parameter_count + f->source->instruction_count);
            lower_guard_forward(&owners, f->current, f->cell_count);
        }
        f->blocks[b] = resumed;
    }
    xr_free(owners.values);
    xr_free(owners.types);
    xr_free(owners.forward);
    return good;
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
    XrLirType iterator = lower_iterator_type(c, xr_xir_operand_type(f->source, term->args[0]));
    XrLirType element = xr_lir_iterator_element(iterator);
    switch (term->op) {
    case XR_XIR_ITERATOR_HAS_NEXT: pull.op = XR_LIR_ITERATOR_HAS_NEXT; pull.type = XR_LIR_I1; break;
    case XR_XIR_ITERATOR_NEXT: pull.op = XR_LIR_ITERATOR_NEXT; pull.type = element; break;
    case XR_XIR_ITERATOR_NTH: pull.op = XR_LIR_ITERATOR_NTH; pull.type = element; break;
    case XR_XIR_ITERATOR_CLOSE: pull.op = XR_LIR_ITERATOR_CLOSE; pull.type = XR_LIR_UNIT; break;
    default: return lower_unsupported(c, "unknown Iterator pull");
    }
    bool good = lower_build(c, pull.type == XR_LIR_UNIT ? xr_lir_emit_effect(c->module, f->blocks[b], &pull) :
        xr_lir_emit_value(c->module, f->blocks[b], &pull, &produced));
    branch->edge_count = 1;
    return good && lower_invoke_forward(f, b, term->targets[0], produced, &branch->edges[0]);
}
