/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xrbc_callable_flow.inc.c - Control-flow facts of function values
 */
/* How far a function value may go: anywhere its reference is retained, no
 * further than this call that borrowed it, or no further than this frame,
 * which holds its environment. */
enum { RBC_CLOSURE_OWNED = 1, RBC_CLOSURE_BORROWED, RBC_CLOSURE_FRAME };
typedef struct RbcFunctionFlow { uint8_t storage; bool worker_function; } RbcFunctionFlow;
static size_t rbc_flow_function_offset(const XrRbcFunction *function) {
    size_t homes = function->aggregate_value_count + function->environment_count;
    return homes < function->aggregate_value_count ? SIZE_MAX : homes;
}
static size_t rbc_flow_function_count(const XrRbcModule *module, const XrRbcFunction *function) {
    const XrRbcValueCode *code = xr_rbc_module_value_code(module, (uint32_t)(function - module->functions));
    return code && code->homes ? (size_t)code->value_count + 1 : 0;
}
static size_t rbc_flow_environment_offset(const XrRbcModule *module, const XrRbcFunction *function) {
    size_t bytes = rbc_flow_function_offset(function), values = rbc_flow_function_count(module, function);
    if (bytes == SIZE_MAX || values > (SIZE_MAX - bytes) / sizeof(RbcFunctionFlow)) return SIZE_MAX;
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
        rbc_flow_function_offset(state->function)) : NULL;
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
