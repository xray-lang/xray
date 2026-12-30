/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_equations.inc.c - Join what calls and values do to their users
 *
 * KEY CONCEPT:
 *   Call substitution, instruction queries and cause traces use the same
 *   parameter order and the same mapping from formals to caller values.
 */

/* A Cell parameter is a captured variable of a closure or an argument lent to
 * a call, never both. What it holds is known only through a capture. */
static XrXirStatus effect_check_cell_roles(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        const EffectCheckFunction *function = &roots->function[f];
        for (uint32_t p = 0; p < function->parameters; ++p) {
            const EffectCheckNode *node = &roots->node[function->first + p];
            if (!node->cell_parameter) continue;
            if ((node->cell_use & 1u) && (node->cell_use & 6u)) return XR_XIR_BAD_TYPE;
            if ((node->cell_use & 4u) && (node->cell_use & 3u)) return XR_XIR_BAD_TYPE;
            if ((node->cell_use & 1u) || p < function->capture_count) continue;
            uint32_t bit = function->parameters + p + 2;
            effect_check_suspend_bits(roots, function->contents + p)[bit / 64] &= ~(UINT64_C(1) << (bit % 64));
            roots->node[function->contents + p].suspend_parameter_seed = 0;
            effect_check_suspend_seed(roots, function->contents + p,
                roots->node[function->contents + p].suspend_bound, UINT32_MAX);
        }
    }
    return XR_XIR_OK;
}

/* Only execution aliases and actual call substitutions transfer suspension. */
typedef struct EffectSuspendEdge {
    uint32_t source, call, parameter, instruction;
} EffectSuspendEdge;

static bool effect_check_suspend_reason(EffectCheckedRoots *roots, uint32_t target,
    EffectSuspendEdge edge, uint32_t bit) {
    uint32_t source = edge.source, call = edge.call, instruction = edge.instruction;
    uint32_t distance = roots->node[source].suspend_distance[bit];
    if (distance == UINT32_MAX || (call != UINT32_MAX && distance == UINT32_MAX - 1)) return false;
    distance += call != UINT32_MAX;
    uint32_t order = call != UINT32_MAX ? roots->call[call].instruction :
        instruction != UINT32_MAX ? instruction : roots->node[source].suspend_order[bit];
    if (distance > roots->node[target].suspend_distance[bit] ||
        (distance == roots->node[target].suspend_distance[bit] &&
            order >= roots->node[target].suspend_order[bit])) return false;
    roots->node[target].suspend_order[bit] = order;
    roots->node[target].suspend_distance[bit] = distance;
    roots->node[target].suspend_reason[bit] = source;
    roots->node[target].suspend_call[bit] = call;
    roots->node[target].suspend_parameter[bit] = edge.parameter;
    return true;
}

/* The declaration rule neither changes the inferred suspension bits nor
 * uses their witnesses to reclassify a closed Program. */
static bool effect_check_package_dispatch_merge(EffectCheckedRoots *roots, uint32_t target,
    uint32_t source) {
    uint32_t witness = roots->node[source].package_dispatch;
    uint32_t previous = roots->node[target].package_dispatch;
    if (!witness || (previous && previous <= witness)) return false;
    roots->node[target].package_dispatch = witness;
    return true;
}

static bool effect_check_control_merge(EffectCheckedRoots *roots, uint32_t target,
    uint32_t source) {
    EffectCheckNode *to = &roots->node[target];
    const EffectCheckNode *from = &roots->node[source];
    bool changed = from->task_creation && !to->task_creation;
    to->task_creation |= from->task_creation;
    return changed;
}

/* The caller reads the producer's formula in place. Only formal ordinals
 * cross the call. Node identities and diagnostic paths stay with their owner. */
typedef struct EffectSuspendContract {
    const uint64_t *bits;
    uint32_t parameters;
} EffectSuspendContract;

static EffectSuspendContract effect_suspend_contract(const EffectCheckedRoots *roots, uint32_t node) {
    return (EffectSuspendContract){effect_check_suspend_bits(roots, node),
        roots->function[roots->node[node].function].parameters};
}

static bool effect_check_suspend_merge(EffectCheckedRoots *roots, uint32_t target,
    EffectSuspendEdge edge, EffectSuspendContract contract, bool formula, bool dispatch_legality) {
    uint32_t source = edge.source;
    bool unwinding = effect_check_after_suspension(roots, target,
        edge.call != UINT32_MAX ? roots->call[edge.call].instruction : edge.instruction);
    /* An indirect call must be legal even in an unwind-only cleanup. */
    bool changed = (dispatch_legality || !unwinding) && effect_check_package_dispatch_merge(roots, target, source);
    if (unwinding) return effect_check_control_merge(roots, target, source) || changed;
    XR_DCHECK(!formula || roots->node[source].function == roots->node[target].function,
        "Only local values can copy a suspension formula without substitution");
    uint64_t *to = effect_check_suspend_bits(roots, target);
    uint32_t words = formula ? effect_suspend_words(contract.parameters) : 1;
    for (uint32_t w = 0; w < words; ++w) {
        uint64_t value = contract.bits[w];
        if (!formula) value &= 3u;
        changed |= (to[w] | value) != to[w];
        to[w] |= value;
    }
    for (uint32_t bit = 0; bit < 2; ++bit)
        if (contract.bits[0] & (UINT64_C(1) << bit))
            changed |= effect_check_suspend_reason(roots, target, edge, bit);
    changed |= effect_check_control_merge(roots, target, source);
    return changed;
}

static bool effect_check_suspend_substitute(EffectCheckedRoots *, uint32_t, uint32_t, uint32_t);
static bool effect_check_suspend_apply(EffectCheckedRoots *roots, uint32_t output, uint32_t index) {
    EffectCheckCall call = roots->call[index];
    const EffectCheckFunction *callee = &roots->function[roots->node[call.target].function];
    if (call.protocol == EFFECT_CALL_WORKER_SPAWN || call.protocol == EFFECT_CALL_MAIN_SPAWN ||
        (call.target == callee->result && !call.default_result)) return false;
    if (call.fixed_effects) return effect_check_control_merge(roots, output, call.target);
    return effect_check_suspend_substitute(roots, output, index, call.target);
}

static uint64_t effect_suspend_word(EffectSuspendContract contract, uint32_t word) {
    uint64_t terms = contract.bits[word];
    if (!word) terms &= ~UINT64_C(3);
    if (word + 1 == effect_suspend_words(contract.parameters)) {
        uint32_t used = 2 + 2 * (contract.parameters % 32);
        terms &= UINT64_MAX >> (64 - used);
    }
    return terms;
}

typedef struct EffectSuspendInput {
    uint32_t term, parameter;
    bool contents;
} EffectSuspendInput;

static EffectSuspendInput effect_suspend_take(EffectSuspendContract contract, uint32_t word, uint64_t *terms) {
    XR_DCHECK(*terms != 0, "A suspension input has a pending term");
    uint32_t term = word * 64 + (uint32_t)__builtin_ctzll(*terms) - 2;
    *terms &= *terms - 1;
    bool contents = term >= contract.parameters;
    return (EffectSuspendInput){term, contents ? term - contract.parameters : term, contents};
}

static uint32_t effect_suspend_formal(const EffectCheckFunction *function, EffectSuspendInput input) {
    return (input.contents ? function->contents : function->first) + input.parameter;
}

/* Applied calls use only caller values. A partial function reference can
 * instead query the bound of a formal that was not captured. */
static uint32_t effect_suspend_actual(const EffectCheckedRoots *roots, const EffectCheckCall *call,
    EffectSuspendInput input) {
    XR_DCHECK(input.parameter < call->count, "A supplied argument names a caller value");
    uint32_t value = roots->argument[call->first + input.parameter];
    return input.contents ? effect_check_actual_contents(roots, value) : value;
}

/* Joins the functions that VALUE of the callee stands for, in terms of the
 * arguments of the call INDEX, into OUTPUT of the caller. */
static bool effect_check_suspend_substitute(EffectCheckedRoots *roots, uint32_t output, uint32_t index,
    uint32_t value) {
    EffectCheckCall call = roots->call[index];
    EffectSuspendContract contract = effect_suspend_contract(roots, value);
    bool changed = effect_check_suspend_merge(roots, output,
        (EffectSuspendEdge){value, index, UINT32_MAX, UINT32_MAX}, contract, false, false);
    for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
        uint64_t terms = effect_suspend_word(contract, w);
        while (terms) {
            EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
            if (input.parameter < call.count) {
                uint32_t source = effect_suspend_actual(roots, &call, input);
                changed |= effect_check_suspend_merge(roots, output,
                    (EffectSuspendEdge){source, index, input.parameter, UINT32_MAX},
                    effect_suspend_contract(roots, source), true, false);
            } else if (call.protocol == 1) {
                const EffectCheckFunction *callee = &roots->function[roots->node[value].function];
                uint8_t bound = roots->node[effect_suspend_formal(callee, input)].suspend_bound;
                for (uint32_t bit = 0; bit < 2; ++bit) {
                    if (!(bound & (1u << bit)) || roots->node[output].suspend_distance[bit] == 0) continue;
                    effect_check_suspend_seed(roots, output, (uint8_t)(1u << bit), call.instruction);
                    roots->node[output].suspend_call[bit] = index;
                    roots->node[output].suspend_parameter[bit] = input.parameter;
                    changed = true;
                }
            }
        }
    }
    return changed;
}

static bool effect_check_evaluate(EffectCheckedRoots *roots, uint32_t node) {
    bool changed = false;
    EffectCheckNode *result = &roots->node[node];
    uint32_t root = roots->function[result->function].root;
    uint8_t access_denied = result->access_denied;
    for (uint32_t a = result->aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        const EffectCheckAlias *alias = &roots->alias[a];
        if (alias->suspension)
            changed |= effect_check_suspend_merge(roots, node,
                (EffectSuspendEdge){alias->source, UINT32_MAX, UINT32_MAX, alias->instruction},
                effect_suspend_contract(roots, alias->source), true, alias->dispatch_legality);
        else if (alias->dispatch_legality || (node != root && alias->callable_origin))
            changed |= effect_check_package_dispatch_merge(roots, node, alias->source);
    }
    for (uint32_t c = result->calls; c != UINT32_MAX; c = roots->call[c].next) {
        const EffectCheckCall *call = &roots->call[c];
        const EffectCheckNode *source = &roots->node[call->target];
        /* Hidden accesses follow physical execution even if a callable
         * conversion supplies the effect bound at this site. */
        if (node == root && call->protocol == 2 && call->target == roots->function[source->function].root)
            access_denied |= source->access_denied;
        changed |= effect_check_suspend_apply(roots, node, c);
    }
    for (uint32_t w = result->captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        changed |= effect_check_suspend_substitute(roots, node, roots->captured_write[w].call,
            roots->captured_write[w].source);
    changed |= access_denied != result->access_denied;
    result->access_denied = access_denied;
    return changed;
}
