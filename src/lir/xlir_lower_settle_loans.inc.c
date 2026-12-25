/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_settle_loans.inc.c - Lower names that were given `ref place` as the place
 *
 * KEY CONCEPT:
 *   The loan of a place is settled by the check. Functions that make one are
 *   read from a copy without it, in which every value has its old number.
 */
struct LowerSettled {
    XrXirModule module;
    XrXirFunction *functions; /* the bodies that differ from the source are owned here */
    bool *owned;
};

static void lower_settled_free(LowerSettled *settled, uint32_t count) {
    if (!settled) return;
    for (uint32_t f = 0; settled->owned && f < count; ++f)
        if (settled->owned[f]) {
            xr_free((XrXirInstruction *)settled->functions[f].instructions);
            xr_free((uint32_t *)settled->functions[f].operands);
        }
    xr_free(settled->owned);
    xr_free(settled->functions);
    xr_free(settled);
}

static bool lower_settle_function(Lower *c, uint32_t f) {
    XrXirFunction *function = &c->settled->functions[f];
    XrXirInstruction *instructions = lower_alloc(c, function->instruction_count, sizeof(*instructions));
    uint32_t *operands = lower_alloc(c, function->operand_count, sizeof(*operands));
    if (!instructions || (function->operand_count && !operands)) {
        xr_free(instructions);
        xr_free(operands);
        return false;
    }
    memcpy(instructions, function->instructions, function->instruction_count * sizeof(*instructions));
    if (operands) memcpy(operands, function->operands, function->operand_count * sizeof(*operands));
    function->instructions = instructions;
    function->operands = operands;
    c->settled->owned[f] = true;
    xir_function_settle_loans(function);
    return true;
}

static bool lower_settle_loans(Lower *c) {
    const XrXirModule *source = c->source;
    for (uint32_t f = 0; f < source->function_count; ++f) {
        if (!xir_function_lends_places(&source->functions[f])) continue;
        if (!c->settled) {
            c->settled = lower_alloc(c, 1, sizeof(*c->settled));
            if (!c->settled) return false;
            c->settled->functions = lower_alloc(c, source->function_count, sizeof(*c->settled->functions));
            c->settled->owned = lower_alloc(c, source->function_count, sizeof(*c->settled->owned));
            if (!c->settled->functions || !c->settled->owned) return false;
            memcpy(c->settled->functions, source->functions, source->function_count * sizeof(*c->settled->functions));
            c->settled->module = *source;
            c->settled->module.functions = c->settled->functions;
        }
        if (!lower_settle_function(c, f)) return false;
    }
    if (c->settled) c->source = &c->settled->module;
    return true;
}
