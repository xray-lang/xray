/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_release_flow.inc.c - A released value is gone on every path behind it
 *
 * KEY CONCEPT:
 *   Most values are released in the block that defines them and no other block
 *   may name them. The rest get a bit each, which their definition clears. A
 *   binding always gets one, because a whole write fills it again. All places
 *   of one slot share the bit of the one that is released.
 */
#define RELEASE_HELD (UINT32_MAX - 1u)
#define RELEASE_GONE UINT32_MAX
typedef struct ReleaseFlow {
    const XrXirFunction *function;
    const uint32_t *owner; /* The block of each instruction. */
    uint32_t *states;      /* By value: zero, one plus its bit, or whether its own block released it yet. */
    uint32_t bits, words;
    bool timed;            /* A test with a time limit can stop at the end of every block. */
    uint64_t *entry, *now; /* What may be gone when each block starts, and at the point under work. */
} ReleaseFlow;

static bool release_is_gone(const ReleaseFlow *flow, uint32_t value, uint32_t block) {
    uint32_t state = flow->states[value], parameters = flow->function->parameter_count;
    if (state >= RELEASE_HELD)
        return state == RELEASE_GONE || block != (value < parameters ? 0 : flow->owner[value - parameters]);
    return state && (flow->now[(state - 1) / 64] >> ((state - 1) % 64) & 1);
}
static void release_step(ReleaseFlow *flow, uint32_t instruction) {
    const XrXirInstruction *op = &flow->function->instructions[instruction];
    uint32_t defined = op->op == XR_XIR_SLOT_PLACE ? 0 :
        flow->states[xr_xir_op_writes_binding(flow->function, op) ? op->args[0] : flow->function->parameter_count + instruction];
    if (defined && defined < RELEASE_HELD) flow->now[(defined - 1) / 64] &= ~(UINT64_C(1) << ((defined - 1) % 64));
    uint32_t state = op->op == XR_XIR_RELEASE ? flow->states[op->args[0]] : 0;
    if (state && state < RELEASE_HELD) flow->now[(state - 1) / 64] |= UINT64_C(1) << ((state - 1) % 64);
}
static bool release_reaches(ReleaseFlow *flow, uint32_t block) {
    uint64_t *entry = &flow->entry[(size_t) block * flow->words], added = 0;
    for (uint32_t w = 0; w < flow->words; ++w) {
        added |= flow->now[w] & ~entry[w];
        entry[w] |= flow->now[w];
    }
    return added != 0;
}
static bool release_walk(ReleaseFlow *flow, uint32_t b) {
    const XrXirBlock *block = &flow->function->blocks[b];
    bool changed = false;
    if (!flow->words) return false;
    memcpy(flow->now, &flow->entry[(size_t) b * flow->words], flow->words * sizeof(*flow->now));
    /* Only a wait enters the unwind tree. What a write behind it fills again is
     * gone there, and what a write in front of it filled is not. */
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        if (block->unwind && (xr_xir_instruction_may_cancel(&flow->function->instructions[i]) ||
            (flow->timed && i + 1 == block->first + block->count)))
            changed |= release_reaches(flow, block->unwind - 1);
        release_step(flow, i);
    }
    const XrXirInstruction *last = &flow->function->instructions[block->first + block->count - 1];
    for (uint32_t e = 0; e < xr_xir_op_shapes[last->op].edges; ++e) changed |= release_reaches(flow, last->targets[e]);
    return changed;
}
static XrXirStatus release_uses(ReleaseFlow *flow, uint32_t b, VerifyContext *context) {
    const XrXirFunction *function = flow->function;
    const XrXirBlock *block = &function->blocks[b];
    if (flow->words) memcpy(flow->now, &flow->entry[(size_t) b * flow->words], flow->words * sizeof(*flow->now));
    context->location.block = b;
    for (uint32_t i = block->first; i < block->first + block->count; ++i) {
        const XrXirInstruction *op = &function->instructions[i];
        uint32_t count = op->op == XR_XIR_PHI ? 0 : operand_count(function, op, context->module);
        context->location.instruction = i;
        /* A release of what is perhaps held asks nothing of the ways to it. */
        if (op->op == XR_XIR_RELEASE && op->immediate) count = 0;
        /* A reference to a whole binding counts where it is used, not where it is made. */
        if (xr_xir_op_borrows_binding(function, op)) count = 0;
        for (uint32_t a = xr_xir_op_writes_binding(function, op); a < count; ++a)
            if (release_is_gone(flow, xr_xir_borrowed_binding(function, xr_xir_op_uses_operand_table(op->op) ?
                    function->operands[op->args[0] + a] : op->args[a]), b)) return XR_XIR_BAD_VALUE;
        if ((op->op == XR_XIR_CALL_INDIRECT || op->op == XR_XIR_INVOKE_INDIRECT) &&
            release_is_gone(flow, (uint32_t) op->immediate, b)) return XR_XIR_BAD_VALUE;
        release_step(flow, i);
        if (op->op == XR_XIR_RELEASE && flow->states[op->args[0]] == RELEASE_HELD)
            flow->states[op->args[0]] = RELEASE_GONE;
    }
    const XrXirInstruction *last = &function->instructions[block->first + block->count - 1];
    for (uint32_t e = 0; e < xr_xir_op_shapes[last->op].edges; ++e)
        for (uint32_t i = function->blocks[last->targets[e]].first; function->instructions[i].op == XR_XIR_PHI; ++i) {
            uint32_t first = function->instructions[i].args[0], end = first + function->instructions[i].args[1];
            for (uint32_t a = first; a < end; a += 2)
                if (function->operands[a] == b && release_is_gone(flow, function->operands[a + 1], b)) return XR_XIR_BAD_VALUE;
        }
    return XR_XIR_OK;
}
/* Every place of a slot names the same storage, so they share one state. */
static XrXirStatus release_share_slots(const ReleaseFlow *flow, VerifyContext *context) {
    const XrXirFunction *function = flow->function;
    const uint32_t slot_count = context->module->declarations ? context->module->declarations->slot_count : 0;
    uint32_t *shared = NULL;
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        const XrXirInstruction *op = &function->instructions[i];
        if (op->op != XR_XIR_RELEASE || xr_xir_place_kind(function, op->args[0]) != XR_XIR_PLACE_SLOT) continue;
        if (!shared && !(shared = xir_compile_calloc(&context->remaining, slot_count, sizeof(*shared), &status))) return status;
        shared[function->instructions[op->args[0] - function->parameter_count].immediate] = flow->states[op->args[0]];
    }
    for (uint32_t i = 0; shared && i < function->instruction_count; ++i) {
        const XrXirInstruction *op = &function->instructions[i];
        if (op->op == XR_XIR_SLOT_PLACE && shared[op->immediate]) flow->states[function->parameter_count + i] = shared[op->immediate];
    }
    xr_compile_resources_free(shared);
    return XR_XIR_OK;
}
static XrXirStatus release_check(const Graph *graph, const XrXirFunction *function, VerifyContext *context) {
    ReleaseFlow flow = {.function = function, .owner = graph->owner,
        .timed = xr_xir_function_timed_test(context->module->declarations, context->location.function)};
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < function->instruction_count; ++i) {
        const XrXirInstruction *op = &function->instructions[i];
        if (op->op != XR_XIR_RELEASE) continue;
        if (!flow.states && !(flow.states = xir_compile_calloc(&context->remaining,
            (size_t) function->parameter_count + function->instruction_count, sizeof(*flow.states), &status))) return status;
        uint32_t value = op->args[0], *state = &flow.states[value];
        uint32_t home = value < function->parameter_count ? 0 : graph->owner[value - function->parameter_count];
        bool own = graph->owner[i] == home &&
            !xr_xir_is_root(context->module->types, function, value);
        if (own && !*state) *state = RELEASE_HELD;
        else if (!own && (!*state || *state >= RELEASE_HELD)) *state = ++flow.bits;
    }
    if (!flow.states) return XR_XIR_OK;
    status = release_share_slots(&flow, context);
    flow.words = (flow.bits + 63) / 64;
    if (status == XR_XIR_OK && flow.words) flow.entry = xir_compile_calloc(&context->remaining,
        (size_t) (function->block_count + 1) * flow.words, sizeof(*flow.entry), &status);
    flow.now = flow.entry ? flow.entry + (size_t) function->block_count * flow.words : NULL;
    for (bool changed = status == XR_XIR_OK; changed;) {
        changed = false;
        for (uint32_t b = 0; b < function->block_count; ++b) changed |= release_walk(&flow, b);
    }
    for (uint32_t b = 0; b < function->block_count && status == XR_XIR_OK; ++b)
        status = release_uses(&flow, b, context);
    xr_compile_resources_free(flow.entry);
    xr_compile_resources_free(flow.states);
    return status;
}
