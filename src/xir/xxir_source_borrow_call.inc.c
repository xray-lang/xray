/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_source_borrow_call.inc.c - Ref loans against callables that capture the lent variable
 *
 * KEY CONCEPT:
 *   A variable lent by ref, whole or in part, must not be reachable from a
 *   callable that can run during the call. A closure that is only called or
 *   handed to non-escaping parameters can run only where it is an argument or
 *   the callee, so that call is checked against its captures, including those
 *   of the closures it captures. A parameter stands for every closure that a
 *   call hands to it. Any other use (a store, a join, a return, an escaping
 *   or generic parameter, an argument of a callable value whose closures are
 *   not known) saves the closure where any later call may reach it, so a
 *   variable it captures cannot be lent by ref at all.
 *   The check runs once over the finished module: a closure saved by a later
 *   instruction or another function still reaches every call.
 */
/* A callable argument that reaches a parameter; the list starts at the
 * parameter's class. The direction matters: two closures handed to the same
 * function stay apart everywhere else. */
typedef struct SourceLoanFlow { uint32_t argument, next; } SourceLoanFlow;

typedef struct SourceLoanCheck {
    SourceContext *ctx;
    XrXirModule module;
    XrXirDeclarations declarations;
    uint32_t *offsets, *parent, *closure_head, *closure_next, *stamps, *pending, *flow_head;
    uint8_t *saved, *captured, *unknown;
    SourceLoanFlow *flows;
    uint32_t count, stamp, pending_count, flow_count, flow_capacity;
} SourceLoanCheck;

static uint32_t source_loan_find(SourceLoanCheck *check, uint32_t node) {
    uint32_t root = node;
    while (check->parent[root] != root) root = check->parent[root];
    while (check->parent[node] != root) {
        uint32_t next = check->parent[node];
        check->parent[node] = root;
        node = next;
    }
    return root;
}

static void source_loan_union(SourceLoanCheck *check, uint32_t a, uint32_t b) {
    a = source_loan_find(check, a);
    b = source_loan_find(check, b);
    if (a != b) check->parent[a < b ? b : a] = a < b ? a : b;
}

static uint32_t source_loan_node(const SourceLoanCheck *check, uint32_t function, uint32_t value) {
    return check->offsets[function] + value;
}

static bool source_loan_value(const SourceLoanCheck *check, uint32_t function, uint32_t value) {
    return value < check->offsets[function + 1] - check->offsets[function];
}

/* The function owning a value node, by its offset range. */
static uint32_t source_loan_function(const SourceLoanCheck *check, uint32_t node) {
    uint32_t low = 0, high = check->module.function_count;
    while (high - low > 1) {
        uint32_t middle = low + (high - low) / 2;
        if (check->offsets[middle] <= node) low = middle; else high = middle;
    }
    return low;
}

/* Value operands of one finished instruction, without block identities.
 * A PHI table alternates predecessor and value; an indirect callee is the
 * immediate and is reported separately by the caller. */
static uint32_t source_loan_operands(const SourceLoanCheck *check, uint32_t function,
    const XrXirInstruction *op, const uint32_t **operands, uint32_t *stride) {
    const XrXirFunction *body = &check->module.functions[function];
    *stride = op->op == XR_XIR_PHI ? 2u : 1u;
    if (xr_xir_op_uses_operand_table(op->op)) {
        if (op->args[0] > body->operand_count || op->args[1] > body->operand_count - op->args[0]) return UINT32_MAX;
        uint32_t count = op->op == XR_XIR_PHI ? op->args[1] / 2u : op->args[1];
        /* A function without operands has no table: an empty use list must
         * not offset its null pointer. */
        *operands = count ? body->operands + op->args[0] + (op->op == XR_XIR_PHI ? 1u : 0u) : NULL;
        return count;
    }
    *operands = op->args;
    uint32_t count = xir_instruction_operand_count(body, op, &check->module);
    return count <= 2u ? count : UINT32_MAX;
}

static bool source_loan_callable(const SourceLoanCheck *check, XrXirType type) {
    const XrXirTypes *types = &check->ctx->types;
    return xr_xir_callable_signature(types, type) && !xr_xir_type_is_c_callable(types, type);
}

/* Whether handing a closure to this operand keeps it inside the call. */
static bool source_loan_contained(const SourceLoanCheck *check, uint32_t function,
    const XrXirInstruction *op, uint32_t ordinal) {
    const XrXirTypes *types = &check->ctx->types;
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE) {
        if (op->immediate < 0 || (uint64_t)op->immediate >= check->module.function_count) return false;
        const XrXirFunction *target = &check->module.functions[op->immediate];
        return ordinal < target->parameter_count && source_loan_callable(check, target->parameters[ordinal]) &&
            !xr_xir_function_parameter_escaping(target, ordinal);
    }
    if (op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) {
        const XrXirTypeNode *signature = xr_xir_callable_signature(types,
            xr_xir_operand_type(&check->module.functions[function], (uint32_t)op->immediate));
        return signature && ordinal < signature->parameter_count &&
            source_loan_callable(check, signature->parameters[ordinal].type) && !signature->parameters[ordinal].escaping;
    }
    return false;
}

static bool source_loan_alias(XrXirOp op) {
    return op == XR_XIR_COPY || op == XR_XIR_OWNED_RETAIN || op == XR_XIR_FUNCTION_WEAKEN ||
        op == XR_XIR_VALUE_TAKE || op == XR_XIR_PLACE_BORROW ||
        op == XR_XIR_FIELD_PLACE || op == XR_XIR_INDEX_PLACE;
}

/* Operands bound to the target's leading capture parameters. */
static uint32_t source_loan_capture_target(const SourceLoanCheck *check, const XrXirInstruction *op) {
    if (op->op != XR_XIR_FUNCTION_REF) return UINT32_MAX;
    if (op->immediate < 0 || (uint64_t)op->immediate >= check->module.function_count) return UINT32_MAX;
    return (uint32_t)op->immediate;
}

static bool source_loan_fail(SourceLoanCheck *check, uint32_t function, uint32_t instruction,
    XrXirStatus status, const char *message) {
    SourceContext *ctx = check->ctx;
    SourceFunction *body = &ctx->bodies[function];
    ctx->module = body->module;
    source_fail(ctx, body->node, status, message);
    if (status == XR_XIR_BAD_TYPE && body->debug_points &&
        instruction < check->module.functions[function].instruction_count) {
        /* A call names its callee's position; anything else its statement. */
        const XrXirSourceDebugPoint *point = &body->debug_points[instruction];
        bool call = point->call_line > 0 && point->call_column > 0;
        if (point->range.line > 0) {
            ctx->diagnostic.module = point->range.module;
            ctx->diagnostic.line = call ? point->call_line : point->range.line;
            ctx->diagnostic.column = call ? point->call_column : point->range.column;
        }
    }
    return false;
}

/* Identity classes: aliases, projections and capture bindings join the class
 * of the value they name. Closures are listed under their class. A class with
 * a member that is neither of these can hold closures built elsewhere. */
static bool source_loan_classes(SourceLoanCheck *check) {
    for (uint32_t f = 0; f < check->module.function_count; ++f) {
        const XrXirFunction *body = &check->module.functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 256) && !source_request_poll(check->ctx, NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            uint32_t result = source_loan_node(check, f, body->parameter_count + i);
            if (source_loan_alias(op->op)) {
                if (!source_loan_value(check, f, op->args[0])) goto invalid;
                source_loan_union(check, result, source_loan_node(check, f, op->args[0]));
                continue;
            }
            uint32_t target = source_loan_capture_target(check, op);
            if (target == UINT32_MAX) continue;
            const uint32_t *operands; uint32_t stride;
            uint32_t count = source_loan_operands(check, f, op, &operands, &stride);
            if (count == UINT32_MAX) goto invalid;
            uint32_t captures = check->declarations.functions[target].capture_count;
            const XrXirFunction *callee = &check->module.functions[target];
            for (uint32_t a = 0; a < count && a < captures && a < callee->parameter_count; ++a) {
                if (!source_loan_value(check, f, operands[a])) goto invalid;
                source_loan_union(check, source_loan_node(check, f, operands[a]), source_loan_node(check, target, a));
            }
        }
    }
    for (uint32_t f = 0; f < check->module.function_count; ++f) {
        const XrXirFunction *body = &check->module.functions[f];
        for (uint32_t p = check->declarations.functions[f].capture_count; p < body->parameter_count; ++p)
            check->unknown[source_loan_find(check, source_loan_node(check, f, p))] = 1;
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 256) && !source_request_poll(check->ctx, NULL)) return false;
            XrXirOp op = body->instructions[i].op;
            if (source_loan_alias(op)) continue;
            uint32_t node = source_loan_node(check, f, body->parameter_count + i);
            uint32_t root = source_loan_find(check, node);
            if (op != XR_XIR_FUNCTION_REF) { check->unknown[root] = 1; continue; }
            check->closure_next[node] = check->closure_head[root];
            check->closure_head[root] = node;
        }
    }
    return true;
invalid:
    return source_fail(check->ctx, NULL, XR_XIR_BAD_STRUCTURE, "ref loan check found an operand outside its function");
}

static void source_loan_mark(SourceLoanCheck *check, uint32_t node) {
    uint32_t root = source_loan_find(check, node);
    if (check->saved[root]) return;
    check->saved[root] = 1;
    check->pending[check->pending_count++] = root;
}

/* Record that a call hands ARGUMENT to a parameter of TARGET. */
static bool source_loan_flow(SourceLoanCheck *check, uint32_t target, uint32_t parameter, uint32_t argument) {
    if (check->flow_count == check->flow_capacity) {
        XrXirStatus status = XR_XIR_OK;
        SourceLoanFlow *grown = xir_compile_array_grow(&check->ctx->compile, check->flows, check->flow_count,
            sizeof(*grown), &check->flow_capacity, &status);
        if (!grown) return source_fail(check->ctx, NULL, status, "ref loan check has no room for its call arguments");
        check->flows = grown;
    }
    uint32_t root = source_loan_find(check, source_loan_node(check, target, parameter));
    check->flows[check->flow_count] = (SourceLoanFlow){argument, check->flow_head[root]};
    check->flow_head[root] = check->flow_count++;
    return true;
}

/* Follow a contained argument into the direct callee, or into every closure
 * that the callee value names. One whose closures are not all known may hand
 * the argument to any of them, which is as far as a saved closure reaches. */
static bool source_loan_hand(SourceLoanCheck *check, uint32_t function, const XrXirInstruction *op,
    uint32_t ordinal, uint32_t node) {
    if (op->op == XR_XIR_CALL || op->op == XR_XIR_INVOKE)
        return source_loan_flow(check, (uint32_t)op->immediate, ordinal, node);
    uint32_t callee = source_loan_find(check, source_loan_node(check, function, (uint32_t)op->immediate));
    if (check->unknown[callee]) { source_loan_mark(check, node); return true; }
    for (uint32_t closure = check->closure_head[callee]; closure != UINT32_MAX; closure = check->closure_next[closure]) {
        uint32_t f = source_loan_function(check, closure);
        const XrXirFunction *body = &check->module.functions[f];
        uint32_t target = source_loan_capture_target(check,
            &body->instructions[closure - check->offsets[f] - body->parameter_count]);
        uint32_t captures = target == UINT32_MAX ? 0 : check->declarations.functions[target].capture_count;
        if (target == UINT32_MAX || captures + ordinal >= check->module.functions[target].parameter_count)
            return source_fail(check->ctx, NULL, XR_XIR_BAD_STRUCTURE, "ref loan check lost a callee parameter");
        if (!source_loan_flow(check, target, captures + ordinal, node)) return false;
    }
    return true;
}

/* A use outside the contained set saves the value's class. */
static bool source_loan_uses(SourceLoanCheck *check) {
    const XrXirTypes *types = &check->ctx->types;
    for (uint32_t f = 0; f < check->module.function_count; ++f) {
        const XrXirFunction *body = &check->module.functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 256) && !source_request_poll(check->ctx, NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            if (source_loan_alias(op->op) || op->op == XR_XIR_RELEASE) continue;
            const uint32_t *operands; uint32_t stride;
            uint32_t count = source_loan_operands(check, f, op, &operands, &stride);
            if (count == UINT32_MAX) goto invalid;
            uint32_t target = source_loan_capture_target(check, op);
            uint32_t captures = target == UINT32_MAX ? 0 : check->declarations.functions[target].capture_count;
            /* A task or generator keeps its captured variables past this call. */
            bool keeps = xr_xir_op_is_spawn(op->op) || op->op == XR_XIR_GENERATOR_NEW;
            for (uint32_t a = 0; a < count; ++a) {
                uint32_t value = operands[a * stride];
                if (!source_loan_value(check, f, value)) goto invalid;
                uint32_t node = source_loan_node(check, f, value);
                if (keeps && xr_xir_type_is_cell(types, xr_xir_operand_type(body, value))) {
                    check->captured[source_loan_find(check, node)] = 1;
                    continue;
                }
                /* A capture follows its closure: saved only if the closure is. */
                if (a < captures) continue;
                if (!source_loan_contained(check, f, op, a)) source_loan_mark(check, node);
                else if (!source_loan_hand(check, f, op, a, node)) return false;
            }
        }
    }
    return true;
invalid:
    return source_fail(check->ctx, NULL, XR_XIR_BAD_STRUCTURE, "ref loan check found an operand outside its function");
}

/* A saved closure saves the closures it captures, and its captured
 * variables can no longer be lent. A saved parameter saves its arguments. */
static bool source_loan_propagate(SourceLoanCheck *check) {
    const XrXirTypes *types = &check->ctx->types;
    while (check->pending_count) {
        if (!source_request_poll(check->ctx, NULL)) return false;
        uint32_t root = check->pending[--check->pending_count];
        for (uint32_t flow = check->flow_head[root]; flow != UINT32_MAX; flow = check->flows[flow].next)
            source_loan_mark(check, check->flows[flow].argument);
        for (uint32_t node = check->closure_head[root]; node != UINT32_MAX; node = check->closure_next[node]) {
            uint32_t f = source_loan_function(check, node);
            const XrXirFunction *body = &check->module.functions[f];
            const XrXirInstruction *op = &body->instructions[node - check->offsets[f] - body->parameter_count];
            const uint32_t *operands; uint32_t stride;
            uint32_t count = source_loan_operands(check, f, op, &operands, &stride);
            uint32_t target = source_loan_capture_target(check, op);
            if (count == UINT32_MAX || target == UINT32_MAX) goto invalid;
            uint32_t captures = check->declarations.functions[target].capture_count;
            for (uint32_t a = 0; a < count && a < captures; ++a) {
                uint32_t capture = source_loan_node(check, f, operands[a]);
                if (xr_xir_type_is_cell(types, xr_xir_operand_type(body, operands[a])))
                    check->captured[source_loan_find(check, capture)] = 1;
                else source_loan_mark(check, capture);
            }
        }
    }
    return true;
invalid:
    return source_fail(check->ctx, NULL, XR_XIR_BAD_STRUCTURE, "ref loan check lost a closure constructor");
}

/* Whether a callable class captures the variable class, directly, through the
 * closures it captures or through the arguments of a parameter. */
static bool source_loan_reaches(SourceLoanCheck *check, uint32_t root, uint32_t variable, uint32_t depth) {
    const XrXirTypes *types = &check->ctx->types;
    if (check->stamps[root] == check->stamp) return false;
    check->stamps[root] = check->stamp;
    if (depth > 64) return true;
    for (uint32_t flow = check->flow_head[root]; flow != UINT32_MAX; flow = check->flows[flow].next)
        if (source_loan_reaches(check, source_loan_find(check, check->flows[flow].argument), variable, depth + 1))
            return true;
    for (uint32_t node = check->closure_head[root]; node != UINT32_MAX; node = check->closure_next[node]) {
        uint32_t f = source_loan_function(check, node);
        const XrXirFunction *body = &check->module.functions[f];
        const XrXirInstruction *op = &body->instructions[node - check->offsets[f] - body->parameter_count];
        const uint32_t *operands; uint32_t stride;
        uint32_t count = source_loan_operands(check, f, op, &operands, &stride);
        uint32_t target = source_loan_capture_target(check, op);
        if (count == UINT32_MAX || target == UINT32_MAX) return true;
        uint32_t captures = check->declarations.functions[target].capture_count;
        for (uint32_t a = 0; a < count && a < captures; ++a) {
            uint32_t capture = source_loan_find(check, source_loan_node(check, f, operands[a]));
            if (xr_xir_type_is_cell(types, xr_xir_operand_type(body, operands[a]))) {
                if (capture == variable) return true;
            } else if (source_loan_reaches(check, capture, variable, depth + 1)) return true;
        }
    }
    return false;
}

/* A projected ref leaves its selector overlap with a callback capture to the
 * place proof; a saved closure reaches the whole variable either way. */
static bool source_loan_projected(const SourceLoanCheck *check, uint32_t function, uint32_t value) {
    const XrXirFunction *body = &check->module.functions[function];
    while (value >= body->parameter_count) {
        const XrXirInstruction *op = &body->instructions[value - body->parameter_count];
        bool whole = xr_xir_op_borrows_binding(body, op);
        if (op->op == XR_XIR_PLACE_BORROW && !whole) return true;
        if (!whole && op->op != XR_XIR_COPY && op->op != XR_XIR_OWNED_RETAIN && op->op != XR_XIR_FUNCTION_WEAKEN) return false;
        if (op->args[0] >= value) return false;
        value = op->args[0];
    }
    return false;
}

static bool source_loan_call(XrXirOp op) {
    return op == XR_XIR_CALL || op == XR_XIR_CALL_INDIRECT || op == XR_XIR_INVOKE ||
        op == XR_XIR_INVOKE_INDIRECT || op == XR_XIR_CALL_REQUIREMENT;
}

static bool source_loan_calls(SourceLoanCheck *check) {
    const XrXirTypes *types = &check->ctx->types;
    for (uint32_t f = 0; f < check->module.function_count; ++f) {
        const XrXirFunction *body = &check->module.functions[f];
        for (uint32_t i = 0; i < body->instruction_count; ++i) {
            if (!(i % 256) && !source_request_poll(check->ctx, NULL)) return false;
            const XrXirInstruction *op = &body->instructions[i];
            if (!source_loan_call(op->op)) continue;
            const uint32_t *operands; uint32_t stride;
            uint32_t count = source_loan_operands(check, f, op, &operands, &stride);
            if (count == UINT32_MAX) return source_fail(check->ctx, NULL, XR_XIR_BAD_STRUCTURE,
                "ref loan check found an operand outside its function");
            bool indirect = op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT;
            for (uint32_t a = 0; a < count; ++a) {
                if (!xr_xir_type_is_cell(types, xr_xir_operand_type(body, operands[a]))) continue;
                uint32_t variable = source_loan_find(check, source_loan_node(check, f, operands[a]));
                if (check->captured[variable]) return source_loan_fail(check, f, i, XR_XIR_BAD_TYPE,
                    "E0382: ref argument lends a variable captured by a closure that is stored, joined "
                    "or escapes, so the closure may run during the call");
                if (source_loan_projected(check, f, operands[a])) continue;
                for (uint32_t c = 0; c <= count; ++c) {
                    if (c == count && !indirect) break;
                    uint32_t callable = c < count ? operands[c] : (uint32_t)op->immediate;
                    if (c == a || !source_loan_value(check, f, callable)) continue;
                    ++check->stamp;
                    if (source_loan_reaches(check, source_loan_find(check, source_loan_node(check, f, callable)),
                        variable, 0)) return source_loan_fail(check, f, i, XR_XIR_BAD_TYPE,
                        "E0382: this ref argument conflicts with a closure that captures the same variable");
                }
            }
        }
    }
    return true;
}

static bool source_borrow_calls(SourceContext *ctx) {
    SourceLoanCheck check = {.ctx = ctx};
    check.module = source_module_view(ctx, &check.declarations);
    uint32_t functions = check.module.function_count;
    if (!check.declarations.functions && functions)
        return source_fail(ctx, NULL, XR_XIR_BAD_STRUCTURE, "ref loan check has no function identities");
    bool ok = false;
    check.offsets = source_scratch(ctx, (size_t)functions + 1, sizeof(*check.offsets), true);
    if (!check.offsets) goto done;
    uint64_t count = 0;
    for (uint32_t f = 0; f < functions; ++f) {
        count += (uint64_t)check.module.functions[f].parameter_count + check.module.functions[f].instruction_count;
        if (count >= UINT32_MAX) {
            source_fail(ctx, NULL, XR_XIR_BUDGET, "ref loan check value count exhausted");
            goto done;
        }
        check.offsets[f + 1] = (uint32_t)count;
    }
    check.count = (uint32_t)count;
    if (!check.count) { ok = true; goto done; }
    uint32_t *words = source_scratch(ctx, (size_t)check.count * 6u, sizeof(*words), false);
    uint8_t *flags = words ? source_scratch(ctx, (size_t)check.count * 3u, sizeof(*flags), true) : NULL;
    if (!words || !flags) { xr_compile_resources_free(words); goto done; }
    check.parent = words;
    check.closure_head = words + check.count;
    check.closure_next = words + (size_t)check.count * 2u;
    check.stamps = words + (size_t)check.count * 3u;
    check.pending = words + (size_t)check.count * 4u;
    check.flow_head = words + (size_t)check.count * 5u;
    check.saved = flags;
    check.captured = flags + check.count;
    check.unknown = flags + (size_t)check.count * 2u;
    for (uint32_t n = 0; n < check.count; ++n) {
        check.parent[n] = n;
        check.closure_head[n] = check.closure_next[n] = check.flow_head[n] = UINT32_MAX;
        check.stamps[n] = 0;
    }
    ok = source_loan_classes(&check) && source_loan_uses(&check) &&
        source_loan_propagate(&check) && source_loan_calls(&check);
    xr_compile_resources_free(words);
    xr_compile_resources_free(flags);
    xr_compile_resources_free(check.flows);
done:
    xr_compile_resources_free(check.offsets);
    return ok;
}
