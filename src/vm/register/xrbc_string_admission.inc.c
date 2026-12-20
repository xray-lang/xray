/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_string_admission.inc.c - Validate String owners and empty managed loop-head obligations
 */
enum { RBC_BITS, RBC_STRING_BORROWED, RBC_STRING_OWNED, RBC_CELL_BORROWED,
       RBC_CELL_OWNED, RBC_EMPTY, RBC_STATE_BORROWED, RBC_STATE_REFERENCE,
       RBC_ARRAY_REF_CELL, RBC_ARRAY_REF_STATE, RBC_ARRAY_REF_FORMAL, RBC_ARRAY_REF_CAPTURED,
       RBC_VIEW_FRAME, RBC_VIEW_CELL, RBC_VIEW_SLICE, RBC_VIEW_RETURNED, RBC_FUNCTION, RBC_FUNCTION_OWNED, RBC_CAPTURED_CELL,
       RBC_SLICE_BORROWED, RBC_HELD_WIDE, RBC_HELD_BYTE, RBC_TASK_OWNED, RBC_GROUP_OWNED, RBC_GROUP_DRAINED,
       RBC_TASK_BORROWED, RBC_TASK_TRACKED, RBC_GROUP_WATCHED, RBC_GROUP_CAPTURE_FIRST,
       RBC_GROUP_CAPTURE_LAST = RBC_GROUP_CAPTURE_FIRST + (1 << XRT_SCOPE_CAPTURE_SLOTS) - 2,
       RBC_GROUP_I64_FIRST, RBC_GROUP_I64_LAST = RBC_GROUP_I64_FIRST + (1 << XRT_SCOPE_CAPTURE_SLOTS) - 2 };
static inline uint32_t rbc_scope_observed_mask(uint8_t state) {
    if (state >= RBC_GROUP_I64_FIRST && state <= RBC_GROUP_I64_LAST) return state - RBC_GROUP_I64_FIRST + 1;
    return state >= RBC_GROUP_CAPTURE_FIRST && state <= RBC_GROUP_CAPTURE_LAST ?
        (uint32_t)(state - RBC_GROUP_CAPTURE_FIRST + 1) : 0;
}
static inline uint8_t rbc_scope_observed_state(uint32_t mask, bool scalar) {
    if (mask && scalar) return (uint8_t)(RBC_GROUP_I64_FIRST + mask - 1);
    return mask ? (uint8_t)(RBC_GROUP_CAPTURE_FIRST + mask - 1) : RBC_GROUP_OWNED;
}
static bool rbc_function_state(uint8_t state) { return state == RBC_FUNCTION || state == RBC_FUNCTION_OWNED; }
/* A task parameter, or a call argument, borrows an owner that outlives it. */
static bool rbc_task_state(uint8_t state) { return state == RBC_TASK_OWNED || state == RBC_TASK_BORROWED; }
/* A held view register borrows the backing of an owner that stays in its home.
 * Only hold and growth produce it, MOV copies it between bits registers, and
 * each held word requires its element width. Any other write ends it. */
static bool rbc_held_state(uint8_t state) { return state == RBC_HELD_WIDE || state == RBC_HELD_BYTE; }
typedef struct RbcSpillState { uint32_t origin; uint8_t state; } RbcSpillState;
/* For a function value, scope is its storage class and lexical the scope that
 * owns it. An edge passes both to the argument it fills. */
typedef struct RbcValueEdgeState {
    RbcSpillState value;
    uint32_t scope, lexical;
    bool worker_function;
    uint64_t environments;
} RbcValueEdgeState;
typedef enum RbcScopePipeFailure {
    RBC_SCOPE_PIPE_CLEAR, RBC_SCOPE_PIPE_PROCESS, RBC_SCOPE_PIPE_CAPTURED,
    RBC_SCOPE_PIPE_FIRST_CLOSED, RBC_SCOPE_PIPE_BOTH_CLOSED
} RbcScopePipeFailure;
typedef struct RbcStringAdmission {
    const XrRbcModule *module;
    const XrRbcFunction *function;
    uint8_t state[XR_RBC_REGISTER_COUNT_MAX];
    uint32_t origin[XR_RBC_REGISTER_COUNT_MAX];
    RbcSpillState *spills;
    uint8_t *aggregates;
    RbcValueEdgeState *value_edges;
    size_t value_edge_capacity;
    uint32_t tracked_tasks;
    RbcScopePipeFailure scope_pipe_failure;
    /* Outgoing spill arguments written since the last call. A run stays in
     * one block and ends at the CALL whose callee expects exactly that many. */
    uint32_t outgoing;
} RbcStringAdmission;

typedef struct RbcStringIncoming {
    RbcStringAdmission state;
    size_t begin, end;
    uint32_t next;
    bool seen, queued;
} RbcStringIncoming;

typedef struct RbcStringGraph {
    RbcStringAdmission work;
    RbcStringIncoming *incoming;
    uint32_t *indices;
    RbcSpillState *spills;
    uint8_t *aggregates;
    RbcValueEdgeState *value_edges;
    size_t count;
    uint32_t head, tail;
    bool parameters_only;
} RbcStringGraph;

static bool rbc_group_live(const RbcStringAdmission *);

#include "xrbc_callable_scope_transfer.inc.c"

static bool rbc_string_state(uint8_t state) {
    return state == RBC_STRING_BORROWED || state == RBC_STRING_OWNED;
}
static bool rbc_cell_state(uint8_t state) {
    return state == RBC_CELL_BORROWED || state == RBC_CELL_OWNED;
}
static bool rbc_cell_parameter_origin(uint32_t parameter, uint32_t *origin) {
    if (parameter >= XR_RBC_REGISTER_COUNT_MAX || parameter > UINT32_MAX-UINT32_C(65537))
        return false;
    *origin = UINT32_C(65537) + parameter;
    return true;
}
static bool rbc_string_source(const RbcStringAdmission *s, uint32_t r) {
    return rbc_register_kind(s->function, r) == XR_RBC_STRING && rbc_string_state(s->state[r]);
}

static bool rbc_bits_destination(RbcStringAdmission *s, uint32_t r) {
    XrRbcRegisterKind kind = rbc_register_kind(s->function, r);
    if ((kind != XR_RBC_BITS && kind != XR_RBC_CALL_WINDOW) ||
        s->state[r] == RBC_STRING_OWNED || s->state[r] == RBC_CELL_OWNED) return false;
    /* Only a checked producer or an explicit spill transfer can attach a status origin. */
    s->origin[r] = 0;
    return true;
}
static void rbc_string_forget_borrows(RbcStringAdmission *s, uint32_t owner) {
    for (uint32_t r = 0; r < s->function->register_count; ++r)
        if (rbc_register_kind(s->function, r) == XR_RBC_CALL_WINDOW &&
            s->state[r] == RBC_STRING_BORROWED && s->origin[r] == owner + 1)
            s->state[r] = RBC_EMPTY;
}
static uint32_t rbc_task_formal_error(const XrRbcValueCode *code, uint32_t formal) {
    return code && code->task_parameter_errors && formal < code->parameter_count ? code->task_parameter_errors[formal] : 0;
}

static uint32_t rbc_task_formal_error_at(const XrRbcValueCode *code, uint32_t slot) {
    if (!code || !code->task_parameter_errors) return 0;
    for (uint32_t p = 0; p < code->parameter_count; ++p) {
        XrRbcValueLocation parameter = code->locations[code->parameters[p]];
        if (parameter.kind == XR_RBC_VALUE_REGISTER && parameter.index == slot) return rbc_task_formal_error(code, p);
    }
    return 0;
}

static void rbc_task_forget_borrows(RbcStringAdmission *s, uint32_t owner) {
    for (uint32_t r = 0; r < s->function->register_count; ++r)
        if (rbc_register_kind(s->function, r) == XR_RBC_CALL_WINDOW &&
            s->state[r] == RBC_TASK_BORROWED && s->origin[r] == owner + 1)
            s->state[r] = RBC_EMPTY;
}

/* A call window retains its source register as origin. An owned source
 * records the producing worker's error, while a borrowed source keeps the
 * formal's register identity and reads its error from the receiving code. */
static bool rbc_task_error_matches(const RbcStringAdmission *s, uint32_t slot, uint32_t expected) {
    if (rbc_register_kind(s->function, slot) == XR_RBC_CALL_WINDOW) {
        if (s->state[slot] != RBC_TASK_BORROWED || !s->origin[slot]) return false;
        slot = s->origin[slot] - 1;
        if (slot >= s->function->register_count) return false;
    }
    if (!xr_rbc_task_handle(rbc_register_kind(s->function, slot))) return false;
    if (s->state[slot] == RBC_TASK_OWNED) return s->origin[slot] == expected;
    if (s->state[slot] != RBC_TASK_BORROWED || slot >= s->function->parameter_count ||
        s->origin[slot] != slot + 1) return false;
    const XrRbcValueCode *code = xr_rbc_module_value_code(s->module,
        (uint32_t)(s->function - s->module->functions));
    return rbc_task_formal_error_at(code, slot) == expected;
}

#include "xrbc_array_transfer.inc.c"
static bool rbc_strings_call(RbcStringAdmission *s, XrRbcOperands v);
static bool rbc_string_step(RbcStringAdmission *s, XrRbcOperands v);
#include "xrbc_aggregate_transfer.inc.c"
static bool rbc_strings_value(RbcStringAdmission *s, XrRbcOperands v) {
    uint8_t *state = s->state;
    if (v.op != XR_RBC_MOV) return false;
        if (rbc_held_state(state[v.b])) {
            if (rbc_register_kind(s->function, v.a) != XR_RBC_BITS || !rbc_bits_destination(s, v.a)) return false;
            state[v.a] = state[v.b];
            return true;
        }
        if (state[v.b] == RBC_CAPTURED_CELL) {
            XrRbcRegisterKind kind = rbc_register_kind(s->function, v.a);
            if (kind != rbc_register_kind(s->function, v.b)) return false;
            state[v.a] = RBC_CAPTURED_CELL;
            s->origin[v.a] = s->origin[v.b];
            uint32_t *scopes = rbc_scope_state(s);
            if (scopes) scopes[v.a + 1] = scopes[v.b + 1];
            return true;
        }
        if (rbc_register_kind(s->function, v.a) == XR_RBC_I64_BINDING && state[v.b] == RBC_BITS) {
            state[v.a] = RBC_BITS;
            s->origin[v.a] = 0;
            return true;
        }
        if (rbc_function_state(state[v.b])) {
            XrRbcRegisterKind kind = rbc_register_kind(s->function, v.a);
            if ((kind != XR_RBC_CALL_WINDOW && (kind != XR_RBC_FUNCTION ||
                    !rbc_callable_accepts(s->module, s->function->register_callables[v.a], s->origin[v.b]))) ||
                state[v.a] == RBC_STRING_OWNED || state[v.a] == RBC_CELL_OWNED) return false;
            state[v.a] = state[v.b];
            uint32_t *scopes = rbc_scope_state(s);
            if (scopes) scopes[v.a + 1] = scopes[v.b + 1];
            rbc_environment_register_define(s, v.a, rbc_environment_register(s, v.b));
            s->origin[v.a] = kind == XR_RBC_FUNCTION ? s->function->register_callables[v.a] : s->origin[v.b];
            return true;
        }
        if (state[v.b] == RBC_VIEW_FRAME || state[v.b] == RBC_VIEW_CELL || state[v.b] == RBC_VIEW_SLICE) {
            XrRbcRegisterKind kind = rbc_register_kind(s->function, v.a);
            XrRbcRegisterKind source = state[v.b] == RBC_VIEW_FRAME ? XR_RBC_VIEW_FRAME :
                state[v.b] == RBC_VIEW_CELL ? XR_RBC_VIEW_CELL : XR_RBC_SLICE_I64;
            if ((kind != source && kind != XR_RBC_CALL_WINDOW) ||
                state[v.a] == RBC_STRING_OWNED || state[v.a] == RBC_CELL_OWNED) return false;
            state[v.a] = state[v.b]; s->origin[v.a] = s->origin[v.b];
            return true;
        }

        if (rbc_task_state(state[v.b])) {
            if (rbc_register_kind(s->function, v.a) != XR_RBC_CALL_WINDOW || !rbc_bits_destination(s, v.a)) return false;
            state[v.a] = RBC_TASK_BORROWED;
            s->origin[v.a] = v.b + 1;
            return true;
        }
        if (state[v.b] == RBC_STATE_BORROWED || state[v.b] == RBC_STATE_REFERENCE) {
            XrRbcRegisterKind kind = rbc_register_kind(s->function, v.a);
            if (state[v.a] == RBC_STRING_OWNED || state[v.a] == RBC_CELL_OWNED) return false;
            if (state[v.b] == RBC_STATE_REFERENCE ? kind != XR_RBC_STATE_REF :
                (kind != XR_RBC_STATE && kind != XR_RBC_CALL_WINDOW)) return false;
            state[v.a] = state[v.b]; s->origin[v.a] = s->origin[v.b];
            return true;
        }
        if (rbc_register_kind(s->function, v.b) == XR_RBC_BOXED || rbc_register_kind(s->function, v.b) == XR_RBC_MAP_STRING_I64 || rbc_array_kind(rbc_register_kind(s->function, v.b))) {
            if (!rbc_string_state(state[v.b]) || rbc_register_kind(s->function, v.a) != XR_RBC_CALL_WINDOW ||
                !rbc_bits_destination(s, v.a)) return false;
            state[v.a] = RBC_STRING_BORROWED; s->origin[v.a] = v.b + 1;
        } else if (rbc_string_source(s, v.b)) {
            if (rbc_register_kind(s->function, v.a) != XR_RBC_CALL_WINDOW ||
                !rbc_bits_destination(s, v.a)) return false;
            state[v.a] = RBC_STRING_BORROWED;
            s->origin[v.a] = v.b + 1;
        } else if (rbc_cell_state(state[v.b])) {
            XrRbcRegisterKind kind = rbc_register_kind(s->function, v.a);
            if ((kind != XR_RBC_CALL_WINDOW && kind != rbc_register_kind(s->function, v.b)) ||
                state[v.a] == RBC_CELL_OWNED) return false;
            state[v.a] = RBC_CELL_BORROWED;
            s->origin[v.a] = s->origin[v.b];
        } else {
            if (state[v.b] != RBC_BITS || !rbc_bits_destination(s, v.a)) return false;
            state[v.a] = RBC_BITS;
        }
        return true;
}
static bool rbc_strings_cell(RbcStringAdmission *s, XrRbcOperands v) {
    const XrRbcFunction *f = s->function;
    uint8_t *state = s->state;
    if (v.op == XR_RBC_CELL_NEW) {
        uint32_t index = (uint32_t)v.immediate;
        if (rbc_register_kind(f, v.a) == XR_RBC_I64_BINDING) {
            if (state[v.a] != RBC_BITS ||
                !f->cell_kinds || f->cell_kinds[index] != XR_RBC_BITS) return false;
            state[v.a] = RBC_CELL_BORROWED;
            s->origin[v.a] = index + 1;
            return true;
        }
        if (state[v.a] != RBC_BITS || !rbc_bits_destination(s, v.a) ||
            (f->cell_kinds && f->cell_kinds[index] != XR_RBC_BITS)) return false;
        return true;
    }

    uint32_t cell = v.op == XR_RBC_CELL_READ ? v.b : v.a;
    if (rbc_register_kind(f, cell) == XR_RBC_I64_BINDING) {
        if (state[cell] != RBC_CELL_BORROWED) return false;
        if (v.op == XR_RBC_CELL_READ) {
            if (!rbc_bits_destination(s, v.a)) return false;
            state[v.a] = RBC_BITS;
        } else if (state[v.b] != RBC_BITS) return false;
        return true;
    }

    if (state[cell] != RBC_BITS) return false;
    if (v.op == XR_RBC_CELL_READ) {
        if (!rbc_bits_destination(s, v.a)) return false;
        state[v.a] = RBC_BITS;
    } else if (state[v.b] != RBC_BITS) return false;
    return true;
}
#include "xrbc_state_transfer.inc.c"
static bool rbc_string_exit(const RbcStringAdmission *);
static uint32_t rbc_pipe_cleanup_source(const XrRbcModule *, const XrRbcFunction *,
    const XrRbcValueCode *, bool references[2]);

/* Scalar and typed calls share the executable Pipe cleanup proof. */
static bool rbc_scope_pipe_call(RbcStringAdmission *s, const XrRbcFunction *target,
    const XrRbcValueCode *code) {
    if (s->scope_pipe_failure == RBC_SCOPE_PIPE_CLEAR) return true;
    if (s->scope_pipe_failure != RBC_SCOPE_PIPE_CAPTURED &&
        s->scope_pipe_failure != RBC_SCOPE_PIPE_FIRST_CLOSED) return false;
    bool references[2];
    if (!target || !rbc_pipe_cleanup_source(s->module,target,code,references)) return false;
    s->scope_pipe_failure = s->scope_pipe_failure == RBC_SCOPE_PIPE_CAPTURED ?
        RBC_SCOPE_PIPE_FIRST_CLOSED : RBC_SCOPE_PIPE_BOTH_CLOSED;
    return true;
}

#include "xrbc_value_transfer.inc.c"

static bool rbc_strings_call(RbcStringAdmission *s, XrRbcOperands v) {
    const XrRbcFunction *f = s->function;
    if ((f->register_kinds && rbc_register_kind(f, v.a) != XR_RBC_CALL_WINDOW) ||
        s->state[v.a] == RBC_STRING_OWNED || s->state[v.a] == RBC_CELL_OWNED) return false;
    if (v.op == XR_RBC_CALLN) {
        if (s->scope_pipe_failure != RBC_SCOPE_PIPE_CLEAR) return false;
        XrRbcNativeShape shape = xr_rbc_native_shape(s->module->natives[v.immediate]);
        if (!shape.window_inputs || (shape.requires_typed_window &&
            s->state[v.a] != RBC_EMPTY && s->state[v.a] != RBC_BITS)) return false;
        for (uint32_t p = 1; p <= shape.window_inputs; ++p) {
            if (s->state[v.a + p] != RBC_BITS) return false;
            if (f->register_kinds) s->state[v.a + p] = RBC_EMPTY;
        }
        s->state[v.a] = RBC_BITS;
        s->origin[v.a] = 0;
        return true;
    }
    const XrRbcFunction *callee = &s->module->functions[v.immediate];
    const XrRbcValueCode *receiving=xr_rbc_module_value_code(s->module,v.immediate);
    if (!rbc_scope_pipe_call(s,callee,receiving)) return false;
    for (uint32_t p=0;receiving && receiving->parameters && p<receiving->parameter_count;++p)
        if (rbc_value_i64_ref(s->module,receiving,receiving->parameters[p])) return false;
    bool split = rbc_callable_split_formals(s->module, callee);
    uint32_t cursor = 0;
    for (uint32_t p = 0; p < callee->parameter_count; ++p) {
        uint32_t formal = split ? rbc_next_register_formal(receiving, &cursor) : p;
        if (formal == UINT32_MAX) return false;
        XrRbcRegisterKind kind = rbc_register_kind(callee, p);
        if (kind == XR_RBC_FUNCTION) {
            if (!rbc_function_state(s->state[v.a + 1 + p]) ||
                (rbc_callable_parameter_owned(s->module, callee, formal) && s->state[v.a + 1 + p] != RBC_FUNCTION_OWNED) ||
                !rbc_callable_accepts(s->module, callee->register_callables[p], s->origin[v.a + 1 + p])) return false;
            continue;
        }

        if (!f->register_kinds && kind==XR_RBC_BITS) {
            if (s->state[v.a+1+p]!=RBC_BITS) return false;
            continue;
        }
        if (rbc_register_kind(f, v.a + 1 + p) != XR_RBC_CALL_WINDOW ||
            !rbc_call_parameter_matches(s, v.a + 1 + p, kind)) return false;
        if (xr_rbc_task_handle(kind) &&
            !rbc_task_error_matches(s, v.a + 1 + p, rbc_task_formal_error_at(receiving, p))) return false;
    }
    for (uint32_t p = 0; p < callee->parameter_count; ++p)
        s->state[v.a + 1 + p] = f->register_kinds ? RBC_EMPTY : RBC_BITS;
    s->state[v.a] = callee->result_kind == XR_RBC_FUNCTION ? RBC_FUNCTION_OWNED :
        callee->result_kind == XR_RBC_SLICE_I64 ? RBC_VIEW_SLICE :
        rbc_managed_kind(callee->result_kind) ? RBC_STRING_OWNED : RBC_BITS;
    s->origin[v.a] = callee->result_kind == XR_RBC_FUNCTION ? s->module->callable_results[v.immediate] :
        (s->state[v.a] == RBC_BITS ? 0 : callee->result_kind);
    if (callee->result_kind == XR_RBC_FUNCTION) {
        rbc_scope_define(s, v.a, rbc_scope_current(s));
        rbc_environment_register_define(s, v.a, 0);
    }
    return true;
}
static bool rbc_group_live(const RbcStringAdmission *s) {
    for (uint32_t r = 0; r < s->function->register_count; ++r)
        if (s->state[r] == RBC_GROUP_OWNED || s->state[r] == RBC_GROUP_DRAINED ||
            s->state[r] == RBC_GROUP_WATCHED || rbc_scope_observed_mask(s->state[r])) return true;
    return false;
}
static bool rbc_string_exit(const RbcStringAdmission *s) {
    if (rbc_scope_current(s) || s->scope_pipe_failure != RBC_SCOPE_PIPE_CLEAR) return false;
    for (uint32_t r = 0; r < s->function->register_count; ++r)
        if (s->state[r] == RBC_TASK_OWNED || s->state[r] == RBC_TASK_TRACKED ||
            s->state[r] == RBC_STRING_OWNED || s->state[r] == RBC_CELL_OWNED ||
            s->state[r] == RBC_VIEW_FRAME || s->state[r] == RBC_VIEW_CELL ||
            s->state[r] == RBC_VIEW_SLICE || s->state[r] == RBC_VIEW_RETURNED) return false;
    return true;
}

static bool rbc_string_step(RbcStringAdmission *s, XrRbcOperands v) {
    const XrRbcFunction *f = s->function;
    if (v.op == XR_RBC_SPILL_ARG) {
        if ((uint64_t)v.immediate != s->outgoing || s->state[v.a] != RBC_BITS) return false;
        ++s->outgoing;
        return true;
    }
    if (v.op == XR_RBC_CALL) {
        if (s->outgoing != s->module->functions[v.immediate].spill_parameter_count) return false;
        s->outgoing = 0;
    } else if (s->outgoing && v.op != XR_RBC_MOV && v.op != XR_RBC_LOADK && v.op != XR_RBC_LOADI) {
        return false;
    }
        switch (v.op) {
        case XR_RBC_STRING_LITERAL_MAP_READ:
        case XR_RBC_STRING_LITERAL_BORROW:
        case XR_RBC_MAP_READ:
        case XR_RBC_MAP_EDIT:
        case XR_RBC_OWNER_DROP:
        case XR_RBC_OWNER_COPY:
        case XR_RBC_OWNER_EDGE:
        case XR_RBC_OWNER_ARRAY_GET:
        case XR_RBC_OWNER_MAP_INDEX:
        case XR_RBC_OWNER_ARRAY_HOLD:
        case XR_RBC_OWNER_ARRAY_UNHOLD:
        case XR_RBC_OWNER_ADOPT:
        case XR_RBC_OWNER_STRING_APPEND:
        case XR_RBC_OWNER_ARRAY_LEN:
        case XR_RBC_OWNER_CELL_READ:
        case XR_RBC_OWNER_STRING_EQUAL:
        case XR_RBC_OWNER_STRING_LENGTH:
        case XR_RBC_OWNER_BINDING_MOVE:
        case XR_RBC_OWNER_CALL:
        case XR_RBC_OWNER_RETURN:
        case XR_RBC_VALUE_ACCESS: return rbc_value_transfer(s, (uint32_t)v.immediate);
        case XR_RBC_AGGREGATE_ACCESS: return rbc_aggregate_transfer(s, (uint32_t)v.immediate);
        case XR_RBC_MODULE_BEGIN: case XR_RBC_MODULE_READY:
        case XR_RBC_STATE_CONSTRUCT: case XR_RBC_STATE_PUBLISH:
        case XR_RBC_STATE_INITIALIZE: case XR_RBC_STATE_REFERENCE:
        case XR_RBC_STATE_READ: case XR_RBC_STATE_WRITE:
            return rbc_state_transfer(s, v);
        case XR_RBC_MOV: if (!rbc_strings_value(s, v)) return false;
            break;
        case XR_RBC_CELL_NEW: case XR_RBC_CELL_READ: case XR_RBC_CELL_WRITE:
        if (!rbc_strings_cell(s, v)) return false;
            break;
        case XR_RBC_SCOPE_BEGIN:
            if (s->state[v.a] != RBC_EMPTY || rbc_group_live(s)) return false;
            s->state[v.a] = RBC_GROUP_OWNED;
            break;
        case XR_RBC_SCOPE_MEMBER:
            if ((s->state[v.a] != RBC_GROUP_OWNED && !rbc_scope_observed_mask(s->state[v.a])) ||
                s->state[v.b] != RBC_TASK_OWNED) return false;
            break;
        case XR_RBC_SCOPE_WATCH_UNIT:
            if (s->state[v.a] != RBC_GROUP_OWNED || s->state[v.b] != RBC_TASK_OWNED) return false;
            s->state[v.a] = RBC_GROUP_WATCHED;
            s->state[v.b] = RBC_EMPTY;
            break;
        case XR_RBC_SCOPE_WATCH_RESULT: {
            uint32_t mask = rbc_scope_observed_mask(s->state[v.a]), slot = 1u << v.c;
            bool scalar = rbc_register_kind(s->function,v.b) == XR_RBC_TASK_I64;
            if ((mask && (s->state[v.a] >= RBC_GROUP_I64_FIRST) != scalar) || (!mask && s->state[v.a] != RBC_GROUP_OWNED) || (mask & slot) ||
                s->state[v.b] != RBC_TASK_OWNED) return false;
            s->state[v.a] = rbc_scope_observed_state(mask | slot,scalar);
            s->state[v.b] = RBC_EMPTY;
            break;
        }
        case XR_RBC_SCOPE_AWAIT_UNIT:
            if (s->state[v.a] != RBC_GROUP_WATCHED || !rbc_bits_destination(s,v.b)) return false;
            s->state[v.a] = RBC_GROUP_OWNED;
            s->state[v.b] = RBC_BITS;
            break;
        case XR_RBC_SCOPE_OPEN_FAILED: case XR_RBC_SCOPE_SUBMIT_FAILED: case XR_RBC_SCOPE_OPEN_STATUS:
            if ((s->state[v.a] != RBC_GROUP_OWNED &&
                !(v.op == XR_RBC_SCOPE_SUBMIT_FAILED &&
                    (s->state[v.a] == RBC_GROUP_WATCHED || rbc_scope_observed_mask(s->state[v.a])))) ||
                !rbc_bits_destination(s,v.b)) return false;
            s->state[v.b] = RBC_BITS;
            if (v.op == XR_RBC_SCOPE_OPEN_STATUS) s->origin[v.b] = v.a + 1;
            break;
        case XR_RBC_SCOPE_RAISE_OPEN:
            if (s->state[v.a] != RBC_GROUP_OWNED || s->state[v.b] != RBC_BITS) return false;
            s->state[v.a] = RBC_EMPTY;
            return rbc_string_exit(s);
        case XR_RBC_SCOPE_CAPTURE_OPEN:
            if (s->scope_pipe_failure != RBC_SCOPE_PIPE_CLEAR || s->state[v.a] != RBC_GROUP_OWNED ||
                s->state[v.b] != RBC_BITS || s->origin[v.b] != v.a + 1) return false;
            s->state[v.a] = RBC_EMPTY;
            s->scope_pipe_failure = RBC_SCOPE_PIPE_CAPTURED;
            break;
        case XR_RBC_SCOPE_JOIN:
        case XR_RBC_SCOPE_JOIN_ERROR:
            if (s->state[v.a] != RBC_GROUP_OWNED) return false;
            s->state[v.a] = RBC_EMPTY;
            if (v.op == XR_RBC_SCOPE_JOIN_ERROR) {
                if (!rbc_bits_destination(s,v.b)) return false;
                s->state[v.b] = RBC_BITS;
            }
            break;
        case XR_RBC_SCOPE_DRAIN_SLEEP:
        case XR_RBC_SCOPE_DRAIN_SUBMIT:
        case XR_RBC_SCOPE_DRAIN_PENDING:
        case XR_RBC_SCOPE_JOIN_CHECK:
            if (s->state[v.a] != RBC_GROUP_OWNED &&
                !((v.op == XR_RBC_SCOPE_DRAIN_SUBMIT || v.op == XR_RBC_SCOPE_DRAIN_PENDING) &&
                    (s->state[v.a] == RBC_GROUP_WATCHED || rbc_scope_observed_mask(s->state[v.a])))) return false;
            if (v.op == XR_RBC_SCOPE_DRAIN_PENDING) {
                if (s->scope_pipe_failure != RBC_SCOPE_PIPE_PROCESS) return false;
                s->scope_pipe_failure = RBC_SCOPE_PIPE_CLEAR;
            }
            s->state[v.a] = RBC_GROUP_DRAINED;
            if (v.op == XR_RBC_SCOPE_JOIN_CHECK) {
                if (!rbc_bits_destination(s,v.b)) return false;
                s->state[v.b] = RBC_BITS;
            }
            break;
        case XR_RBC_SCOPE_FINISH_OK:
            if (s->state[v.a] != RBC_GROUP_DRAINED) return false;
            s->state[v.a] = RBC_EMPTY;
            break;
        case XR_RBC_SCOPE_RAISE_DRAINED:
            if (s->state[v.a] != RBC_GROUP_DRAINED) return false;
            s->state[v.a] = RBC_EMPTY;
            return rbc_string_exit(s);
        case XR_RBC_SCOPE_CAPTURE_DRAINED:
            if (s->scope_pipe_failure != RBC_SCOPE_PIPE_CLEAR || s->state[v.a] != RBC_GROUP_DRAINED) return false;
            s->state[v.a] = RBC_EMPTY;
            s->scope_pipe_failure = RBC_SCOPE_PIPE_CAPTURED;
            break;
        case XR_RBC_SCOPE_PROPAGATE_PENDING:
            if (s->scope_pipe_failure != RBC_SCOPE_PIPE_BOTH_CLOSED) return false;
            s->scope_pipe_failure = RBC_SCOPE_PIPE_CLEAR;
            return rbc_string_exit(s);
        case XR_RBC_TASK_SPAWN: case XR_RBC_TASK_SPAWN_MAIN:
        case XR_RBC_TASK_SPAWN_BACKGROUND: case XR_RBC_TASK_SPAWN_MAIN_BACKGROUND:
        case XR_RBC_TASK_SPAWN_PINNED: case XR_RBC_TASK_SPAWN_PINNED_BACKGROUND: {
            if (s->state[v.a] != RBC_EMPTY) return false;
            const XrRbcFunction *worker = &s->module->functions[v.immediate];
            for (uint32_t r = f->register_count - rbc_worker_arguments(worker); r < f->register_count; ++r) {
                if (s->state[r] != RBC_BITS) return false;
                s->state[r] = RBC_EMPTY;
            }
            s->state[v.a] = RBC_TASK_OWNED;
            break;
        }
        case XR_RBC_TASK_YIELD:
            if (rbc_group_live(s)) return false;
            for (uint32_t r = 0; r < f->register_count; ++r)
                if (s->state[r] == RBC_TASK_OWNED || s->state[r] == RBC_TASK_TRACKED) return false;
            break;
        case XR_RBC_SLEEP:
            if (!v.b && s->state[v.a] != RBC_BITS) return false;
            break;
        case XR_RBC_TASK_TRACK:
            if (s->state[v.a] != RBC_TASK_OWNED || s->origin[v.a] || rbc_group_live(s)) return false;
            for (uint32_t r = 0; r < f->register_count; ++r)
                if ((r != v.a && s->state[r] == RBC_TASK_OWNED) ||
                    (s->state[r] == RBC_TASK_TRACKED && s->origin[r] == v.b + 1)) return false;
            s->state[v.a] = RBC_TASK_TRACKED;
            rbc_task_forget_borrows(s, v.a);
            s->origin[v.a] = v.b + 1;
            ++s->tracked_tasks;
            break;
        case XR_RBC_TASK_AWAIT: {
            bool owned = xr_rbc_consuming_await(v.c);
            bool result = !v.c || v.c == XR_RBC_AWAIT_OWNED_I64;
            if (result && !rbc_bits_destination(s,v.a)) return false;
            if (owned) {
                if (s->state[v.b] != RBC_TASK_TRACKED || !s->origin[v.b] ||
                    s->origin[v.b] > XRT_TASK_LOCAL_OWNER_MAX || rbc_group_live(s)) return false;
                s->state[v.b] = RBC_EMPTY;
                s->origin[v.b] = 0;
                --s->tracked_tasks;
            } else if (!rbc_task_state(s->state[v.b])) return false;
            if (result) s->state[v.a] = RBC_BITS;
            break;
        }
        case XR_RBC_THREAD_JOIN:
            if (!rbc_task_state(s->state[v.b]) || (!v.c && !rbc_bits_destination(s,v.a))) return false;
            if (!v.c) s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_THREAD_DONE:
            if (!rbc_task_state(s->state[v.b]) || !rbc_bits_destination(s,v.a)) return false;
            s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_TASK_TIMEOUT_UNIT:
            if (!rbc_task_state(s->state[v.b]) || s->state[v.c] != RBC_BITS || !rbc_bits_destination(s,v.a)) return false;
            s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_TASK_AWAIT_DISCARD_GUARD: case XR_RBC_TASK_GUARDED_I64:
            if (!rbc_task_state(s->state[v.b]) || !rbc_bits_destination(s,v.a)) return false;
            s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_TASK_AWAIT_RAISE:
            if (s->state[v.a] != RBC_TASK_OWNED) return false;
            s->state[v.a] = RBC_EMPTY;
            return rbc_string_exit(s);
        case XR_RBC_TASK_AWAIT_RAISE_BORROWED:
            if (s->state[v.a] != RBC_TASK_BORROWED) return false;
            return rbc_string_exit(s);
        case XR_RBC_SLEEP_GUARD:
            if ((!v.c && s->state[v.b] != RBC_BITS) || !rbc_bits_destination(s,v.a)) return false;
            s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_TASK_BEGIN_CANCEL_UNWIND: case XR_RBC_TEST_BEGIN_DEADLINE_UNWIND: case XR_RBC_TASK_IS_MAIN:
        case XR_RBC_CONTEXT_CAPTURE:
            if (!rbc_bits_destination(s,v.a)) return false;
            s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_SLEEP_RAISE: case XR_RBC_CHANNEL_SEND_RAISE: case XR_RBC_TASK_RAISE_CANCEL:
        case XR_RBC_TEST_RAISE_DEADLINE: return rbc_string_exit(s);
        case XR_RBC_TASK_CHECK_CANCELLED: case XR_RBC_TASK_MASK_CLEANUP: case XR_RBC_TASK_RESTORE_CLEANUP:
        case XR_RBC_REPLACED_ERROR_LEAVE: break;
        case XR_RBC_CANCEL_CLEAR: case XR_RBC_UNWIND_END:
            break;
        case XR_RBC_FAIL_STATUS:
            if (!rbc_bits_destination(s,v.a)) return false;
            s->state[v.a] = RBC_BITS;
            break;
        case XR_RBC_FAIL_RETURN:
            return rbc_string_exit(s);
        case XR_RBC_TASK_CANCEL:
            if (!rbc_task_state(s->state[v.a])) return false;
            break;
        case XR_RBC_TASK_RELEASE: case XR_RBC_TASK_UNWIND_RELEASE:
            if (s->state[v.a] != RBC_TASK_OWNED) return false;
            s->state[v.a] = RBC_EMPTY;
            s->origin[v.a] = 0;
            rbc_task_forget_borrows(s, v.a);
            break;
        case XR_RBC_CALL: case XR_RBC_CALLN:
            if (!rbc_strings_call(s, v)) return false;
            break;
        case XR_RBC_PACKAGE_CALL_I64:
            if (s->state[v.a] != RBC_BITS) return false;
            break;
        case XR_RBC_RET: case XR_RBC_RET0:
            if (f->result_kind == XR_RBC_FUNCTION) {
                uint32_t result = s->module->callable_results[f - s->module->functions];
                if (v.op != XR_RBC_RET || s->state[v.a] != RBC_FUNCTION_OWNED ||
                    !rbc_callable_accepts(s->module, result, s->origin[v.a])) return false;
            } else if (rbc_managed_kind(f->result_kind)) {
                if (v.op != XR_RBC_RET || s->state[v.a] != RBC_STRING_OWNED ||
                    rbc_register_kind(f, v.a) != f->result_kind) return false;
                s->state[v.a] = RBC_EMPTY;
            } else if (f->result_kind == XR_RBC_SLICE_I64) {
                if (v.op != XR_RBC_RET || s->state[v.a] != RBC_VIEW_RETURNED ||
                    rbc_register_kind(f, v.a) != XR_RBC_SLICE_I64) return false;
                s->state[v.a] = RBC_EMPTY;
            } else if (v.op == XR_RBC_RET && s->state[v.a] != RBC_BITS) return false;
            return rbc_string_exit(s);
        case XR_RBC_ARITHMETIC_PANIC:
            return rbc_string_exit(s);
        case XR_RBC_LOADK: case XR_RBC_LOADI:
            if (!rbc_bits_destination(s, v.a)) return false;
            s->state[v.a] = RBC_BITS; break;
        case XR_RBC_PRINT: {
            const uint64_t *shape = s->function->constants + v.immediate;
            for (uint64_t n = 1; n <= shape[0]; ++n)
                if (s->state[xr_rbc_print_register(shape[n])] != RBC_BITS) return false;
            break;
        }
        case XR_RBC_MAP_MEMO:
            if (s->state[v.a] != RBC_BITS || s->state[v.a + 1u] != RBC_BITS || !rbc_bits_destination(s, v.b))
                return false;
            s->state[v.b] = RBC_BITS; break;
        case XR_RBC_MAP_MEMO_KEEP:
            if (s->state[v.b] != RBC_BITS || !rbc_bits_destination(s, v.a) || !rbc_bits_destination(s, v.a + 1u))
                return false;
            s->state[v.a] = s->state[v.a + 1u] = RBC_BITS; break;
        case XR_RBC_NEG: case XR_RBC_FNEG: case XR_RBC_F32_NEG:
        case XR_RBC_ADDI: case XR_RBC_SUBI: case XR_RBC_MULI: case XR_RBC_REMI:
        case XR_RBC_FLEK: case XR_RBC_ZEXT: case XR_RBC_SEXT:
            if (s->state[v.b] != RBC_BITS || !rbc_bits_destination(s, v.a)) return false;
            s->state[v.a] = RBC_BITS; break;
        case XR_RBC_F32_TO_F64: case XR_RBC_ITOF: case XR_RBC_FTOI: case XR_RBC_RUNE_FROM_I64:
        case XR_RBC_I64_TO_F32: case XR_RBC_U64_TO_F32: case XR_RBC_U64_TO_F64:
        case XR_RBC_F64_TO_F32:
        case XR_RBC_RUNE_IS_LETTER:
        case XR_RBC_RUNE_IS_NUMBER:
        case XR_RBC_RUNE_IS_ALPHANUMERIC:
        case XR_RBC_RUNE_IS_WHITESPACE:
            if (rbc_register_kind(s->function, v.a) != XR_RBC_BITS ||
                rbc_register_kind(s->function, v.b) != XR_RBC_BITS ||
                s->state[v.b] != RBC_BITS || !rbc_bits_destination(s, v.a)) return false;
            s->state[v.a] = RBC_BITS; break;
        case XR_RBC_ADD: case XR_RBC_SUB: case XR_RBC_MUL: case XR_RBC_DIV: case XR_RBC_REM:
        case XR_RBC_FADD: case XR_RBC_FSUB: case XR_RBC_FMUL: case XR_RBC_FDIV:
        case XR_RBC_F32_ADD: case XR_RBC_F32_SUB: case XR_RBC_F32_MUL: case XR_RBC_F32_DIV:
        case XR_RBC_F32_EQ: case XR_RBC_F32_NE: case XR_RBC_F32_LT: case XR_RBC_F32_LE:
        case XR_RBC_FEQ: case XR_RBC_FNE: case XR_RBC_FLT: case XR_RBC_FLE: case XR_RBC_FGT: case XR_RBC_FGE:
        case XR_RBC_AND: case XR_RBC_OR: case XR_RBC_XOR: case XR_RBC_SHL: case XR_RBC_SHR: case XR_RBC_USHR:
            if (s->state[v.b] != RBC_BITS || s->state[v.c] != RBC_BITS || !rbc_bits_destination(s, v.a)) return false;
            s->state[v.a] = RBC_BITS; break;
        case XR_RBC_ARRAY_HELD_GET: case XR_RBC_ARRAY_HELD_GET_U8:
            if (s->state[v.b] != (v.op == XR_RBC_ARRAY_HELD_GET ? RBC_HELD_WIDE : RBC_HELD_BYTE) ||
                s->state[v.c] != RBC_BITS || v.a == v.b || !rbc_bits_destination(s, v.a)) return false;
            s->state[v.a] = RBC_BITS; break;
        case XR_RBC_ARRAY_HELD_SET: case XR_RBC_ARRAY_HELD_SET_U8:
            if (s->state[v.a] != (v.op == XR_RBC_ARRAY_HELD_SET ? RBC_HELD_WIDE : RBC_HELD_BYTE) ||
                s->state[v.b] != RBC_BITS || s->state[v.c] != RBC_BITS) return false;
            break;
        case XR_RBC_ARRAY_HELD_PUSH: case XR_RBC_ARRAY_HELD_PUSH_U8:
            if (s->state[v.a] != (v.op == XR_RBC_ARRAY_HELD_PUSH ? RBC_HELD_WIDE : RBC_HELD_BYTE) ||
                s->state[v.b] != RBC_BITS) return false;
            break;
        case XR_RBC_ARRAY_HELD_LEN:
            if (!rbc_held_state(s->state[v.b]) || v.a == v.b || !rbc_bits_destination(s, v.a)) return false;
            s->state[v.a] = RBC_BITS; break;
        default: return false;
        }
    return true;
}
static void rbc_string_state_copy(RbcStringAdmission *to, const RbcStringAdmission *from) {
    RbcSpillState *spills = to->spills;
    uint8_t *aggregates = to->aggregates;
    *to = *from;
    to->spills = spills;
    to->aggregates = aggregates;
    if (from->function->spill_count)
        memcpy(to->spills,from->spills,(size_t)from->function->spill_count * sizeof(*from->spills));
    size_t homes = rbc_flow_state_bytes(from->module, from->function);
    if (homes) memcpy(to->aggregates, from->aggregates, homes);
}
static bool rbc_string_merge(RbcStringAdmission *to, const RbcStringAdmission *from,
    bool *seen, bool *changed) {
    if (!*seen) {
        rbc_string_state_copy(to,from);
        *seen = *changed = true;
        return true;
    }
    if (to->tracked_tasks != from->tracked_tasks || to->scope_pipe_failure != from->scope_pipe_failure) return false;
    uint32_t *to_scopes = rbc_scope_state(to), *from_scopes = rbc_scope_state(from);
    if (to_scopes && to_scopes[0] != from_scopes[0]) return false;
    RbcFunctionFlow *to_functions=rbc_function_liveness(to),*from_functions=rbc_function_liveness(from);
    const XrRbcValueCode *typed=xr_rbc_module_value_code(from->module,(uint32_t)(from->function-from->module->functions));
    for (uint32_t v=1;to_functions && v<=typed->value_count;++v) {
        RbcFunctionFlow a=to_functions[v],b=from_functions[v],merged={0};
        if (a.storage && b.storage) {
            merged.storage=a.storage>b.storage ? a.storage : b.storage;
            merged.worker_function = a.worker_function && b.worker_function;
            XrRbcFunctionScopes shape=rbc_function_scopes(from->module,from->function);
            if (rbc_scope_contains(shape,a.scope,b.scope)) merged.scope=b.scope;
            else if (rbc_scope_contains(shape,b.scope,a.scope)) merged.scope=a.scope;
            else return false;
        }
        if (merged.storage!=a.storage || merged.scope!=a.scope || merged.worker_function!=a.worker_function) { to_functions[v]=merged; *changed=true; }
        uint64_t mask = rbc_environment_value(to, v), joined = mask | rbc_environment_value(from, v);
        if (merged.storage && joined != mask) { rbc_environment_value_define(to, v, joined); *changed = true; }
    }
    for (size_t n = 0; n < from->function->aggregate_value_count; ++n) {
        uint8_t initialized = to->aggregates[n] & from->aggregates[n];
        if (initialized != to->aggregates[n]) { to->aggregates[n] = initialized; *changed = true; }
    }
    for (size_t n = from->function->aggregate_value_count;
        n < from->function->aggregate_value_count + from->function->environment_count; ++n) {
        uint8_t initialized = to->aggregates[n] | from->aggregates[n];
        if (initialized != to->aggregates[n]) { to->aggregates[n] = initialized; *changed = true; }
    }
    for (uint32_t r = 0; r < from->function->register_count; ++r) {
        /* Borrowed capabilities own no value to drop. A missing producer on
         * either path removes the guarantee until a fresh producer executes. */
        XrRbcRegisterKind kind = rbc_register_kind(from->function, r);
        if (kind == XR_RBC_I64_BINDING && to->state[r] == RBC_CELL_BORROWED &&
            from->state[r] == RBC_CELL_BORROWED) {
            if (to->origin[r] != from->origin[r] && to->origin[r] != UINT32_MAX) {
                /* Every scalar binding lives until its activation retires.
                 * A selected handle retains that exact kind across the join. */
                to->origin[r] = UINT32_MAX;
                *changed = true;
            }
            continue;
        }
        if (kind == XR_RBC_CALL_WINDOW && rbc_call_parameter_matches(to, r, XR_RBC_I64_BINDING) &&
            rbc_call_parameter_matches(from, r, XR_RBC_I64_BINDING)) {
            if (to->origin[r] != from->origin[r] && to->origin[r] != UINT32_MAX) {
                to->origin[r] = UINT32_MAX;
                *changed = true;
            }
            continue;
        }
        if ((((kind == XR_RBC_FUNCTION || kind == XR_RBC_CALL_WINDOW) &&
                rbc_function_state(to->state[r]) && rbc_function_state(from->state[r])) ||
             ((kind == XR_RBC_CAPTURED_CELL || kind == XR_RBC_CAPTURED_CELL_BORROW) &&
                to->state[r] == RBC_CAPTURED_CELL && from->state[r] == RBC_CAPTURED_CELL) ||
             ((kind == XR_RBC_MAP_STRING_I64_REF || kind == XR_RBC_CALL_WINDOW) &&
                to->state[r] == RBC_ARRAY_REF_CAPTURED && from->state[r] == RBC_ARRAY_REF_CAPTURED)) &&
            to->origin[r] == from->origin[r]) {
            if (to_scopes && to_scopes[r + 1] != from_scopes[r + 1]) {
                XrRbcFunctionScopes shape = rbc_function_scopes(from->module, from->function);
                if (rbc_scope_contains(shape, to_scopes[r + 1], from_scopes[r + 1])) {
                    to_scopes[r + 1] = from_scopes[r + 1];
                    *changed = true;
                } else if (!rbc_scope_contains(shape, from_scopes[r + 1], to_scopes[r + 1])) return false;
            }
            uint8_t joined = to->state[r] == from->state[r] ? to->state[r] : RBC_FUNCTION;
            if (to->state[r] != joined) { to->state[r] = joined; *changed = true; }
            uint64_t mask = rbc_environment_register(to, r), environments = mask | rbc_environment_register(from, r);
            if (rbc_function_state(joined) && environments != mask) {
                rbc_environment_register_define(to, r, environments);
                *changed = true;
            }
            continue;
        }
        if (kind == XR_RBC_FUNCTION || kind == XR_RBC_I64_BINDING || kind == XR_RBC_CAPTURED_CELL ||
            kind == XR_RBC_CAPTURED_CELL_BORROW || xr_rbc_view_kind(kind) || kind == XR_RBC_STATE ||
            kind == XR_RBC_STATE_REF || kind == XR_RBC_MAP_STRING_I64_REF || kind == XR_RBC_STRING_REF ||
            xr_rbc_array_ref_family(kind) < XR_RBC_ARRAY_FAMILY_COUNT) {
            if (to->state[r] != from->state[r] ||
                (kind != XR_RBC_STATE && to->origin[r] != from->origin[r])) {
                if (to->state[r] != RBC_EMPTY || to->origin[r]) {
                    to->state[r] = RBC_EMPTY;
                    to->origin[r] = 0;
                    *changed = true;
                }
            }
            continue;
        }
        /* A view present on only one path ends at the join. */
        if (rbc_held_state(to->state[r]) || rbc_held_state(from->state[r])) {
            if (to->state[r] != from->state[r] && to->state[r] != RBC_EMPTY) {
                to->state[r] = RBC_EMPTY;
                to->origin[r] = 0;
                *changed = true;
            }
            continue;
        }
        if (to->state[r] != from->state[r]) {
            if ((to->state[r] != RBC_BITS && to->state[r] != RBC_EMPTY) ||
                (from->state[r] != RBC_BITS && from->state[r] != RBC_EMPTY)) return false;
            if (to->state[r] != RBC_EMPTY) {
                to->state[r] = RBC_EMPTY;
                *changed = true;
            }
        }
        if (to->state[r] == RBC_BITS && to->origin[r] && to->origin[r] != from->origin[r]) {
            to->origin[r] = 0;
            *changed = true;
        }
        if ((to->state[r] == RBC_STRING_BORROWED || rbc_cell_state(to->state[r]) ||
             rbc_function_state(to->state[r]) || to->state[r] == RBC_STATE_REFERENCE ||
             (xr_rbc_task_kind(kind) && (rbc_task_state(to->state[r]) || to->state[r] == RBC_TASK_TRACKED))) &&
            to->origin[r] != from->origin[r]) return false;
    }
    for (uint32_t i=0; i<from->function->spill_count; ++i) {
        if (i >= from->function->reference_spill_count &&
            (to->spills[i].state == RBC_STATE_BORROWED ||
             to->spills[i].state == RBC_STATE_REFERENCE ||
             from->spills[i].state == RBC_STATE_BORROWED ||
             from->spills[i].state == RBC_STATE_REFERENCE)) {
            if (to->spills[i].state != from->spills[i].state ||
                to->spills[i].origin != from->spills[i].origin) {
                if (to->spills[i].state != RBC_EMPTY || to->spills[i].origin) {
                    to->spills[i] = (RbcSpillState){0, RBC_EMPTY};
                    *changed = true;
                }
            }
            continue;
        }
        if (to->spills[i].state==from->spills[i].state) {
            if (to->spills[i].state == RBC_STATE_REFERENCE &&
                to->spills[i].origin != from->spills[i].origin) return false;
            if (to->spills[i].state == RBC_BITS && to->spills[i].origin &&
                to->spills[i].origin != from->spills[i].origin) {
                to->spills[i].origin = 0;
                *changed = true;
            }
            continue;
        }
        if (i<from->function->reference_spill_count ||
            (to->spills[i].state!=RBC_BITS && to->spills[i].state!=RBC_EMPTY) ||
            (from->spills[i].state!=RBC_BITS && from->spills[i].state!=RBC_EMPTY)) return false;
        if (to->spills[i].state != RBC_EMPTY) {
            to->spills[i].state = RBC_EMPTY;
            *changed = true;
        }
    }
    return true;
}
static bool rbc_string_jump(const XrRbcFunction *f, size_t pc, size_t *target) {
    uint32_t bits = f->code[pc] >> 8;
    int32_t offset = bits <= XR_RBC_JUMP_MAX ? (int32_t)bits : (int32_t)bits - 16777216;
    size_t next = pc + 1;
    if (offset < 0) {
        if ((size_t)-offset > next) return false;
        *target = next - (size_t)-offset;
    } else {
        if ((size_t)offset >= f->code_count - next) return false;
        *target = next + (size_t)offset;
    }
    return true;
}
/* String and Array owners cross a backedge through the same exact IN-state
 * merge as every predecessor. The virtual entry cannot manufacture an owner,
 * and call-window borrows retire before transferring control. */
static bool rbc_string_backedge(const RbcStringAdmission *from) {
    for (uint32_t r = 0; r < from->function->register_count; ++r) {
        XrRbcRegisterKind kind = rbc_register_kind(from->function, r);
        uint8_t now = from->state[r];
        if (kind == XR_RBC_STRING_CELL || rbc_array_cell_kind(kind)) {
            if (now != RBC_EMPTY && (!rbc_cell_state(now) || !from->origin[r])) return false;
        } else if (rbc_managed_kind(kind)) {
            if (now != RBC_EMPTY && now != RBC_STRING_OWNED &&
                !(r < from->function->parameter_count && now == RBC_STRING_BORROWED)) return false;
        } else if (kind == XR_RBC_CALL_WINDOW) {
            if (now != RBC_EMPTY && now != RBC_BITS) return false;
        }
    }
    for (uint32_t i = 0; i < from->function->reference_spill_count; ++i)
        if (from->spills[i].state != RBC_EMPTY &&
            ((!rbc_managed_kind(rbc_reference_spill_kind(from->function,i))) ||
             from->spills[i].state != RBC_STRING_OWNED)) return false;
    return true;
}
static bool rbc_spill_transfer(RbcStringAdmission *s, XrRbcOperands v) {
    uint32_t index = (uint32_t)v.immediate;
    bool string = index < s->function->reference_spill_count;
    XrRbcRegisterKind kind = rbc_register_kind(s->function, v.a);
    uint8_t initialized = string ? RBC_STRING_OWNED : kind == XR_RBC_STATE ? RBC_STATE_BORROWED :
        kind == XR_RBC_STATE_REF ? RBC_STATE_REFERENCE : RBC_BITS;
    if (string ? kind != rbc_reference_spill_kind(s->function, index) :
        (kind != XR_RBC_BITS && kind != XR_RBC_STATE && kind != XR_RBC_STATE_REF)) return false;
    if (v.op == XR_RBC_SPILL) {
        if (s->state[v.a] != initialized ||
            (string && s->spills[index].state != RBC_EMPTY)) return false;
        s->spills[index] = (RbcSpillState){s->origin[v.a], initialized};
        s->state[v.a] = RBC_EMPTY;
        if (string) rbc_string_forget_borrows(s, v.a);
    } else {
        if (s->spills[index].state != initialized ||
            (string && s->state[v.a] != RBC_EMPTY)) return false;
        s->state[v.a] = initialized;
        s->origin[v.a] = s->spills[index].origin;
        if (string) s->spills[index].state = RBC_EMPTY;
    }
    return true;
}
static void rbc_string_graph_free(RbcStringGraph *g) {
    xr_free(g->value_edges);
    xr_free(g->aggregates);
    xr_free(g->spills);
    xr_free(g->incoming);
    xr_free(g->indices);
}

static XrRbcStatus rbc_string_graph_build(RbcStringGraph *g) {
    const XrRbcFunction *f = g->work.function;
    if (!f->code_count) return XR_RBC_INVALID;
    const XrRbcValueCode *values = rbc_value_code(g->work.module, f);
    size_t edge_capacity = 0;
    for (size_t n = 0; values && n < values->access_count; ++n)
        if (values->accesses[n].operation == XR_RBC_VALUE_EDGE && values->accesses[n].count > edge_capacity)
            edge_capacity = values->accesses[n].count;
    if (edge_capacity) {
        if (edge_capacity > SIZE_MAX / sizeof(*g->value_edges)) return XR_RBC_OUT_OF_MEMORY;
        g->value_edges = xr_malloc(edge_capacity * sizeof(*g->value_edges));
        if (!g->value_edges) return XR_RBC_OUT_OF_MEMORY;
        g->work.value_edges = g->value_edges;
        g->work.value_edge_capacity = edge_capacity;
    }
    if (f->code_count > SIZE_MAX / sizeof(uint32_t)) return XR_RBC_OUT_OF_MEMORY;
    g->indices = xr_malloc(f->code_count * sizeof(*g->indices));
    if (!g->indices) return XR_RBC_OUT_OF_MEMORY;
    for (size_t pc = 0; pc < f->code_count; ++pc) g->indices[pc] = UINT32_MAX;
    g->indices[0] = 0;
    for (size_t pc = 0; pc < f->code_count; ++pc) {
        XrRbcOp op = xr_rbc_word_op(f->code[pc]);
        if (op == XR_RBC_JMP) {
            size_t target;
            if (!rbc_string_jump(f, pc, &target)) return XR_RBC_INVALID;
            g->indices[target] = 0;
        } else if (xr_rbc_op_is_branch(op)) {
            if (pc + 2 >= f->code_count) return XR_RBC_INVALID;
            g->indices[pc + 1] = g->indices[pc + 2] = 0;
        }
    }
    for (size_t pc = 0; pc < f->code_count; ++pc)
        if (g->indices[pc] != UINT32_MAX) {
            /* Registration and owner transfer belong to the adjacent spawn. */
            uint32_t word = f->code[pc];
            XrRbcOp op = xr_rbc_word_op(word);
            if (op == XR_RBC_SCOPE_MEMBER || op == XR_RBC_TASK_TRACK || op == XR_RBC_SCOPE_WATCH_UNIT ||
                op == XR_RBC_SCOPE_WATCH_RESULT)
                return XR_RBC_INVALID;
            if (g->count == UINT32_MAX) return XR_RBC_INVALID;
            g->indices[pc] = (uint32_t)g->count++;
        }
    if (g->count > SIZE_MAX / sizeof(*g->incoming)) return XR_RBC_OUT_OF_MEMORY;
    g->incoming = xr_calloc(g->count, sizeof(*g->incoming));
    if (!g->incoming) return XR_RBC_OUT_OF_MEMORY;
    size_t rows = g->count + 1;
    if (rows <= g->count || (f->spill_count && rows > SIZE_MAX / sizeof(*g->spills) / f->spill_count))
        return XR_RBC_OUT_OF_MEMORY;
    if (f->spill_count) {
        g->spills = xr_malloc(rows * f->spill_count * sizeof(*g->spills));
        if (!g->spills) return XR_RBC_OUT_OF_MEMORY;
        for (size_t i = 0; i < rows * f->spill_count; ++i)
            g->spills[i] = (RbcSpillState){0, RBC_EMPTY};
        for (size_t b = 0; b < g->count; ++b)
            g->incoming[b].state.spills = g->spills + (b + 1) * f->spill_count;
    }
    uint32_t previous = UINT32_MAX;
    for (size_t pc = 0; pc < f->code_count; ++pc) {
        uint32_t index = g->indices[pc];
        if (index == UINT32_MAX) continue;
        if (previous != UINT32_MAX) g->incoming[previous].end = pc;
        g->incoming[index].begin = pc;
        previous = index;
    }
    g->incoming[previous].end = f->code_count;
    g->work.spills = g->spills;
    for (uint32_t p = 0; p < f->spill_parameter_count; ++p)
        g->work.spills[f->reference_spill_count + p] = (RbcSpillState){0, RBC_BITS};
    size_t homes = rbc_flow_state_bytes(g->work.module, f);
    const XrRbcValueCode *typed=rbc_value_code(g->work.module,f);
    if (homes == SIZE_MAX) return XR_RBC_OUT_OF_MEMORY;
    if (homes) {
        if (rows > SIZE_MAX / homes) return XR_RBC_OUT_OF_MEMORY;
        size_t binding_count = 0;
        if (rbc_function_scopes(g->work.module, f).count)
            for (size_t n = 0; n < f->aggregate_access_count; ++n)
                binding_count += f->aggregate_accesses[n].operation == XR_RBC_FUNCTION_BIND ||
                    f->aggregate_accesses[n].operation == XR_RBC_CAPTURED_CELL_BIND;
        for (size_t n=0;typed && n<typed->access_count;++n)
            binding_count+=typed->accesses[n].operation==XR_RBC_VALUE_FUNCTION_ALIAS && typed->accesses[n].other;
        size_t bytes = rows * homes;
        if (binding_count > (SIZE_MAX - bytes) / (2 * sizeof(uint32_t))) return XR_RBC_OUT_OF_MEMORY;
        g->aggregates = xr_calloc(bytes + binding_count * 2 * sizeof(uint32_t), 1);
        if (!g->aggregates) return XR_RBC_OUT_OF_MEMORY;
        if (binding_count) {
            uint32_t *bindings = (uint32_t *)(g->aggregates + bytes);
            size_t count = 0;
            for (size_t n = 0; n < f->aggregate_access_count; ++n) {
                XrRbcAggregateAccess access = f->aggregate_accesses[n];
                if (access.operation != XR_RBC_FUNCTION_BIND && access.operation != XR_RBC_CAPTURED_CELL_BIND) continue;
                bindings[count * 2] = access.destination;
                bindings[count++ * 2 + 1] = access.window;
            }
            for (size_t n=0;typed && n<typed->access_count;++n) {
                XrRbcValueAccess access=typed->accesses[n];
                if (access.operation!=XR_RBC_VALUE_FUNCTION_ALIAS || !access.other) continue;
                bindings[count*2]=access.other;
                bindings[count++*2+1]=access.window;
            }
            qsort(bindings, count, 2 * sizeof(*bindings), rbc_scope_binding_compare);
            for (size_t n = 1; n < count; ++n)
                if (!rbc_scope_binding_compare(bindings + (n - 1) * 2, bindings + n * 2)) return XR_RBC_INVALID;
        }
        g->work.aggregates = g->aggregates;
        for (size_t b = 0; b < g->count; ++b)
            g->incoming[b].state.aggregates = g->aggregates + (b + 1) * homes;
        for (size_t n = 0; n < f->aggregate_parameter_count; ++n)
            g->work.aggregates[f->aggregate_parameters[n]] = 1;
    }
    RbcFunctionFlow *functions=rbc_function_liveness(&g->work);
    for (uint32_t p=0;functions && p<typed->parameter_count;++p) {
        uint32_t value=typed->parameters[p];
        if (rbc_value_function(g->work.module,typed,value,false)) {
            uint32_t signature = rbc_value_signature(g->work.module, typed, value);
            bool transferable = p >= f->capture_count && rbc_callable_parameter_owned(g->work.module, f, p) &&
                signature && signature <= g->work.module->callable_type_count &&
                (g->work.module->callable_types[signature - 1].flags & XRT_VALUE_SENDABLE);
            functions[value] = (RbcFunctionFlow){.storage=2, .worker_function=transferable};
        }
    }
    bool split = rbc_callable_split_formals(g->work.module, f);
    uint32_t cursor = 0;
    for (uint32_t r = 0; r < f->register_count; ++r) {
        XrRbcRegisterKind kind = rbc_register_kind(f,r);
        uint32_t formal = r < f->parameter_count && split ?
            rbc_next_register_formal(typed, &cursor) : r;
        if (formal == UINT32_MAX) return XR_RBC_INVALID;
        g->work.state[r] = kind == XR_RBC_BITS &&
            (!g->parameters_only || r<f->parameter_count) ? RBC_BITS : RBC_EMPTY;
        if (r < f->parameter_count && kind == XR_RBC_FUNCTION) {
            g->work.state[r] = rbc_callable_parameter_owned(g->work.module, f, formal) ? RBC_FUNCTION_OWNED : RBC_FUNCTION;
            g->work.origin[r] = f->register_callables[r];
        }
        if (r < f->parameter_count && kind == XR_RBC_I64_BINDING) {
            g->work.state[r] = RBC_CELL_BORROWED;
            if (!rbc_cell_parameter_origin(r, &g->work.origin[r])) return XR_RBC_INVALID;
        }
        if (r < f->parameter_count && kind == XR_RBC_CAPTURED_CELL_BORROW) {
            if (r >= f->capture_count || f->captures[r].kind != XR_RBC_CALLABLE_CELL) return XR_RBC_INVALID;
            g->work.state[r] = RBC_CAPTURED_CELL;
            g->work.origin[r] = f->captures[r].type;
        }
        if (r < f->parameter_count && rbc_managed_kind(kind)) g->work.state[r] = RBC_STRING_BORROWED;
        if (r < f->parameter_count && kind == XR_RBC_STATE) g->work.state[r] = RBC_STATE_BORROWED;
        if (r < f->parameter_count && xr_rbc_task_handle(kind)) {
            g->work.state[r] = RBC_TASK_BORROWED;
            g->work.origin[r] = r + 1;
        }

        if (r < f->parameter_count && (kind == XR_RBC_STRING_CELL || rbc_array_cell_kind(kind))) {
            g->work.state[r] = RBC_CELL_BORROWED;
            /* Local cells use ordinals 1..65536. Parameters are separate
             * symbolic identities, never a claim that actual arguments differ. */
            if (!rbc_cell_parameter_origin(r, &g->work.origin[r])) return XR_RBC_INVALID;
        }
    }
    return XR_RBC_OK;
}

#include "xrbc_cell_cfg.inc.c"

/* IN facts never come from this mutable transfer state. A later predecessor
 * can remove scalar guarantees and must schedule a fresh evaluation. */
static bool rbc_string_propagate(RbcStringGraph *g, size_t target, bool backward) {
    uint32_t index = g->indices[target];
    if (index == UINT32_MAX || g->work.outgoing || (backward && !rbc_string_backedge(&g->work)))
        return false;
    RbcStringIncoming *next = &g->incoming[index];
    bool changed = false;
    if (!rbc_string_merge(&next->state, &g->work, &next->seen, &changed)) return false;
    if (changed && !next->queued) {
        next->next = UINT32_MAX;
        if (g->tail == UINT32_MAX) g->head = index;
        else g->incoming[g->tail].next = index;
        g->tail = index;
        next->queued = true;
    }
    return true;
}

static bool rbc_tracked_task_word(const RbcStringAdmission *s, XrRbcOperands v, size_t pc) {
    switch (v.op) {
    case XR_RBC_TASK_TRACK: case XR_RBC_JMP: case XR_RBC_MOV: case XR_RBC_RELOAD: case XR_RBC_SPILL:
    case XR_RBC_LOADI: case XR_RBC_LOADK: case XR_RBC_OWNER_DROP: case XR_RBC_OWNER_COPY: case XR_RBC_OWNER_EDGE:
    case XR_RBC_CANCEL_CLEAR: case XR_RBC_ARITHMETIC_PANIC:
        return true;
    case XR_RBC_TASK_AWAIT:
        return xr_rbc_consuming_await(v.c);
    case XR_RBC_VALUE_ACCESS: {
        const XrRbcValueCode *code = rbc_value_code(s->module,s->function);
        XrRbcValueOperation operation = code->accesses[v.immediate].operation;
        if (operation == XR_RBC_VALUE_TASK_CAPTURE_RESULT || operation == XR_RBC_VALUE_DROP || operation == XR_RBC_VALUE_EDGE ||
            operation == XR_RBC_VALUE_COPY || operation == XR_RBC_VALUE_MOVE) return true;
        if (operation != XR_RBC_VALUE_TASK_OWNER_SPAWN) return false;
        /* Both forms of spawn must immediately register their new owner. */
        return pc + 1 < s->function->code_count && xr_rbc_word_op(s->function->code[pc + 1]) == XR_RBC_TASK_TRACK;
    }
    case XR_RBC_TASK_SPAWN: case XR_RBC_TASK_SPAWN_MAIN: case XR_RBC_TASK_SPAWN_PINNED:
    case XR_RBC_TASK_SPAWN_BACKGROUND: case XR_RBC_TASK_SPAWN_MAIN_BACKGROUND: case XR_RBC_TASK_SPAWN_PINNED_BACKGROUND:
        return pc + 1 < s->function->code_count && xr_rbc_word_op(s->function->code[pc + 1]) == XR_RBC_TASK_TRACK;
    default:
        return xr_rbc_op_is_branch(v.op);
    }
}

static bool rbc_string_block(RbcStringGraph *g, uint32_t index) {
    const XrRbcFunction *f = g->work.function;
    const RbcStringIncoming *block = &g->incoming[index];
    rbc_string_state_copy(&g->work, &block->state);
    for (size_t pc = block->begin; pc < block->end; ++pc) {
        uint32_t word = f->code[pc];
        XrRbcOperands v = {xr_rbc_word_op(word), (word >> 8) & 255,
            (word >> 16) & 255, word >> 24, word >> 16};
        if (g->work.tracked_tasks && !rbc_tracked_task_word(&g->work,v,pc)) return false;
        if (xr_rbc_op_is_comparison(v.op) && !xr_rbc_op_is_immediate_comparison(v.op)) {
            return g->work.state[v.a] == RBC_BITS && g->work.state[v.b] == RBC_BITS &&
                rbc_string_propagate(g, pc + 1, false) && rbc_string_propagate(g, pc + 2, false);
        } else if (xr_rbc_op_is_immediate_comparison(v.op)) {
            return g->work.state[v.a] == RBC_BITS &&
                rbc_string_propagate(g, pc + 1, false) && rbc_string_propagate(g, pc + 2, false);
        } else if (xr_rbc_op_is_branch(v.op)) {
            /* A failure of the next operation reaches the landing with the
             * registers as they are before it, except that a failed join has
             * already dropped its group. */
            uint32_t next = pc + 2 < f->code_count ? f->code[pc + 2] : 0;
            /* A marked scope raise consumes the group and always lands.
             * The landing still has to retire every captured owner and
             * close each active callable scope before leaving the frame. */
            if (v.op == XR_RBC_CANCEL_MARK && pc + 2 < f->code_count &&
                (xr_rbc_word_op(next) == XR_RBC_SCOPE_RAISE_OPEN || xr_rbc_word_op(next) == XR_RBC_SCOPE_RAISE_DRAINED)) {
                uint32_t group = (next >> 8) & 255, status = (next >> 16) & 255;
                if (xr_rbc_word_op(next) == XR_RBC_SCOPE_RAISE_OPEN) {
                    if (g->work.state[group] != RBC_GROUP_OWNED || g->work.state[status] != RBC_BITS ||
                        g->work.origin[status] != group + 1) return false;
                } else if (g->work.state[group] != RBC_GROUP_DRAINED) return false;
                g->work.state[group] = RBC_EMPTY;
                return rbc_string_propagate(g, pc + 1, false);
            }
            if (v.op == XR_RBC_CANCEL_MARK && pc + 2 < f->code_count && xr_rbc_word_op(next) == XR_RBC_SCOPE_JOIN) {
                uint32_t group = (next >> 8) & 255;
                if (g->work.state[group] != RBC_GROUP_OWNED) return false;
                g->work.state[group] = RBC_EMPTY;
                if (!rbc_string_propagate(g, pc + 1, false)) return false;
                g->work.state[group] = RBC_GROUP_OWNED;
                return rbc_string_propagate(g, pc + 2, false);
            }
            return rbc_string_propagate(g, pc + 1, false) && rbc_string_propagate(g, pc + 2, false);
        } else if (v.op == XR_RBC_JMP) {
            size_t target;
            return rbc_string_jump(f, pc, &target) && rbc_string_propagate(g, target, target <= pc);
        } else {
            if (v.op == XR_RBC_SPILL && g->work.outgoing) return false;
            bool valid = v.op==XR_RBC_SPILL || v.op==XR_RBC_RELOAD ?
                rbc_spill_transfer(&g->work,v) : rbc_string_step(&g->work,v);
            if (!valid) return false;
            if (xr_rbc_op_is_exit(v.op) ||
                xr_rbc_value_return_word(g->work.module, f, word) ||
                xr_rbc_aggregate_return_word(f->aggregate_accesses, f->aggregate_access_count, f->code[pc])) {
                if (v.op != XR_RBC_ARITHMETIC_PANIC && rbc_group_live(&g->work)) {
                    /* A trap unwinds this activation and drains the group. A
                     * regular return must have consumed the group explicitly. */
                    if (v.op != XR_RBC_VALUE_ACCESS && v.op != XR_RBC_OWNER_RETURN) return false;
                    const XrRbcValueCode *code = rbc_value_code(g->work.module, f);
                    XrRbcValueOperation operation = code->accesses[v.immediate].operation;
                    if (operation == XR_RBC_VALUE_RETURN || operation == XR_RBC_VALUE_RETURN_ERROR) return false;
                }
                for (uint32_t i=0; i<f->reference_spill_count; ++i)
                    if (g->work.spills[i].state!=RBC_EMPTY) return false;
                return true;
            }
        }
    }
    return block->end < f->code_count && rbc_string_propagate(g, block->end, false);
}

static XrRbcStatus xr_rbc_strings_valid(const XrRbcModule *module, const XrRbcFunction *f) {
    const XrRbcValueCode *code = rbc_value_code(module, f);
    if (code && code->task_parameter_errors) {
        if (f->cleanup_only || f->callable || code->error_type || !code->parameters || !code->locations) return XR_RBC_INVALID;
        for (uint32_t p = 0; p < code->parameter_count; ++p) {
            uint32_t error = rbc_task_formal_error(code, p);
            if (!error) continue;
            uint32_t value = code->parameters[p];
            if (!rbc_value_id(code, value) || code->locations[value].index >= f->parameter_count ||
                !rbc_value_scalar(code, f, value, XR_RBC_TASK_I64) || !rbc_task_error_row(module, error))
                return XR_RBC_INVALID;
        }
    }
    bool managed = code != NULL ||
        rbc_managed_kind(f->result_kind) || f->array_access_count != 0;
    bool range = rbc_function_scopes(module, f).count != 0;
    for (size_t n = 0; n < f->aggregate_access_count; ++n) {
        range |= f->aggregate_accesses[n].operation == XR_RBC_RANGE_CHECK;
    }
    bool numeric_conversion = false, scalar_cells = false, typed_native = false, spill_arguments = false;
    bool package_call = false;
    for (uint32_t r = 0; f->register_kinds && r < f->register_count; ++r)
        managed |= f->register_kinds[r] == XR_RBC_TASK_GROUP || xr_rbc_task_handle(f->register_kinds[r]) || rbc_managed_kind(f->register_kinds[r]) || f->register_kinds[r] == XR_RBC_MAP_STRING_I64_REF || f->register_kinds[r] == XR_RBC_STRING_CELL ||
            f->register_kinds[r] == XR_RBC_STRING_REF || f->register_kinds[r] == XR_RBC_STATE || f->register_kinds[r] == XR_RBC_STATE_REF ||
            f->register_kinds[r] == XR_RBC_FUNCTION || f->register_kinds[r] == XR_RBC_I64_BINDING ||
            f->register_kinds[r] == XR_RBC_CAPTURED_CELL || f->register_kinds[r] == XR_RBC_CAPTURED_CELL_BORROW ||
            xr_rbc_view_kind(f->register_kinds[r]) ||
            rbc_array_kind(f->register_kinds[r]) || rbc_array_cell_kind(f->register_kinds[r]) ||
            xr_rbc_array_ref_family(f->register_kinds[r]) < XR_RBC_ARRAY_FAMILY_COUNT;
    for (size_t pc = 0; pc < f->code_count; ++pc) {
        uint32_t word = f->code[pc], op = xr_rbc_word_op(word);
        numeric_conversion |= op == XR_RBC_ITOF || op == XR_RBC_FTOI || op == XR_RBC_F32_TO_F64 ||
            op == XR_RBC_I64_TO_F32 || op == XR_RBC_U64_TO_F32 || op == XR_RBC_U64_TO_F64 ||
            op == XR_RBC_F64_TO_F32 || op == XR_RBC_RUNE_FROM_I64 || op == XR_RBC_RUNE_IS_WHITESPACE ||
            op == XR_RBC_RUNE_IS_LETTER || op == XR_RBC_RUNE_IS_NUMBER || op == XR_RBC_RUNE_IS_ALPHANUMERIC;
        scalar_cells|=op==XR_RBC_CELL_NEW || op==XR_RBC_CELL_READ || op==XR_RBC_CELL_WRITE;
        spill_arguments |= op == XR_RBC_SPILL_ARG;
        package_call |= op == XR_RBC_PACKAGE_CALL_I64;
        if (op == XR_RBC_CALL) {
            const XrRbcFunction *callee = &module->functions[word >> 16];
            // Even a scalar caller must prove each spill argument run complete.
            spill_arguments |= callee->spill_parameter_count != 0;
            managed |= rbc_managed_kind(callee->result_kind);
            for (uint32_t p = 0; p < callee->parameter_count; ++p)
                managed |= rbc_register_kind(callee, p) != XR_RBC_BITS;
        } else if (op == XR_RBC_CALLN) {
            typed_native |= xr_rbc_native_shape(module->natives[word >> 16]).requires_typed_window;
        }
    }
    if (!managed && !range && !f->spill_count && !numeric_conversion && !f->aggregate_value_count &&
        !f->environment_count && !scalar_cells && !typed_native && !spill_arguments && !package_call)
        return XR_RBC_OK;
    if (!f->register_kinds && (managed || f->reference_spill_count)) return XR_RBC_INVALID;
    RbcStringGraph g = {.work = {.module = module, .function = f},
        .head = UINT32_MAX, .tail = UINT32_MAX,
        .parameters_only = rbc_value_code(module, f) != NULL || range || numeric_conversion || package_call ||
            f->spill_count != 0 || f->aggregate_value_count != 0 ||
            f->environment_count != 0};
    XrRbcStatus status = rbc_string_graph_build(&g);
    if (status==XR_RBC_OK) status=rbc_cell_constructors(&g);
    if (status == XR_RBC_OK) {
        /* This initial merge remains a virtual predecessor even for a jump to
         * pc zero. A cycle cannot manufacture definitions for the first entry. */
        bool valid = rbc_string_propagate(&g, 0, false);
        while (valid && g.head != UINT32_MAX) {
            uint32_t index = g.head;
            RbcStringIncoming *next = &g.incoming[index];
            g.head = next->next;
            if (g.head == UINT32_MAX) g.tail = UINT32_MAX;
            next->queued = false;
            valid = rbc_string_block(&g, index);
        }
        status = valid ? XR_RBC_OK : XR_RBC_INVALID;
    }
    rbc_string_graph_free(&g);
    return status;
}
