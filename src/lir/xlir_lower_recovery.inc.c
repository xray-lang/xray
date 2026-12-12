/*
 * xray - Lightweight typed scripting with native concurrency
 * https://xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_recovery.inc.c - Panic handlers and recovery boundaries
 *
 * A try body with a panic handler is a recovery boundary. The recovery count
 * of the running code is the number of handlers around it; at zero a panic
 * ends the program where it happens. A function sets the count relative to
 * the count at its entry: on entering a block whose handlers differ from a
 * predecessor's, and back to the entry count before it returns.
 *
 * A failure inside a boundary is published first and then lands: the
 * landing releases the owners its edge delivered, runs the cleanup code
 * between the point and the handler's frontier with the failure set aside,
 * and enters the handler on a panic. Any other status, and a failure outside
 * every handler of the function, runs the remaining cleanup code and leaves
 * with the status.
 *
 * Every function a handler can be active in takes failure edges for all of
 * its failure points; the LIR verifier rejects one that does not.
 */

static bool lower_block_state_parameter(const LowerFunction *, uint32_t block, uint32_t cell);
static XrLirOp lower_fail_release(const LowerFunction *, XrLirType);
static bool lower_fail_shapes(LowerFunction *, XrLirBlock, const XrLirValue *, uint32_t, uint32_t);

/* The handler a panic in block B enters, or 0. A block that cannot panic
 * has none in effect. */
static uint32_t lower_recovery_handler(const Lower *c, const XrXirFunction *f, uint32_t b) {
    const XrXirBlock *block = &f->blocks[b];
    return c->recovery && block->panic && !lower_unreachable_panic_handler(c, f, block) ? block->panic : 0;
}

/* The number of handlers around block B. A handler block lies inside the
 * try bodies around its own try. */
static uint32_t lower_recovery_depth(const XrXirFunction *f, uint32_t b) {
    uint32_t depth = 0;
    for (uint32_t h = f->blocks[b].panic; h && h < f->block_count && depth < f->block_count; h = f->blocks[h].panic)
        ++depth;
    return depth;
}

static bool lower_recovery_live(const Lower *c, const XrXirFunction *f) {
    for (uint32_t b = 0; b < f->block_count; ++b)
        if (f->blocks[b].panic && !lower_unreachable_panic_handler(c, f, &f->blocks[b])) return true;
    return false;
}

/* The function an operation names, or UINT32_MAX. */
static uint32_t lower_recovery_callee(const Lower *c, const XrXirInstruction *op) {
    bool named = xr_xir_op_references_function(op->op);
    return named && op->immediate >= 0 && (uint64_t)op->immediate < c->source->function_count ?
        (uint32_t)op->immediate : UINT32_MAX;
}

/* A checked method call can select any member of its closed family. The
 * override bodies need the same recovery boundary as the declared method. */
static void lower_recovery_method(const Lower *c, uint32_t function, uint32_t instruction,
    uint8_t *seen, uint32_t *queue, uint32_t *queued) {
    const LowerClassCall *method = lower_class_call(c, function, instruction);
    if (!method) return;
    uint32_t base = method->callee - 1;
    if (!seen[base]) seen[base] = 1, queue[(*queued)++] = base;
    for (uint32_t j = 0; j < method->override_count; ++j) {
        uint32_t target = method->overrides[j];
        if (!seen[target]) seen[target] = 1, queue[(*queued)++] = target;
    }
}

/* Visits the functions ROOTS reach through the functions they name, marking
 * each in SEEN. */
static bool lower_recovery_reach(Lower *c, uint8_t *seen, uint32_t *queue, uint32_t queued) {
    for (uint32_t head = 0; head < queued; ++head) {
        const XrXirFunction *f = &c->source->functions[queue[head]];
        if (!lower_class_calls_plan(c, queue[head])) return false;
        for (uint32_t i = 0; i < f->instruction_count; ++i) {
            lower_recovery_method(c, queue[head], i, seen, queue, &queued);
            uint32_t callee = lower_recovery_callee(c, &f->instructions[i]);
            if (callee == UINT32_MAX || seen[callee]) continue;
            seen[callee] = 1;
            queue[queued++] = callee;
        }
    }
    return true;
}

/* Whether the instructions of block B of F run with a handler of F's own
 * active: B lies in a try body. */
static bool lower_recovery_inside(const Lower *c, const XrXirFunction *f, uint32_t b) {
    return f->blocks[b].panic && !lower_unreachable_panic_handler(c, f, &f->blocks[b]);
}

/* Marks in INSIDE what a handler can be active in, from the functions with
 * handlers in SEEN: what their try bodies name, everything else they name
 * but a direct call where none of their handlers is active, and everything
 * those reach. A function value called there can be any function the
 * program takes the value of. */
static bool lower_recovery_inside_set(Lower *c, const uint8_t *seen, const uint8_t *handlers, uint8_t *inside,
    uint32_t *queue) {
    uint32_t count = c->source->function_count, queued = 0;
    bool indirect = false;
    for (uint32_t f = 0; f < count; ++f) {
        /* An Iterator created outside a boundary can be pulled inside one.
         * Its body and everything the body calls return failures to the pull. */
        if (seen[f] && !inside[f] && xr_xir_function_is_generator(c->source, f))
            inside[f] = 1, queue[queued++] = f;
        if (!handlers[f]) continue;
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t b = 0; b < body->block_count; ++b) {
            bool active = lower_recovery_inside(c, body, b);
            for (uint32_t i = body->blocks[b].first; i < body->blocks[b].first + body->blocks[b].count &&
                    i < body->instruction_count; ++i) {
                const XrXirInstruction *op = &body->instructions[i];
                lower_recovery_method(c, f, i, inside, queue, &queued);
                indirect |= active && (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT);
                uint32_t callee = lower_recovery_callee(c, op);
                if (callee == UINT32_MAX || inside[callee] || (!active && op->op == XR_XIR_CALL)) continue;
                inside[callee] = 1;
                queue[queued++] = callee;
            }
        }
    }
    if (!lower_recovery_reach(c, inside, queue, queued)) return false;
    for (uint32_t f = 0; f < count && !indirect; ++f) {
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; inside[f] && i < body->instruction_count && !indirect; ++i)
            indirect = body->instructions[i].op == XR_XIR_CALL_INDIRECT ||
                body->instructions[i].op == XR_XIR_INVOKE_INDIRECT;
    }
    queued = 0;
    for (uint32_t f = 0; indirect && f < count; ++f) {
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t i = 0; seen[f] && i < body->instruction_count; ++i) {
            const XrXirInstruction *op = &body->instructions[i];
            uint32_t target = op->op == XR_XIR_FUNCTION_REF ? lower_recovery_callee(c, op) : UINT32_MAX;
            if (target != UINT32_MAX && !inside[target]) inside[target] = 1, queue[queued++] = target;
        }
    }
    return !queued || lower_recovery_reach(c, inside, queue, queued);
}

/* Decides, before admission, whether a program that owns its process has a
 * panic handler it can reach, and which functions a handler can be active
 * in. A function with handlers that nothing inside a boundary reaches is
 * rooted: it lands every failure, and where none of its own handlers is
 * active it calls code outside every boundary. */
static bool lower_recovery_plan(Lower *c, const uint32_t *roots, uint32_t root_count) {
    uint32_t count = c->source->function_count;
    if (!count) return true;
    /* A test runner, evaluator, export or embedded host continues after
     * a failed invocation. Every body it can enter inherits that boundary,
     * including callbacks and members reached during admission. */
    if (!c->fast) {
        c->recovery = true;
        c->recovered = lower_alloc(c, count, 1);
        c->rooted = lower_alloc(c, count, 1);
        c->cleanup_landed = lower_alloc(c, count, 1);
        if (!c->recovered || !c->rooted || !c->cleanup_landed) return false;
        memset(c->recovered, 1, count);
        return true;
    }
    uint8_t *seen = lower_alloc(c, count, 1);
    uint8_t *handlers = lower_alloc(c, count, 1);
    uint32_t *queue = lower_alloc(c, count, sizeof(*queue));
    c->recovered = lower_alloc(c, count, 1);
    c->rooted = lower_alloc(c, count, 1);
    c->cleanup_landed = lower_alloc(c, count, 1);
    bool good = seen && handlers && queue && c->recovered && c->rooted && c->cleanup_landed;
    uint32_t queued = 0;
    for (uint32_t r = 0; good && r < root_count; ++r)
        if (roots[r] < count && !seen[roots[r]]) seen[roots[r]] = 1, queue[queued++] = roots[r];
    if (good) good = lower_recovery_reach(c, seen, queue, queued);
    for (uint32_t f = 0; good && f < count; ++f)
        if (seen[f] && lower_recovery_live(c, &c->source->functions[f])) handlers[f] = 1, c->recovery = true;
    if (good && c->recovery) good = lower_recovery_inside_set(c, seen, handlers, c->recovered, queue);
    for (uint32_t f = 0; good && f < count; ++f) {
        c->rooted[f] = handlers[f] && !c->recovered[f];
        c->recovered[f] |= handlers[f];
    }
    xr_free(seen);
    xr_free(handlers);
    xr_free(queue);
    return good;
}

/* Whether a direct call from block B of the body being lowered runs outside
 * every recovery boundary. */
static bool lower_call_outside(const LowerFunction *f, uint32_t b) {
    const Lower *c = f->owner;
    uint32_t index = (uint32_t)(f->source - c->source->functions);
    if (lower_source_fast(c, index)) return true;
    return c->rooted && c->rooted[index] && !lower_recovery_inside(c, f->source, b);
}

static bool lower_declare_function(Lower *, uint32_t, const uint32_t *, uint32_t, XrLirFunction *);
static XrLirOp lower_plan_batch(const Lower *, uint32_t);
static bool lower_fail_suspends(const Lower *, uint32_t);

/* Whether function F can have a fast twin: an ordinary synchronous body
 * with no cleanup code, handlers or twins of its own. */
static bool lower_twin_eligible(const Lower *c, uint32_t f) {
    static const char *const parallel[] = {"_runRangeBatch", "_runMapBatch", "_runMapIntoBatch",
        "_runReduceBatch", "_planLaneCount"};
    const XrXirFunction *body = &c->source->functions[f];
    const XrXirFunctionIdentity *identity = &c->source->declarations->functions[f];
    if (!c->active[f] || c->rooted[f] || !body->block_count || identity->cleanup_owner ||
        lower_package_c_i64(c, f) || lower_core_assertion(c, f) || lower_function_error(c, f) ||
        lower_generator_body(c, f) || lower_fail_suspends(c, f) ||
        (c->consumed && c->consumed[f]) || (c->closure_types && c->closure_types[f]) ||
        (c->worker_modes && c->worker_modes[f]) || (c->math_lerp_source && f + 1 == c->math_lerp_source) ||
        lower_plan_batch(c, f) != XR_LIR_OP_INVALID || !c->functions[f].id) return false;
    for (uint32_t p = 0; p < sizeof(parallel) / sizeof(parallel[0]); ++p)
        if (xir_parallel_declaration(c->source, f, parallel[p], strlen(parallel[p]), false)) return false;
    uint64_t path = 0;
    bool counted = false;
    if (lower_class_guard_cleanup(c, body, &path, &counted)) return false;
    for (uint32_t i = 0; i < body->instruction_count; ++i)
        if (body->instructions[i].op == XR_XIR_CLEANUP_REGISTER || body->instructions[i].op == XR_XIR_PANIC_CATCH)
            return false;
    for (uint32_t b = 0; b < body->block_count; ++b)
        if (body->blocks[b].panic || body->blocks[b].frontier) return false;
    return c->module->functions[c->functions[f].id - 1].kind == XR_LIR_FUNCTION_DEFINITION;
}

/* Gives each function a handler can be active in, that code outside every
 * boundary calls directly, a fast twin: the same body without failure
 * edges. Code outside every boundary is the program's roots, the functions
 * no handler can be active in, the fast twins, and a rooted function where
 * none of its own handlers is active. */
static bool lower_recovery_twins(Lower *c, const uint32_t *roots, uint32_t root_count) {
    uint32_t count = c->source->function_count;
    if (!c->recovery || !count) return true;
    uint8_t *visited = lower_alloc(c, count, 1);
    uint32_t *queue = lower_alloc(c, count, sizeof(*queue));
    c->fast_twins = lower_alloc(c, count, sizeof(*c->fast_twins));
    bool good = visited && queue && c->fast_twins;
    uint32_t queued = 0;
    for (uint32_t r = 0; good && r < root_count; ++r) {
        uint32_t root = roots[r];
        if (root < count && !visited[root] && (!c->recovered[root] || c->rooted[root]))
            visited[root] = 1, queue[queued++] = root;
    }
    for (uint32_t head = 0; good && head < queued; ++head) {
        uint32_t f = queue[head];
        const XrXirFunction *body = &c->source->functions[f];
        for (uint32_t b = 0; good && b < body->block_count; ++b) {
            if (c->rooted[f] && lower_recovery_inside(c, body, b)) continue;
            for (uint32_t i = body->blocks[b].first; good && i < body->blocks[b].first + body->blocks[b].count &&
                    i < body->instruction_count; ++i) {
                const XrXirInstruction *op = &body->instructions[i];
                uint32_t callee = lower_recovery_callee(c, op);
                if (callee == UINT32_MAX || visited[callee] || (c->rooted[f] && op->op != XR_XIR_CALL)) continue;
                if (c->recovered[callee] && !c->rooted[callee]) {
                    if (op->op != XR_XIR_CALL || !lower_twin_eligible(c, callee)) continue;
                    c->declaring_twin = true;
                    good = lower_declare_function(c, callee, NULL, 0, &c->fast_twins[callee]);
                    c->declaring_twin = false;
                }
                visited[callee] = 1;
                queue[queued++] = callee;
            }
        }
    }
    xr_free(visited);
    xr_free(queue);
    return good;
}

/* Marks the lowered functions a handler can be active in, and refuses a
 * program in which one of them still fails without a failure edge. A
 * cleanup body keeps its own proof that it cannot panic unless it lands
 * its failures. */
static bool lower_recovery_mark(Lower *c) {
    if (!c->recovery) return true;
    for (uint32_t f = 0; f < c->source->function_count; ++f) {
        if (!c->recovered[f]) continue;
        /* Consuming and checked-append bodies use the same failure edges as
         * their source. Only the explicit outside-boundary twin stays fast. */
        XrLirFunction bodies[] = {c->functions[f], c->consuming ? c->consuming[f] : (XrLirFunction){0},
            c->checked_append_targets ? c->checked_append_targets[f] : (XrLirFunction){0}};
        for (size_t k = 0; k < sizeof(bodies) / sizeof(bodies[0]); ++k) {
            if (!bodies[k].id) continue;
            XrLirFunctionData *data = &c->module->functions[bodies[k].id - 1];
            data->fast = false;
            if (!c->active[f] || data->kind != XR_LIR_FUNCTION_DEFINITION ||
                (c->source->declarations->functions[f].cleanup_owner && !c->cleanup_landed[f])) continue;
            data->recovered = true;
            data->rooted = c->rooted[f] != 0;
        }
    }
    XrLirSource source = {0};
    XrLirStatus status = XR_LIR_OK;
    if (xr_lir_internal_recovery_unlanded(c->module, &source, &status)) {
        lower_error_source(c, XR_LIR_UNSUPPORTED, "failure point where a panic handler can be active, without "
            "a failure edge, is not supported by LIR lowering yet", &source);
        return false;
    }
    return status == XR_LIR_OK || lower_build(c, status);
}

/* Build the entry flags separately from testing them. A failed allocation
 * must stop lowering even when the block would need no depth update. */
static bool lower_recovery_entries(LowerFunction *f) {
    Lower *c = f->owner;
    if (!f->recovery_entries) {
        f->recovery_entries = lower_alloc(c, (size_t)f->source->block_count + 1, 1);
        if (!f->recovery_entries) return false;
        f->recovery_entries[f->source->block_count] = 1;
        for (uint32_t a = 0; a < f->source->block_count; ++a) {
            if (!f->reachable[a]) continue;
            const XrXirInstruction *term = lower_term(c, f->source, a);
            if (!term) return false;
            uint32_t depth = lower_recovery_depth(f->source, a);
            for (uint32_t e = 0; e < lower_edge_count(c, f->source, term); ++e) {
                uint32_t target = term->targets[e];
                if (target < f->source->block_count && lower_recovery_depth(f->source, target) != depth)
                    f->recovery_entries[target] |= 1;
            }
        }
    }
    return true;
}

/* Every handler block is entered by at least one landing: a try body whose
 * failure points all leave without a failure edge cannot reach it yet. */
static bool lower_recovery_handlers_landed(LowerFunction *f) {
    Lower *c = f->owner;
    if (!c->recovery) return true;
    for (uint32_t b = 0; b < f->source->block_count; ++b) {
        const XrXirBlock *block = &f->source->blocks[b];
        if (!f->reachable[b] || !block->count || f->source->instructions[block->first].op != XR_XIR_PANIC_CATCH)
            continue;
        if (!f->recovery_entries || !(f->recovery_entries[b] & 2))
            return lower_unsupported(c, "panic handler whose try body fails only without a failure edge");
    }
    return true;
}

static bool lower_recovery_set(LowerFunction *f, XrLirBlock block, uint32_t depth) {
    Lower *c = f->owner;
    if (depth > UINT16_MAX) return lower_unsupported(c, "panic handlers nested too deeply");
    XrLirInstruction set = {.op=XR_LIR_RECOVERY_SET,.type=XR_LIR_UNIT,.bits=depth,.source=lower_source(c)};
    return lower_build(c, xr_lir_emit_effect(c->module, block, &set));
}

/* Runs the cleanup code from FRONTIER down to TARGET in a landing, between
 * the bracket that skips it for a fatal status. */
static bool lower_recovery_unwind(LowerFunction *f, XrLirBlock block, uint32_t frontier, uint32_t target,
    LowerCleanupTransfer transfer) {
    Lower *c = f->owner;
    if (frontier == target) return true;
    XrLirInstruction begin = {.op=XR_LIR_UNWIND_BEGIN,.type=XR_LIR_UNIT,.source=lower_source(c)};
    XrLirInstruction end = {.op=XR_LIR_UNWIND_END,.type=XR_LIR_UNIT,.source=lower_source(c)};
    uint32_t retire = 0;
    if (!lower_build(c, xr_lir_emit_effect(c->module, block, &begin))) return false;
    while (frontier != target) {
        uint32_t parent = 0, handler = 0;
        if (xr_xir_cleanup_frontier(f->source, frontier, &parent, &handler) != XR_XIR_OK)
            return lower_unsupported(c, "invalid cleanup frontier on a failure landing");
        const XrXirInstruction *registration = &f->source->instructions[frontier - 1];
        /* A for-in registration already owns its iterator or borrows the
         * caller's formal. The ordinary cleanup closes and retires it. */
        bool iterator = registration->args[1] == 1 &&
            lower_iterator_cleanup_helper(c, (uint32_t)registration->immediate);
        bool endpoint = registration->args[1] == 1 &&
            lower_cleanup_channel_closer(c, &c->source->functions[registration->immediate]);
        /* The first argument of a method cleanup can borrow the same
         * receiver formal throughout the activation, including its landing. */
        bool receiver = lower_cleanup_receiver_capture(c, f->source, registration);
        if (iterator && !retire) retire = frontier;
        for (uint32_t a = 0; a < registration->args[1]; ++a) {
            XrXirType type = xr_xir_operand_type(f->source, f->source->operands[registration->args[0] + a]);
            if (!lower_cleanup_scalar(type) && !lower_cleanup_cell(c, type) &&
                !lower_cleanup_owner(c, type) && !lower_cleanup_ref(c, type) &&
                !(iterator && lower_iterator_type(c, type)) && !endpoint && !(receiver && a == 0))
                return lower_unsupported(c, "failure landing through a cleanup that captures a binding or owner");
        }
        if (!lower_cleanup_call(f, block, frontier, transfer)) return false;
        frontier = parent;
    }
    return lower_build(c, xr_lir_emit_effect(c->module, block, &end)) &&
        lower_cleanup_retire_iterators(f, block, retire, target);
}

static bool lower_recovery_role(LowerFunction *f, XrLirBlock block, uint32_t frontier) {
    return !frontier || lower_build(f->owner,
        xr_lir_internal_cleanup_block(f->owner->module, block, lower_cleanup_role(f, frontier), 0, NULL, 0));
}

static bool lower_handler_cells_exit(LowerFunction *, uint32_t, XrLirBlock, XrLirValue, XrLirSource);

/* Ends the landing FAILURE of a point in block B, whose cleanup code up to
 * the handler's frontier has run, with STATUS: a panic enters the handler
 * with the Cell states of the point; any other status runs the rest of the
 * cleanup code and leaves. */
static bool lower_recovery_landing(LowerFunction *f, uint32_t b, XrLirBlock failure, XrLirValue status,
    uint32_t handler, const XrLirValue *kept, uint32_t kept_count) {
    Lower *c = f->owner;
    XrLirSource source = lower_source(c);
    uint32_t target = f->source->blocks[handler].frontier;
    if (f->phis[handler] || f->source->instructions[f->source->blocks[handler].first].op != XR_XIR_PANIC_CATCH)
        return lower_unsupported(c, "panic handler without its catch at the start");
    if (!lower_recovery_entries(f)) return false;
    f->recovery_entries[handler] |= 2;
    /* The owners the landing kept are the states of the owner Cells the
     * handler reads, in Cell order; they reach the handler through the
     * dispatch, or are released on the way out. */
    uint32_t count = 0;
    for (uint32_t cell = 0; cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f, handler, cell)) {
            if (!f->current[cell].id) return lower_unsupported(c, "panic handler reads a binding without a state");
            ++count;
        }
    const XrLirFunctionData *function = &c->module->functions[f->function.id - 1];
    XrLirValue *states = lower_alloc(c, count + 1, sizeof(*states));
    XrLirType *types = lower_alloc(c, (size_t)kept_count + 1, sizeof(*types));
    XrLirValue *dispatched = lower_alloc(c, (size_t)kept_count + 1, sizeof(*dispatched));
    XrLirValue *taken = lower_alloc(c, (size_t)kept_count + 1, sizeof(*taken));
    XrLirValue *left = lower_alloc(c, (size_t)kept_count + 1, sizeof(*left));
    XrLirValue *forwarded = lower_alloc(c, (size_t)kept_count + 1, sizeof(*forwarded));
    if (!states || !types || !dispatched || !taken || !left || !forwarded) {
        xr_free(states); xr_free(types); xr_free(dispatched); xr_free(taken); xr_free(left); xr_free(forwarded);
        return false;
    }
    types[0] = XR_LIR_U8;
    for (uint32_t k = 0; k < kept_count; ++k) types[k + 1] = function->values[kept[k].id - 1].type;
    XrLirBlock dispatch = {0}, take = {0}, rest = {0};
    XrLirValue received = {0}, panic = {0}, compare[2] = {{0}};
    XrLirInstruction constant = {.op=XR_LIR_CONST,.type=XR_LIR_U8,.bits=2,.source=source};
    XrLirInstruction test = {.op=XR_LIR_ICMP,.type=XR_LIR_I1,.predicate=XR_LIR_EQ,.operands=compare,
        .operand_count=2,.source=source};
    XrLirInstruction enter = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.source=source};
    XrLirInstruction forward = {.op=XR_LIR_BR,.type=XR_LIR_UNIT,.edge_count=1,.source=source};
    bool good = lower_build(c, xr_lir_add_block(c->module, f->function, types, kept_count + 1, &dispatch)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, types + 1, kept_count, &take)) &&
        lower_build(c, xr_lir_add_block(c->module, f->function, types + 1, kept_count, &rest)) &&
        lower_fail_shapes(f, dispatch, kept, kept_count, 1) &&
        lower_recovery_role(f, dispatch, target) && lower_recovery_role(f, take, target) &&
        lower_recovery_role(f, rest, target);
    forwarded[0] = status;
    for (uint32_t k = 0; k < kept_count; ++k) forwarded[k + 1] = kept[k];
    forward.edges[0] = (XrLirEdge){dispatch, forwarded, kept_count + 1};
    good = good && lower_build(c, xr_lir_set_terminator(c->module, failure, &forward)) &&
        lower_build(c, xr_lir_block_parameter(c->module, dispatch, 0, &received));
    for (uint32_t k = 0; good && k < kept_count; ++k)
        good = lower_build(c, xr_lir_block_parameter(c->module, dispatch, k + 1, &dispatched[k]));
    good = good && lower_fail_shapes(f, take, dispatched, kept_count, 0) &&
        lower_fail_shapes(f, rest, dispatched, kept_count, 0);
    for (uint32_t k = 0; good && k < kept_count; ++k)
        good = lower_build(c, xr_lir_block_parameter(c->module, take, k, &taken[k])) &&
            lower_build(c, xr_lir_block_parameter(c->module, rest, k, &left[k]));
    count = 0;
    for (uint32_t cell = 0, k = 0; good && cell < f->cell_count; ++cell)
        if (lower_block_state_parameter(f, handler, cell)) {
            bool owned = xr_lir_block_owner_type(c->module, f->cell_types[cell]);
            if (owned) forwarded[k] = f->current[cell];
            states[count++] = owned ? taken[k++] : f->current[cell];
        }
    compare[0] = received;
    good = good && lower_build(c, xr_lir_emit_value(c->module, dispatch, &constant, &compare[1])) &&
        lower_build(c, xr_lir_emit_value(c->module, dispatch, &test, &panic));
    XrLirInstruction branch = {.op=XR_LIR_CONDBR,.type=XR_LIR_UNIT,.operands=&panic,.operand_count=1,
        .edge_count=2,.edges={{.target=take,.arguments=dispatched,.argument_count=kept_count},
            {.target=rest,.arguments=dispatched,.argument_count=kept_count}},.source=source};
    enter.edges[0] = (XrLirEdge){f->blocks[handler], states, count};
    good = good && lower_build(c, xr_lir_set_terminator(c->module, dispatch, &branch)) &&
        lower_lexical_unwind_to(f, take, f->lexical.current, f->lexical.count ? f->lexical.incoming[handler] : 0) &&
        lower_recovery_set(f, take, lower_recovery_depth(f->source, handler)) &&
        lower_build(c, xr_lir_set_terminator(c->module, take, &enter)) &&
        lower_recovery_set(f, rest, 0) && lower_recovery_unwind(f, rest, target, 0,
            (LowerCleanupTransfer){forwarded, kept_count, 0});
    for (uint32_t k = 0; good && k < kept_count; ++k) {
        XrLirInstruction drop = {.op=lower_fail_release(f, types[k + 1]),.type=XR_LIR_UNIT,
            .operands=&left[k],.operand_count=1};
        good = lower_build(c, xr_lir_emit_effect(c->module, rest, &drop));
    }
    good = good &&
        lower_task_releases(f, b, c->instruction, rest, XR_LIR_TASK_UNWIND_RELEASE, source, 0, LOWER_NO_BLOCK,
            handler, NULL);
    good = good && lower_lexical_unwind(f, rest);
    LowerCellPad *pad = f->cell_pad_count ? &f->cell_pads[f->cell_pad_count - 1] : NULL;
    if (good && pad && pad->landing.id == failure.id) {
        pad->rest = rest;
        pad->status = received;
        pad->source = source;
    } else if (good) good = lower_handler_cells_exit(f, handler, rest, received, source);
    xr_free(states); xr_free(types); xr_free(dispatched); xr_free(taken); xr_free(left); xr_free(forwarded);
    return good;
}

/* A handler's catch takes the pending panic, as its PanicInfo when bound. */
static bool lower_recovery_take(LowerFunction *f, uint32_t b, const XrXirInstruction *op, uint32_t result) {
    Lower *c = f->owner;
    if (!c->recovery || op != &f->source->instructions[f->source->blocks[b].first])
        return lower_unsupported(c, "panic catch outside a handler's start");
    XrLirType type = op->type == XR_XIR_UNIT ? XR_LIR_UNIT : lower_type(c, op->type);
    if (type != XR_LIR_UNIT && type != XR_LIR_PANIC_INFO) return lower_unsupported(c, "panic catch binding type");
    XrLirInstruction take = {.op=XR_LIR_PANIC_TAKE,.type=type,.source=lower_source(c)};
    return type == XR_LIR_UNIT ? lower_build(c, xr_lir_emit_effect(c->module, f->blocks[b], &take)) :
        lower_build(c, xr_lir_emit_value(c->module, f->blocks[b], &take, &f->values[result]));
}

static bool lower_fail_point_blocks(LowerFunction *);
/* A function leaves with the recovery count it was entered with. A try
 * assertion inside a handler or cleanup code lands as a failure point does
 * where the function takes failure edges. */
static bool lower_recovery_exit(LowerFunction *f, uint32_t b, const XrXirInstruction *term) {
    Lower *c = f->owner;
    if (!c->recovery) return true;
    bool inside = lower_recovery_depth(f->source, b) != 0;
    if (term->op == XR_XIR_PANIC_ERROR && (inside || f->source->blocks[b].frontier) &&
        !(c->recovered && c->recovered[f->source - c->source->functions] && lower_fail_point_blocks(f)))
        return lower_unsupported(c, "panic that is not a failure point inside a handler or cleanup");
    if (!inside || (term->op != XR_XIR_RETURN && term->op != XR_XIR_THROW)) return true;
    return lower_recovery_set(f, f->blocks[b], 0);
}
