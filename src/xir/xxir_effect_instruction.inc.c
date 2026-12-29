/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_instruction.inc.c - What one instruction may do to its task
 *
 * KEY CONCEPT:
 *   The equations join every instruction of a function in one node. These
 *   queries apply the closed terms of a call to its own operands instead, and
 *   leave out every other instruction of the caller.
 */
#include "xxir_instruction_flow.h"

/* What a call of the value at NODE may do. */
static uint8_t effect_value_facts(const EffectCheckedRoots *roots, uint32_t node) {
    return (uint8_t)((effect_checked_suspend_mask(roots, node) ? XIR_INSTRUCTION_SUSPENDS : 0) |
        (roots->node[node].task_creation ? XIR_INSTRUCTION_SPAWNS : 0));
}

/* The callee or the callback argument that makes a call suspend. */
typedef struct EffectCallCause {
    uint32_t node, parameter; /* UINT32_MAX for the callee itself. */
} EffectCallCause;

/* Direct invocations can substitute a nonsuspending callback even when the
 * callee's open declaration may suspend. CAUSE receives the first reason. */
static uint8_t effect_call_facts(const EffectCheckedRoots *roots, const EffectCheckCall *call, EffectCallCause *cause) {
    const EffectCheckFunction *callee = &roots->function[roots->node[call->target].function];
    if (call->target != callee->root || call->protocol == EFFECT_CALL_WORKER_SPAWN ||
        call->protocol == EFFECT_CALL_MAIN_SPAWN) return 0;
    uint8_t facts = roots->node[call->target].task_creation ? XIR_INSTRUCTION_SPAWNS : 0;
    if (call->fixed_effects) return facts;
    const uint64_t *terms = effect_check_suspend_bits(roots, call->target);
    if (terms[0] & 3u) {
        facts |= XIR_INSTRUCTION_SUSPENDS;
        *cause = (EffectCallCause){call->target, UINT32_MAX};
    }
    for (uint64_t term = 0; term < (uint64_t)callee->parameters * 2; ++term) {
        if (!(terms[(term + 2) / 64] & (UINT64_C(1) << ((term + 2) % 64)))) continue;
        uint32_t parameter = (uint32_t)(term % callee->parameters);
        bool contents = term >= callee->parameters;
        uint32_t source = (contents ? callee->contents : callee->first) + parameter;
        uint8_t value = call->protocol == 1 && roots->node[source].suspend_bound ? XIR_INSTRUCTION_SUSPENDS : 0;
        if (parameter < call->count) {
            source = roots->argument[call->first + parameter];
            if (contents) {
                const EffectCheckFunction *caller = &roots->function[roots->node[source].function];
                source = caller->contents + source - caller->first;
            }
            value = effect_value_facts(roots, source);
        }
        if (value & ~facts & XIR_INSTRUCTION_SUSPENDS) *cause = (EffectCallCause){source, parameter};
        facts |= value;
    }
    return facts;
}

/* A call whose targets are not all known is as open as its signature. */
static uint8_t effect_pending_facts(const EffectCheckBuild *build, const EffectCheckPending *pending) {
    const EffectCheckedRoots *roots = build->roots;
    const XrXirTypes *types = effect_check_types_read(build);
    const XrXirTypeNode *signature = NULL;
    uint8_t value = 0;
    uint32_t receiver = 0;
    bool opaque = false;
    if (pending->kind == EFFECT_CHECK_HIGHER_ORDER && (!pending->linked || pending->opaque_effects)) {
        signature = xr_xir_callable_signature(types, pending->receiver_type);
        opaque = pending->opaque_effects;
        if (!pending->linked) value = effect_value_facts(roots, pending->receiver);
    } else if (pending->kind == EFFECT_CHECK_REQUIREMENT && (!pending->linked || pending->root_linked)) {
        signature = xr_xir_callable_signature(types,
            types->interfaces->declarations[pending->selector].methods[pending->member].signature);
        opaque = true;
        receiver = 1;
    }
    if (!signature) return 0;
    for (uint32_t a = receiver; a < pending->argument_count; ++a) {
        const XrXirCallableParameter *parameter = &signature->parameters[a - receiver];
        if (!parameter->escaping && xr_xir_type_is_callable(types, parameter->type) &&
            !xr_xir_type_is_c_callable(types, parameter->type))
            value |= effect_value_facts(roots, roots->argument[pending->argument_first + a]);
    }
    /* A callback parameter can still be bound at its caller. An opaque
     * target, including a returned callable, keeps its signature's bound
     * at this instruction even if the current implementation never waits. */
    if (opaque && !(signature->flags & XR_XIR_CALLABLE_NO_SUSPEND))
        return (uint8_t)(value | XIR_INSTRUCTION_OPEN | XIR_INSTRUCTION_SUSPENDS);
    if (value & XIR_INSTRUCTION_SUSPENDS) value |= XIR_INSTRUCTION_OPEN;
    return (uint8_t)(value & (XIR_INSTRUCTION_OPEN | XIR_INSTRUCTION_SPAWNS));
}

/* FACTS has one empty row for each instruction of the function. */
static void effect_instruction_facts(EffectCheckBuild *build, uint32_t function, uint8_t *facts) {
    const EffectCheckedRoots *roots = build->roots;
    const XrXirFunction *body = &build->module->functions[function];
    const EffectCheckFunction *row = &roots->function[function];
    for (uint32_t i = 0; i < body->instruction_count && effect_check_poll(build); ++i) {
        XrXirFunctionEffects effect = {0};
        const XrXirInstruction *op = &body->instructions[i];
        effect_seed_opcode(op->op, &effect);
        bool suspends = effect.suspend == XR_XIR_EFFECT_MAY || (xr_xir_op_advances_iterator(op->op) &&
            effect_checked_suspend_mask(roots, row->first + op->args[0]));
        facts[i] = (uint8_t)((suspends ? XIR_INSTRUCTION_SUSPENDS : 0) |
            (xr_xir_op_creates_task(op->op) ? XIR_INSTRUCTION_SPAWNS : 0));
    }
    for (uint32_t c = roots->node[row->root].calls; c != UINT32_MAX && effect_check_poll(build); c = roots->call[c].next) {
        EffectCallCause cause;
        if (roots->call[c].instruction < body->instruction_count)
            facts[roots->call[c].instruction] |= effect_call_facts(roots, &roots->call[c], &cause);
    }
    for (uint32_t p = 0; p < row->pending_count && effect_check_poll(build); ++p) {
        const EffectCheckPending *pending = &roots->pending[row->pending_first + p];
        if (pending->instruction < body->instruction_count)
            facts[pending->instruction] |= effect_pending_facts(build, pending);
    }
}

XR_FUNC XrXirStatus xir_effects_instructions_read(const XrXirCompileContext *context, XirEffectInput input,
    const XrXirEffects *effects, uint32_t function, uint8_t *facts) {
    if (!input.module || !facts || !effects || !effects->checked_roots || function >= effects->count ||
        !xir_effects_context_matches(context, effects, input.module->function_count)) return XR_XIR_BAD_STRUCTURE;
    EffectCheckBuild build = {.memory = context, .module = input.module, .roots = effects->checked_roots,
        .control = input.control};
    effect_instruction_facts(&build, function, facts);
    return build.status;
}
