/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_equations.inc.c - Apply control and execution requirements
 *
 * KEY CONCEPT:
 *   Call substitution, instruction queries and cause traces use the same
 *   parameter order and the same mapping from formals to caller values.
 */

static XrXirStatus effect_check_cell_roles(EffectCheckBuild *build) {
    EffectCheckedRoots *roots = build->roots;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        const EffectCheckFunction *function = &roots->function[f];
        for (uint32_t p = 0; p < function->parameters; ++p) {
            const EffectCheckNode *node = &roots->node[function->first + p];
            uint32_t bit = function->parameters + p + EFFECT_ROOT_FACTS, suspend = function->parameters + p + 2;
            bool cell = (effect_check_bits(roots, function->first + p)[bit / 64] &
                (UINT64_C(1) << (bit % 64))) != 0;
            if (cell && (node->cell_use & 1u) && (node->cell_use & 6u)) return XR_XIR_BAD_TYPE;
            if (cell && (node->cell_use & 4u) && (node->cell_use & 3u)) return XR_XIR_BAD_TYPE;
            if (cell && (node->cell_use & 1u)) {
                effect_check_bits(roots, function->first + p)[bit / 64] &= ~(UINT64_C(1) << (bit % 64));
                roots->node[function->first + p].parameter_seed = 0;
                roots->node[function->first + p].origin = XR_XIR_CELL_ORIGIN_OWNED;
                roots->node[function->first + p].bound = 0;
            }
            if (cell && !(node->cell_use & 1u) && p >= function->capture_count) {
                uint64_t *contents = effect_check_suspend_bits(roots, function->contents + p);
                contents[suspend / 64] &= ~(UINT64_C(1) << (suspend % 64));
                roots->node[function->contents + p].suspend_parameter_seed = 0;
                effect_check_suspend_seed(roots, function->contents + p,
                    roots->node[function->contents + p].suspend_bound, UINT32_MAX);
            }
            roots->node[function->first + p].closed = node->cell_use == 1 ? 0 : node->bound;
        }
    }
    return XR_XIR_OK;
}

static bool effect_check_merge(EffectCheckedRoots *roots, uint32_t target, uint32_t source) {
    const EffectCheckFunction *function = &roots->function[roots->node[target].function];
    uint64_t *to = effect_check_bits(roots, target), *from = effect_check_bits(roots, source);
    bool changed = false;
    uint8_t origin = roots->node[target].origin | roots->node[source].origin;
    if (origin != roots->node[target].origin) {
        roots->node[target].origin = origin;
        changed = true;
    }
    if (roots->node[source].deferred && !roots->node[target].deferred) {
        roots->node[target].deferred = true;
        changed = true;
    }
    for (uint32_t w = 0; w < function->words; ++w) {
        uint64_t combined = to[w] | from[w];
        changed |= combined != to[w];
        to[w] = combined;
    }
    for (uint32_t bit = 0; bit < EFFECT_ROOT_FACTS; ++bit)
        if ((from[0] & (UINT64_C(1) << bit)) && roots->node[target].reason[bit] == UINT32_MAX)
            roots->node[target].reason[bit] = source;
    return changed;
}

/* Discharge only the dependency on the callback's single scoped Cell. New
 * facts discovered by the solver retain the ordinary closed callable bound. */
static bool effect_check_scoped_callback(EffectCheckedRoots *roots, const EffectCheckCall *call, uint64_t term) {
    if (!call->protected_callback || term != 1) return false;
    const EffectCheckFunction *callback = &roots->function[call->protected_callback - 1];
    const EffectCheckNode *node = &roots->node[callback->root];
    if (callback->parameters != 1 || callback->words != 1) return false;
    uint64_t cell = UINT64_C(1) << (EFFECT_ROOT_FACTS + callback->parameters);
    return !node->deferred &&
        !node->access_denied && !node->access_open && !(effect_check_bits(roots, callback->root)[0] & ~cell);
}
static bool effect_check_apply(EffectCheckedRoots *roots, uint32_t output, const EffectCheckCall *call) {
    if (call->fixed_effects) return false;
    const EffectCheckFunction *callee = &roots->function[roots->node[call->target].function];
    uint64_t *to = effect_check_bits(roots, output), *from = effect_check_bits(roots, call->target);
    uint64_t constant = from[0] & EFFECT_ROOT_MASK;
    bool changed = (to[0] | constant) != to[0];
    if (roots->node[call->target].deferred && !roots->node[output].deferred) {
        roots->node[output].deferred = true;
        changed = true;
    }
    to[0] |= constant;
    for (uint32_t bit = 0; bit < EFFECT_ROOT_FACTS; ++bit)
        if ((constant & (UINT64_C(1) << bit)) && roots->node[output].reason[bit] == UINT32_MAX)
            roots->node[output].reason[bit] = call->target;
    for (uint32_t w = 0; w < callee->words; ++w) {
        uint64_t terms = from[w];
        if (!w) terms &= ~(uint64_t)EFFECT_ROOT_MASK;
        while (terms) {
            uint32_t low = (uint32_t)__builtin_ctzll(terms);
            terms &= terms - 1;
            uint64_t bit = (uint64_t)w * 64 + low - EFFECT_ROOT_FACTS;
            if (bit >= (uint64_t)callee->parameters * 3) continue;
            uint32_t parameter = (uint32_t)(bit % callee->parameters);
            if (parameter >= call->count) {
                if (call->protocol == 1) {
                    if (effect_check_invocation_class_cell(call, callee->parameters, bit)) continue;
                    uint64_t mask = bit < callee->parameters ? EFFECT_ROOT_UNRESOLVED :
                        bit < (uint64_t)callee->parameters * 2 ? EFFECT_ROOT_REQUIRED :
                        roots->node[callee->contents + parameter].bound;
                    if (!mask) continue;
                    changed |= (to[0] | mask) != to[0];
                    effect_check_derived_seed(roots, output, (uint32_t)mask, (XrXirRootEffectWitness){
                        bit < callee->parameters ? XR_XIR_ROOT_CAUSE_PARAMETER :
                            bit < (uint64_t)callee->parameters * 2 ? XR_XIR_ROOT_CAUSE_CELL_PARAMETER : XR_XIR_ROOT_CAUSE_INDIRECT,
                        call->instruction, callee->declaration, parameter, 0});
                }
                continue;
            }
            if (effect_check_scoped_callback(roots, call, bit)) continue;
            uint32_t actual = roots->argument[call->first + parameter];
            if (bit >= (uint64_t)callee->parameters * 2) actual = effect_check_actual_contents(roots, actual);
            changed |= effect_check_merge(roots, output, actual);
        }
    }
    return changed;
}

/* Suspension equations share the ROOT graph and its component schedule. Only
 * execution aliases and actual call substitutions transfer this property. */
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

/* Bits 0 and 1 are unconditional. The next two runs name the formals and
 * their contents. The wider authority equation shares the storage stride,
 * so stop at the last suspension word and discard padding. */
static uint32_t effect_suspend_words(uint32_t parameters) {
    return parameters / 32 + 1;
}

static bool effect_check_suspend_merge(EffectCheckedRoots *roots, uint32_t target,
    EffectSuspendEdge edge, bool formula) {
    uint32_t source = edge.source;
    if (effect_check_after_suspension(roots, target,
        edge.call != UINT32_MAX ? roots->call[edge.call].instruction : edge.instruction))
        return effect_check_control_merge(roots, target, source);
    const EffectCheckFunction *function = &roots->function[roots->node[target].function];
    uint64_t *to = effect_check_suspend_bits(roots, target);
    const uint64_t *from = effect_check_suspend_bits(roots, source);
    bool changed = false;
    uint32_t words = formula ? effect_suspend_words(function->parameters) : 1;
    changed |= effect_check_package_dispatch_merge(roots, target, source);
    for (uint32_t w = 0; w < words; ++w) {
        uint64_t value = from[w];
        if (!formula) value &= 3u;
        changed |= (to[w] | value) != to[w];
        to[w] |= value;
    }
    for (uint32_t bit = 0; bit < 2; ++bit)
        if (from[0] & (UINT64_C(1) << bit))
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

static uint64_t effect_suspend_word(const uint64_t *bits, uint32_t parameters, uint32_t word) {
    uint64_t terms = bits[word];
    if (!word) terms &= ~UINT64_C(3);
    if (word + 1 == effect_suspend_words(parameters)) {
        uint32_t used = 2 + 2 * (parameters % 32);
        terms &= UINT64_MAX >> (64 - used);
    }
    return terms;
}

typedef struct EffectSuspendInput {
    uint32_t term, parameter, source;
} EffectSuspendInput;

/* The solver and its readers must substitute the same value, including
 * captured cell contents. A missing actual retains the formal's bound. */
static EffectSuspendInput effect_suspend_take(const EffectCheckedRoots *roots,
    const EffectCheckFunction *function, const EffectCheckCall *call, uint32_t word, uint64_t *terms) {
    XR_DCHECK(*terms != 0, "A suspension input has a pending term");
    uint32_t term = word * 64 + (uint32_t)__builtin_ctzll(*terms) - 2;
    *terms &= *terms - 1;
    bool contents = term >= function->parameters;
    uint32_t parameter = contents ? term - function->parameters : term;
    uint32_t source = (contents ? function->contents : function->first) + parameter;
    if (call && parameter < call->count) {
        source = roots->argument[call->first + parameter];
        if (contents) source = effect_check_actual_contents(roots, source);
    }
    return (EffectSuspendInput){term, parameter, source};
}

/* Joins the functions that VALUE of the callee stands for, in terms of the
 * arguments of the call INDEX, into OUTPUT of the caller. */
static bool effect_check_suspend_substitute(EffectCheckedRoots *roots, uint32_t output, uint32_t index,
    uint32_t value) {
    EffectCheckCall call = roots->call[index];
    const EffectCheckFunction *callee = &roots->function[roots->node[value].function];
    bool changed = effect_check_suspend_merge(roots, output,
        (EffectSuspendEdge){value, index, UINT32_MAX, UINT32_MAX}, false);
    const uint64_t *from = effect_check_suspend_bits(roots, value);
    for (uint32_t w = 0; w < effect_suspend_words(callee->parameters); ++w) {
        uint64_t terms = effect_suspend_word(from, callee->parameters, w);
        while (terms) {
            EffectSuspendInput input = effect_suspend_take(roots, callee, &call, w, &terms);
            if (input.parameter < call.count) {
                changed |= effect_check_suspend_merge(roots, output,
                    (EffectSuspendEdge){input.source, index, input.parameter, UINT32_MAX}, true);
            } else if (call.protocol == 1) {
                uint8_t bound = roots->node[input.source].suspend_bound;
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
    uint32_t root = roots->function[roots->node[node].function].root;
    for (uint32_t a = roots->node[node].aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        const EffectCheckAlias *alias = &roots->alias[a];
        if (alias->suspension)
            changed |= effect_check_suspend_merge(roots, node,
                (EffectSuspendEdge){alias->source, UINT32_MAX, UINT32_MAX, alias->instruction}, true);
        else if (alias->dispatch_legality || (node != root && alias->callable_origin))
            changed |= effect_check_package_dispatch_merge(roots, node, alias->source);
    }
    for (uint32_t c = roots->node[node].calls; c != UINT32_MAX; c = roots->call[c].next)
        changed |= effect_check_suspend_apply(roots, node, c);
    for (uint32_t w = roots->node[node].captured_writes; w != UINT32_MAX; w = roots->captured_write[w].next)
        changed |= effect_check_suspend_substitute(roots, node, roots->captured_write[w].call,
            roots->captured_write[w].source);
    for (uint32_t e = roots->node[node].aliases; e != UINT32_MAX; e = roots->alias[e].next)
        if (roots->alias[e].root) changed |= effect_check_merge(roots, node, roots->alias[e].source);
    for (uint32_t c = roots->node[node].calls; c != UINT32_MAX; c = roots->call[c].next)
        changed |= effect_check_apply(roots, node, &roots->call[c]);
    uint8_t mask = roots->node[node].closed | (uint8_t)(effect_check_bits(roots, node)[0] & EFFECT_ROOT_MASK);
    uint8_t access_denied = roots->node[node].access_denied;
    if (node == root && roots->node[node].access_open) access_denied |= EFFECT_ACCESS_UNKNOWN;
    if (roots->node[node].deferred) mask |= EFFECT_ROOT_UNRESOLVED;
    for (uint32_t a = roots->node[node].aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        if (!roots->alias[a].root) continue;
        const EffectCheckNode *source = &roots->node[roots->alias[a].source];
        mask |= source->closed;
    }
    for (uint32_t b = roots->node[node].bindings; b != UINT32_MAX; b = roots->binding[b].next) {
        uint32_t source = roots->binding[b].source;
        uint8_t actual = roots->node[source].closed;
        mask |= actual;
        if (roots->node[node].capture_contents) {
            uint64_t before = effect_check_bits(roots, node)[0];
            effect_check_derived_seed(roots, node, actual,
                (XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_INDIRECT, 0, UINT32_MAX, UINT32_MAX, 0});
            changed |= before != effect_check_bits(roots, node)[0];
        }
    }
    for (uint32_t c = roots->node[node].calls; c != UINT32_MAX; c = roots->call[c].next) {
        EffectCheckCall call = roots->call[c];
        EffectCheckFunction callee = roots->function[roots->node[call.target].function];
        if (call.target==callee.root && node==root && call.protocol==2)
            access_denied |= roots->node[call.target].access_denied;
        if (call.fixed_effects) continue;
        const uint64_t *bits = effect_check_bits(roots, call.target);
        mask |= (uint8_t)(bits[0] & EFFECT_ROOT_MASK);
        if (roots->node[call.target].deferred) mask |= EFFECT_ROOT_UNRESOLVED;
        for (uint64_t p = 0; p < (uint64_t)callee.parameters * 3; ++p) {
            uint64_t bit = p + EFFECT_ROOT_FACTS;
            if (!(bits[bit / 64] & (UINT64_C(1) << (bit % 64)))) continue;
            uint32_t parameter = (uint32_t)(p % callee.parameters);
            if (parameter < call.count) {
                uint32_t source = roots->argument[call.first + parameter];
                if (p >= (uint64_t)callee.parameters * 2) source = effect_check_actual_contents(roots, source);
                if (!effect_check_scoped_callback(roots, &call, p)) mask |= roots->node[source].closed;
            } else if (call.protocol == 1) {
                if (effect_check_invocation_class_cell(&call, callee.parameters, p)) continue;
                mask |= roots->node[p >= (uint64_t)callee.parameters * 2 ?
                    callee.contents + parameter : callee.first + parameter].bound;
            }
        }
    }
    changed |= mask != roots->node[node].closed || access_denied != roots->node[node].access_denied;
    roots->node[node].access_denied = access_denied;
    roots->node[node].closed = mask;
    return changed;
}
