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
            uint32_t contents = function->contents + p, bit = roots->node[contents].suspend_parameter_seed;
            if (!bit) continue;
            effect_check_suspend_bits(roots, contents)[bit / 64] &= ~(UINT64_C(1) << (bit % 64));
            roots->node[contents].suspend_parameter_seed = 0;
            effect_check_suspend_seed(roots, contents, UINT32_MAX, XIR_WAIT_FUNCTION);
        }
    }
    return XR_XIR_OK;
}

/* Only execution aliases and actual call substitutions transfer suspension. */
typedef struct EffectSuspendEdge {
    uint32_t source, call, parameter, instruction;
} EffectSuspendEdge;

static bool effect_check_suspend_reason(EffectCheckedRoots *roots, uint32_t target, EffectSuspendEdge edge) {
    const EffectCheckNode *source = &roots->node[edge.source];
    EffectCheckNode *to = &roots->node[target];
    uint32_t call = edge.call, distance = source->suspend_distance;
    if (distance == UINT32_MAX || (call != UINT32_MAX && distance == UINT32_MAX - 1)) return false;
    distance += call != UINT32_MAX;
    uint32_t order = call != UINT32_MAX ? roots->call[call].instruction :
        edge.instruction != UINT32_MAX ? edge.instruction : source->suspend_order;
    if (distance > to->suspend_distance || (distance == to->suspend_distance && order >= to->suspend_order))
        return false;
    to->suspend_order = order;
    to->suspend_distance = distance;
    to->suspend_reason = edge.source;
    to->suspend_call = call;
    to->suspend_parameter = edge.parameter;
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
    EffectSuspendEdge edge, EffectSuspendContract contract, bool formula) {
    uint32_t source = edge.source;
    bool changed = effect_check_control_merge(roots, target, source);
    /* A written function type decides alone, whatever stands behind it. That
     * its functions keep to it is checked where they are written. */
    if (roots->node[target].wait != EFFECT_WAIT_OPEN || effect_check_after_suspension(roots, target,
            edge.call != UINT32_MAX ? roots->call[edge.call].instruction : edge.instruction)) return changed;
    XR_DCHECK(!formula || roots->node[source].function == roots->node[target].function,
        "Only local values can copy a suspension formula without substitution");
    uint64_t *to = effect_check_suspend_bits(roots, target);
    uint32_t words = formula ? effect_suspend_words(contract.parameters) : 1;
    for (uint32_t w = 0; w < words; ++w) {
        uint64_t value = contract.bits[w];
        if (!formula) value &= EFFECT_SUSPENDS;
        changed |= (to[w] | value) != to[w];
        to[w] |= value;
    }
    if (contract.bits[0] & EFFECT_SUSPENDS) changed |= effect_check_suspend_reason(roots, target, edge);
    return changed;
}

static bool effect_check_suspend_substitute(EffectCheckedRoots *, uint32_t, uint32_t, uint32_t);
static bool effect_check_suspend_apply(EffectCheckedRoots *roots, uint32_t output, uint32_t index) {
    EffectCheckCall call = roots->call[index];
    const EffectCheckFunction *callee = &roots->function[roots->node[call.target].function];
    if (call.protocol == EFFECT_CALL_WORKER_SPAWN || call.protocol == EFFECT_CALL_MAIN_SPAWN ||
        (call.target == callee->result && !call.default_result)) return false;
    if (call.fixed_effects || call.declared) return effect_check_control_merge(roots, output, call.target);
    return effect_check_suspend_substitute(roots, output, index, call.target);
}

static uint64_t effect_suspend_word(EffectSuspendContract contract, uint32_t word) {
    uint64_t terms = contract.bits[word];
    if (!word) terms &= ~EFFECT_SUSPENDS;
    if (word + 1 == effect_suspend_words(contract.parameters)) {
        uint32_t used = 1 + 2 * (contract.parameters % 32);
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
    uint32_t term = word * 64 + (uint32_t)__builtin_ctzll(*terms) - effect_suspend_bit(0);
    *terms &= *terms - 1;
    bool contents = term >= contract.parameters;
    return (EffectSuspendInput){term, contents ? term - contract.parameters : term, contents};
}

static uint32_t effect_suspend_formal(const EffectCheckFunction *function, EffectSuspendInput input) {
    return (input.contents ? function->contents : function->first) + input.parameter;
}

/* The caller's value for a formal that the call supplies. */
static uint32_t effect_suspend_actual(const EffectCheckedRoots *roots, const EffectCheckCall *call,
    EffectSuspendInput input) {
    XR_DCHECK(input.parameter < call->count, "A supplied argument names a caller value");
    uint32_t value = roots->argument[call->first + input.parameter];
    return input.contents ? effect_check_actual_contents(roots, value) : value;
}

/* What the type of the function value that CALL makes says of the function that
 * a later call passes for the formal PARAMETER. */
static EffectWait effect_suspend_later(const EffectCheckedRoots *roots, const EffectCheckCall *call, uint32_t parameter) {
    const XrXirTypes *types = roots->terms ? &roots->terms->types : roots->borrowed_types;
    const XrXirTypeNode *made = xr_xir_callable_signature(types, roots->node[call->output].type);
    uint32_t position = parameter - call->count;
    return made && position < made->parameter_count ?
        effect_type_wait(types, made->parameters[position].type) : EFFECT_WAIT_DECLARED;
}

/* Joins the functions that VALUE of the callee stands for, in terms of the
 * arguments of the call INDEX, into OUTPUT of the caller. */
static bool effect_check_suspend_substitute(EffectCheckedRoots *roots, uint32_t output, uint32_t index,
    uint32_t value) {
    EffectCheckCall call = roots->call[index];
    EffectSuspendContract contract = effect_suspend_contract(roots, value);
    bool changed = effect_check_suspend_merge(roots, output,
        (EffectSuspendEdge){value, index, UINT32_MAX, UINT32_MAX}, contract, false);
    for (uint32_t w = 0; w < effect_suspend_words(contract.parameters); ++w) {
        uint64_t terms = effect_suspend_word(contract, w);
        while (terms) {
            EffectSuspendInput input = effect_suspend_take(contract, w, &terms);
            if (input.parameter < call.count) {
                uint32_t source = effect_suspend_actual(roots, &call, input);
                changed |= effect_check_suspend_merge(roots, output,
                    (EffectSuspendEdge){source, index, input.parameter, UINT32_MAX},
                    effect_suspend_contract(roots, source), true);
            } else if (call.protocol == 1 && roots->node[output].wait == EFFECT_WAIT_OPEN &&
                roots->node[output].suspend_distance != 0 &&
                effect_suspend_later(roots, &call, input.parameter) == EFFECT_WAIT_DECLARED) {
                effect_check_suspend_seed(roots, output, call.instruction, XIR_WAIT_FUNCTION);
                roots->node[output].suspend_call = index;
                roots->node[output].suspend_parameter = input.parameter;
                changed = true;
            }
        }
    }
    return changed;
}

static bool effect_check_evaluate(EffectCheckedRoots *roots, uint32_t node) {
    bool changed = false;
    EffectCheckNode *result = &roots->node[node];
    const uint32_t root = roots->function[result->function].root;
    uint8_t access_denied = result->access_denied;
    for (uint32_t a = result->aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        const EffectCheckAlias *alias = &roots->alias[a];
        if (alias->suspension)
            changed |= effect_check_suspend_merge(roots, node,
                (EffectSuspendEdge){alias->source, UINT32_MAX, UINT32_MAX, alias->instruction},
                effect_suspend_contract(roots, alias->source), true);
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
