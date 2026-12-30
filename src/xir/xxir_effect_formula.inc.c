/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_formula.inc.c - Ordered terms of a checked declaration
 */

/* The interface owns canonical parameter terms. A deferred function cannot be
 * consumed as a closed Program effect before its symbolic dependencies link. */
static XrXirStatus effect_checked_formula_contexts(const XrXirCompileContext *memory,
    const EffectCheckedRoots *roots, uint32_t function, uint32_t node, uint8_t **output, bool *unknown) {
    EffectCheckFunction body = roots->function[function];
    uint32_t expressions = body.last - body.first + 1, instructions = body.values - body.parameters;
    if ((uint64_t)expressions * sizeof(uint32_t) > SIZE_MAX) return XR_XIR_BUDGET;
    XrXirStatus status = XR_XIR_OK;
    uint8_t *contexts = NULL;
    /* A nonzero link records a visit, including after dequeue. The last
     * entry points to itself until another local expression is appended. */
    uint32_t *next = xir_compile_calloc(memory, expressions, sizeof(*next), &status);
    if (!next) return status;
    contexts = instructions ? xir_compile_calloc(memory, instructions, 1, &status) : NULL;
    if (instructions && !contexts) goto done;
    uint32_t head = node - body.first, tail = head;
    next[head] = head + 1;
    for (;;) {
        uint32_t current = body.first + head;
        const EffectCheckNode *row = &roots->node[current];
        for (uint32_t c = row->calls; c != UINT32_MAX; c = roots->call[c].next) {
            EffectCheckCall call = roots->call[c];
            if (!roots->node[call.target].deferred) continue;
            if ((call.protocol == 2 || call.protocol == EFFECT_CALL_MAIN_SPAWN) &&
                call.instruction < instructions)
                contexts[call.instruction] = 1;
            else *unknown = true;
        }
        for (uint32_t a = row->aliases; a != UINT32_MAX; a = roots->alias[a].next) {
            if (!roots->alias[a].root) continue;
            uint32_t source = roots->alias[a].source;
            if (source < body.first || source > body.last) {
                status = XR_XIR_BAD_STRUCTURE;
                goto done;
            }
            uint32_t local = source - body.first;
            if (!roots->node[source].deferred || next[local]) continue;
            next[tail] = local + 1;
            tail = local;
            next[tail] = tail + 1;
        }
        if (head == tail) break;
        head = next[head] - 1;
    }
    for (uint32_t p = 0; p < body.pending_count; ++p) {
        EffectCheckPending pending = roots->pending[body.pending_first + p];
        if (effect_check_pending_bound(&pending) || (!next[pending.node - body.first] &&
            (pending.result == UINT32_MAX || !next[pending.result - body.first]))) continue;
        if (pending.kind == EFFECT_CHECK_REQUIREMENT && pending.instruction < instructions)
            contexts[pending.instruction] = 1;
        else *unknown = true;
    }
    *output = contexts;
    contexts = NULL;
done:
    xr_compile_resources_free(next);
    xr_compile_resources_free(contexts);
    return status;
}

static XrXirStatus effect_checked_root_formula(const XrXirCompileContext *memory,
    const EffectCheckedRoots *roots, uint32_t function, XrXirRootFormula *output) {
    if (!xir_compile_context_valid(memory) || !roots || roots->resources != memory->resources ||
        function >= roots->functions || !output || output->constant_mask || output->term_count || output->terms)
        return XR_XIR_BAD_STRUCTURE;
    const EffectCheckFunction *body = &roots->function[function];
    uint32_t node = body->root;
    const uint64_t *bits = effect_check_bits(roots, node);
    const uint32_t words = effect_root_words(body->parameters);
    uint64_t count = 0;
    uint32_t formals = 0;
    for (uint32_t w = 0; w < words; ++w) {
        uint64_t terms = effect_root_term_word(bits, w);
        while (terms) {
            uint64_t p = effect_root_take(w, &terms);
            if (p >= (uint64_t)body->parameters * 3) return XR_XIR_BAD_STRUCTURE;
            if (p >= (uint64_t)body->parameters * 2) return XR_XIR_UNRESOLVED;
            formals += p < body->parameters;
            ++count;
        }
    }
    uint8_t *contexts = NULL;
    bool unknown = false;
    XrXirStatus status = roots->node[node].deferred ?
        effect_checked_formula_contexts(memory, roots, function, node, &contexts, &unknown) : XR_XIR_OK;
    if (status != XR_XIR_OK) return status;
    uint32_t instructions = body->values - body->parameters, context_count = 0;
    for (uint32_t i = 0; contexts && i < instructions; ++i) context_count += !!contexts[i];
    count += context_count;
    if (count > UINT32_MAX) { xr_compile_resources_free(contexts); return XR_XIR_OVERFLOW; }
    XrXirRootTerm *terms = count ? xir_compile_calloc(memory, (uint32_t)count, sizeof(*terms), &status) : NULL;
    if (count && !terms) { xr_compile_resources_free(contexts); return status; }
    /* The wire order puts context calls between ordinary and Cell terms. */
    uint32_t formal = 0, context = formals, cell = formals + context_count;
    for (uint32_t w = 0; w < words; ++w) {
        uint64_t selected = effect_root_term_word(bits, w);
        while (selected) {
            uint64_t p = effect_root_take(w, &selected);
            if (p < body->parameters)
                terms[formal++] = (XrXirRootTerm){XR_XIR_ROOT_TERM_PARAMETER, (uint32_t)p};
            else
                terms[cell++] = (XrXirRootTerm){XR_XIR_ROOT_TERM_CELL_PARAMETER, (uint32_t)(p - body->parameters)};
        }
    }
    for (uint32_t i = 0; contexts && i < instructions; ++i)
        if (contexts[i]) terms[context++] = (XrXirRootTerm){XR_XIR_ROOT_TERM_CONTEXT_CALL, i};
    xr_compile_resources_free(contexts);
    uint32_t mask = effect_root_callable_bits(bits[0]);
    if (unknown || (roots->node[node].deferred && !context_count)) mask |= XR_XIR_CALLABLE_ROOT_UNRESOLVED;
    *output = (XrXirRootFormula){mask, (uint32_t)count, terms};
    return XR_XIR_OK;
}
