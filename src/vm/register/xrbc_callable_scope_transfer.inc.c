/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_callable_scope_transfer.inc.c - Scope geometry in the existing CFG rows
 */
/* Lexical use belongs to each SSA value even when its bytes borrow an earlier
 * home. These temporary CFG facts never become runtime owner slots. */
typedef struct RbcFunctionFlow { uint32_t scope; uint8_t storage; bool worker_function; } RbcFunctionFlow;
static size_t rbc_flow_function_offset(const XrRbcModule *module, const XrRbcFunction *function) {
    size_t homes = function->aggregate_value_count + function->environment_count;
    if (homes < function->aggregate_value_count) return SIZE_MAX;
    if (rbc_function_scopes(module, function).count) {
        size_t scopes = ((size_t)function->register_count + 1) * sizeof(uint32_t);
        if (homes > SIZE_MAX - 3u || ((homes + 3u) & ~(size_t)3u) > SIZE_MAX - scopes) return SIZE_MAX;
        homes=((homes+3u)&~(size_t)3u)+scopes;
    }
    size_t alignment=_Alignof(RbcFunctionFlow);
    return homes>SIZE_MAX-(alignment-1) ? SIZE_MAX : (homes+alignment-1)&~(alignment-1);
}
static size_t rbc_flow_function_count(const XrRbcModule *module, const XrRbcFunction *function) {
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)(function - module->functions));
    return code && code->homes ? (size_t)code->value_count + 1 : 0;
}
static size_t rbc_flow_environment_offset(const XrRbcModule *module, const XrRbcFunction *function) {
    size_t bytes = rbc_flow_function_offset(module, function), values = rbc_flow_function_count(module, function);
    if (values > (SIZE_MAX - bytes) / sizeof(RbcFunctionFlow)) return SIZE_MAX;
    bytes += values * sizeof(RbcFunctionFlow);
    if (!function->environment_count) return bytes;
    return bytes > SIZE_MAX - 7u ? SIZE_MAX : (bytes + 7u) & ~(size_t)7u;
}
static size_t rbc_flow_state_bytes(const XrRbcModule *module,const XrRbcFunction *function) {
    size_t bytes = rbc_flow_environment_offset(module, function);
    if (!function->environment_count || bytes == SIZE_MAX) return bytes;
    size_t masks = function->register_count + rbc_flow_function_count(module, function);
    return masks > (SIZE_MAX - bytes) / sizeof(uint64_t) ? SIZE_MAX : bytes + masks * sizeof(uint64_t);
}
/* A constructor in a loop writes its Frame environment again, so a closure of
 * an earlier round must not be used after that. One mask per register, then
 * one per value, names the environments a closure points at, its captured
 * closures included. The last bit stands for every environment past the
 * first 63, which can only refuse more. */
static uint64_t *rbc_environment_masks(const RbcStringAdmission *state) {
    return state->function->environment_count ? (uint64_t *)(void *)(state->aggregates +
        rbc_flow_environment_offset(state->module, state->function)) : NULL;
}
static uint64_t rbc_environment_bit(uint32_t window) {
    return UINT64_C(1) << (window < 64 ? window - 1 : 63);
}
static uint64_t rbc_environment_register(const RbcStringAdmission *state, uint32_t index) {
    const uint64_t *masks = rbc_environment_masks(state);
    return masks ? masks[index] : 0;
}
static void rbc_environment_register_define(RbcStringAdmission *state, uint32_t index, uint64_t mask) {
    uint64_t *masks = rbc_environment_masks(state);
    if (masks) masks[index] = mask;
}
static uint64_t rbc_environment_value(const RbcStringAdmission *state, uint32_t value) {
    const uint64_t *masks = rbc_environment_masks(state);
    return masks ? masks[state->function->register_count + value] : 0;
}
static void rbc_environment_value_define(RbcStringAdmission *state, uint32_t value, uint64_t mask) {
    uint64_t *masks = rbc_environment_masks(state);
    if (masks) masks[state->function->register_count + value] = mask;
}
static RbcFunctionFlow *rbc_function_liveness(const RbcStringAdmission *state) {
    const XrRbcValueCode *code=xr_rbc_module_value_code(state->module,(uint32_t)(state->function-state->module->functions));
    return code && code->homes ? (RbcFunctionFlow *)(state->aggregates+
        rbc_flow_function_offset(state->module,state->function)) : NULL;
}
static uint32_t *rbc_scope_state(const RbcStringAdmission *state) {
    if (!rbc_function_scopes(state->module, state->function).count) return NULL;
    size_t homes = state->function->aggregate_value_count + state->function->environment_count;
    return (uint32_t *)(state->aggregates + ((homes + 3u) & ~(size_t)3u));
}
static bool rbc_environment_build(RbcStringAdmission *state, uint32_t window, uint64_t captured) {
    uint8_t *built = state->aggregates + state->function->aggregate_value_count + window - 1;
    uint64_t bit = rbc_environment_bit(window), *masks = rbc_environment_masks(state);
    if (*built) {
        if (captured & bit) return false;
        for (uint32_t r = 0; r < state->function->register_count; ++r)
            if (rbc_function_state(state->state[r]) && (masks[r] & bit)) state->state[r] = RBC_EMPTY;
        RbcFunctionFlow *functions = rbc_function_liveness(state);
        size_t count = rbc_flow_function_count(state->module, state->function);
        for (size_t v = 1; v < count; ++v)
            if (masks[state->function->register_count + v] & bit) functions[v] = (RbcFunctionFlow){0};
    }
    *built = 1;
    return true;
}
static uint32_t rbc_scope_current(const RbcStringAdmission *state) {
    const uint32_t *scopes = rbc_scope_state(state);
    return scopes ? scopes[0] : 0;
}
static bool rbc_scope_captured_cells(const XrRbcFunction *function) {
    for (uint32_t r = 0; r < function->register_count; ++r) {
        XrRbcRegisterKind kind = rbc_register_kind(function, r);
        if (kind == XR_RBC_CAPTURED_CELL || kind == XR_RBC_CAPTURED_CELL_BORROW) return true;
    }
    return false;
}
static void rbc_scope_define(RbcStringAdmission *state, uint32_t reg, uint32_t scope) {
    uint32_t *scopes = rbc_scope_state(state);
    if (scopes) scopes[reg + 1] = scope;
}
static bool rbc_scope_contains(XrRbcFunctionScopes scopes, uint32_t parent, uint32_t child) {
    for (uint64_t steps = 0; steps <= scopes.count && child <= scopes.count; ++steps) {
        if (parent == child) return true;
        if (!child) break;
        child = scopes.parents[child - 1];
    }
    return false;
}
static int rbc_scope_binding_compare(const void *left, const void *right) {
    const uint32_t *a = left, *b = right;
    if (a[0] != b[0]) return a[0] < b[0] ? -1 : 1;
    return (a[1] > b[1]) - (a[1] < b[1]);
}
static bool rbc_callable_scope_transfer(RbcStringAdmission *state, XrRbcAggregateAccess access) {
    XrRbcFunctionScopes shape = rbc_function_scopes(state->module, state->function);
    uint32_t *scopes = rbc_scope_state(state);
    if (!scopes) return false;
    uint32_t current = scopes[0];
    if (access.operation == XR_RBC_FUNCTION_SCOPE_ENTER) {
        if (access.source != current) return false;
        scopes[0] = access.destination;
        return true;
    }
    uint8_t kind = RBC_EMPTY;
    uint32_t signature = 0;
    if (access.count) {
        kind = state->state[access.source];
        signature = state->origin[access.source];
        if (!rbc_function_state(kind) || signature != access.slot) return false;
    }
    uint32_t receiving = access.destination;
    uint32_t borrowed = access.count ? scopes[access.source + 1] : 0;
    bool borrowed_cells = kind == RBC_FUNCTION && rbc_scope_captured_cells(state->function);
    if (access.operation == XR_RBC_FUNCTION_SCOPE_LEAVE && access.destination == current)
        receiving = shape.parents[current - 1];
    if (borrowed_cells && !rbc_scope_contains(shape, borrowed, receiving)) return false;
    if (access.operation == XR_RBC_FUNCTION_SCOPE_LEAVE) {
        if (access.destination != current) return false;
        receiving = shape.parents[current - 1];
        RbcFunctionFlow *functions=rbc_function_liveness(state);
        const XrRbcValueCode *code=rbc_value_code(state->module,state->function);
        for (uint32_t v=1;functions && v<=code->value_count;++v)
            if (functions[v].storage && functions[v].scope==current) functions[v]=(RbcFunctionFlow){0};
        for (uint32_t r = 0; r < state->function->register_count; ++r)
            if ((rbc_function_state(state->state[r]) || state->state[r] == RBC_CAPTURED_CELL ||
                    state->state[r] == RBC_ARRAY_REF_CAPTURED) &&
                scopes[r + 1] == current) state->state[r] = RBC_EMPTY;
        scopes[0] = receiving;
    } else if (!rbc_scope_contains(shape, access.destination, current)) return false;
    if (access.count) {
        uint32_t r = access.result.index;
        if (state->state[r] != RBC_EMPTY && !rbc_function_state(state->state[r])) return false;
        state->state[r] = kind;
        state->origin[r] = signature;
        rbc_environment_register_define(state, r, rbc_environment_register(state, access.source));
        scopes[r + 1] = borrowed_cells ? borrowed : receiving;
    }
    return true;
}
