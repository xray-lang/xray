/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable_bounds.inc.c - Function values that must not outlive a frame
 *
 * KEY CONCEPT:
 *   A formal that the callee may not keep, and a heap environment over one,
 *   end no later than the call. An environment in the frame of its function is
 *   written again whenever its constructor runs, so nothing but the constructor
 *   may name it: it reaches no edge, no other owner and no heap environment.
 *   Apart from its extent, a worker takes only a function whose constructors
 *   are known to copy no owner.
 */
typedef enum LirCallableBound {
    LIR_CALLABLE_FREE,  /* Anything may keep it. */
    LIR_CALLABLE_CALL,  /* It lives as long as this call. */
    LIR_CALLABLE_FRAME, /* It names an environment in this frame. */
    LIR_CALLABLE_EXTENT = 3,
    LIR_CALLABLE_LOCAL = 4 /* No worker can take it. */
} LirCallableBound;

static bool lir_callable_formal_sendable(const XrLirModule *m, const XrLirFunctionData *f, uint32_t parameter) {
    XrLirCallableType signature;
    return parameter >= f->closure.capture_count && lir_callable_parameter_escapes(f, parameter) &&
        xr_lir_callable_type_view(m, f->parameter_types[parameter], &signature) == XR_LIR_OK &&
        (signature.flags & XR_LIR_CALLABLE_SENDABLE);
}

static uint8_t lir_callable_bound(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, const uint8_t *bounds) {
    if (lir_callable_alias(v->op)) return bounds[v->operands[0] - 1];
    if (v->op != XR_LIR_FUNCTION_REF) return LIR_CALLABLE_LOCAL;
    uint32_t captures = m->functions[v->callee - 1].closure.capture_count;
    if (captures && v->bits == XR_LIR_CLOSURE_FRAME) return LIR_CALLABLE_FRAME;
    uint8_t bound = LIR_CALLABLE_FREE;
    for (uint32_t p = 0; p < captures; ++p) {
        XrLirType type = f->values[v->operands[p] - 1].type;
        if (type != XR_LIR_I64) bound |= LIR_CALLABLE_LOCAL;
        if (xr_lir_function_owner_type(m, type) && (bounds[v->operands[p] - 1] & LIR_CALLABLE_EXTENT))
            bound |= LIR_CALLABLE_CALL;
    }
    return bound;
}

static bool lir_callable_bound_use(const XrLirModule *m, const XrLirFunctionData *f,
    const XrLirInstructionView *v, uint32_t operand, uint8_t bound) {
    bool worker = v->op == XR_LIR_GO || v->op == XR_LIR_SCOPED_GO;
    if (!(bound & LIR_CALLABLE_EXTENT)) return !worker || !(bound & LIR_CALLABLE_LOCAL);
    bound &= LIR_CALLABLE_EXTENT;
    switch (v->op) {
    case XR_LIR_CALL: case XR_LIR_INVOKE:
        return !lir_callable_parameter_escapes(&m->functions[v->callee - 1], operand);
    case XR_LIR_FUNCTION_REF:
        return (v->bits == XR_LIR_CLOSURE_FRAME || bound == LIR_CALLABLE_CALL) &&
            !lir_callable_parameter_escapes(&m->functions[v->callee - 1], operand);
    case XR_LIR_CALL_INDIRECT: case XR_LIR_INVOKE_INDIRECT: {
        XrLirCallableType signature;
        return !operand || (xr_lir_callable_type_view(m, f->values[v->operands[0] - 1].type, &signature) == XR_LIR_OK &&
            !signature.parameters[operand - 1].escaping);
    }
    case XR_LIR_VALUE_RETAIN: return bound == LIR_CALLABLE_CALL;
    /* An Array operation keeps every function value it is given. */
    case XR_LIR_CALL_INTRINSIC: return !xr_lir_internal_array_intrinsic(m, v->intrinsic);
    case XR_LIR_RET: case XR_LIR_SUM_NEW: case XR_LIR_GO: case XR_LIR_SCOPED_GO: case XR_LIR_GENERATOR_NEW:
    case XR_LIR_RECORD_NEW: case XR_LIR_CLASS_NEW: case XR_LIR_CLASS_WRITE: case XR_LIR_CELL_NEW: case XR_LIR_CELL_WRITE:
    case XR_LIR_STATE_CONSTRUCT: case XR_LIR_STATE_INITIALIZE: case XR_LIR_STATE_WRITE:
    case XR_LIR_ARRAY_HELD_SET: case XR_LIR_ARRAY_HELD_PUSH:
        return false;
    default: return true;
    }
}

static XrLirStatus lir_callable_bounds(const XrLirModule *m, const XrLirFunctionData *f, uint32_t function,
    uint8_t *bounds, XrLirDiagnostic *d) {
    bool any = false;
    for (uint32_t v = 0; v < f->value_count; ++v) {
        bounds[v] = LIR_CALLABLE_FREE;
        any |= xr_lir_function_owner_type(m, f->values[v].type);
    }
    if (!any) return XR_LIR_OK;
    for (uint32_t p = 0; p < f->parameter_count; ++p)
        if (xr_lir_function_owner_type(m, f->parameter_types[p]))
            bounds[f->parameters[p] - 1] = (lir_callable_parameter_escapes(f, p) ? LIR_CALLABLE_FREE : LIR_CALLABLE_CALL) |
                (lir_callable_formal_sendable(m, f, p) ? 0 : LIR_CALLABLE_LOCAL);
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t b = 0; b < f->block_count; ++b) {
            const XrLirBlockData *block = &f->blocks[b];
            for (uint32_t i = 0; i < block->instruction_count; ++i) {
                const XrLirInstructionView *v = &block->instructions[i].view;
                if (!v->result || !xr_lir_function_owner_type(m, v->type)) continue;
                uint8_t bound = lir_callable_bound(m, f, v, bounds);
                changed |= bound != bounds[v->result - 1];
                bounds[v->result - 1] = bound;
            }
            const XrLirInstructionView *term = lir_terminator(f, b);
            for (uint32_t e = 0; e < term->edge_count; ++e) {
                uint32_t first = xr_lir_edge_parameter_offset(term, e);
                const uint32_t *formals = f->blocks[term->edges[e].target - 1].parameters;
                /* The outcome of a failing call arrives before the arguments. */
                for (uint32_t a = 0; a < first; ++a) {
                    uint8_t *known = &bounds[formals[a] - 1];
                    if (!xr_lir_function_owner_type(m, f->values[formals[a] - 1].type)) continue;
                    changed |= !(*known & LIR_CALLABLE_LOCAL);
                    *known |= LIR_CALLABLE_LOCAL;
                }
                for (uint32_t a = 0; a < term->edges[e].argument_count; ++a) {
                    uint32_t value = term->edges[e].arguments[a];
                    if (!xr_lir_function_owner_type(m, f->values[value - 1].type)) continue;
                    uint8_t incoming = bounds[value - 1], *known = &bounds[formals[first + a] - 1];
                    if (incoming == LIR_CALLABLE_FRAME)
                        return xr_lir_internal_error(d, "a frame environment crosses an edge",
                            function, b + 1, 0, &term->source);
                    changed |= (incoming & ~*known) != 0;
                    *known |= incoming;
                }
            }
        }
    }
    for (uint32_t b = 0; b < f->block_count; ++b)
        for (uint32_t i = 0; i < f->blocks[b].instruction_count; ++i) {
            const XrLirInstructionView *v = &f->blocks[b].instructions[i].view;
            for (uint32_t a = 0; a < v->operand_count; ++a)
                if (bounds[v->operands[a] - 1] && !lir_callable_bound_use(m, f, v, a, bounds[v->operands[a] - 1]))
                    return xr_lir_internal_error(d, "a borrowed function value escapes", function, b + 1, i + 1, &v->source);
        }
    return XR_LIR_OK;
}
