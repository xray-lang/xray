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
    return (uint8_t)((effect_checked_waits(roots, node) ? XIR_INSTRUCTION_SUSPENDS : 0) |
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
    if (call->fixed_effects || call->declared) return facts;
    EffectSuspendContract contract = effect_suspend_contract(roots, call->target);
    if (contract.bits[0] & EFFECT_SUSPENDS) {
        facts |= XIR_INSTRUCTION_SUSPENDS;
        *cause = (EffectCallCause){call->target, UINT32_MAX};
    }
    for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
        uint64_t pending = effect_suspend_word(contract, w);
        while (pending) {
            EffectSuspendInput input = effect_suspend_take(contract, w, &pending);
            if (input.parameter >= call->count) continue;
            uint32_t source = effect_suspend_actual(roots, call, input);
            uint8_t value = effect_value_facts(roots, source);
            if (value & ~facts & XIR_INSTRUCTION_SUSPENDS)
                *cause = (EffectCallCause){source, input.parameter};
            facts |= value;
        }
    }
    return facts;
}

/* What the type of a function value or the declaration of an interface method
 * adds to the rows of the targets that are known. */
static uint8_t effect_pending_facts(const EffectCheckBuild *build, const EffectCheckPending *pending) {
    const EffectCheckedRoots *roots = build->roots;
    const XrXirTypes *types = effect_check_types_read(build);
    if (pending->kind == EFFECT_CHECK_REQUIREMENT)
        return effect_type_wait(types, types->interfaces->declarations[pending->selector].methods[pending->member].signature) ==
            EFFECT_WAIT_NEVER ? 0 : XIR_INSTRUCTION_SUSPENDS;
    return pending->kind == EFFECT_CHECK_HIGHER_ORDER ? effect_value_facts(roots, pending->receiver) : 0;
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
        bool suspends = effect.may_suspend || (xr_xir_op_advances_iterator(op->op) &&
            effect_checked_waits(roots, row->first + op->args[0]));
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
