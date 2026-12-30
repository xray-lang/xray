/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_refinement.inc.c - Conversion deltas on owned effect equations
 *
 * KEY CONCEPT:
 *   Source normalization updates an existing physical value's conversion.
 *   Constants and formal leaves remain equation inputs.
 */
XR_FUNC XrXirStatus xir_effects_construction_types(const XrXirCompileContext *memory,
    const XrXirEffects *effects,uint32_t function,const XrXirTypes *types,const XrXirFunction *body) {
    EffectCheckedRoots *roots = effects ? effects->checked_roots : NULL;
    if (!roots || !xir_effects_prepared_execution(effects) ||
        !xir_effects_context_matches(memory,effects,effects->count) || function >= roots->templates ||
        !types || !body) return XR_XIR_BAD_STRUCTURE;
    EffectCheckFunction row = roots->function[function];
    if (body->parameter_count != row.parameters || body->instruction_count != row.values-row.parameters)
        return XR_XIR_BAD_STRUCTURE;
    if (effect_check_type_masks(roots,function,types,body,true)) roots->refinement_dirty = true;
    return XR_XIR_OK;
}

XR_FUNC XrXirStatus xir_effects_construction_conversion(const XrXirCompileContext *memory,
    const XrXirEffects *effects,uint32_t function,uint32_t instruction,const XirEffectConversion *conversion) {
    EffectCheckedRoots *roots = effects ? effects->checked_roots : NULL;
    if (!roots || !xir_effects_prepared_execution(effects) ||
        !xir_effects_context_matches(memory,effects,effects->count) || function >= roots->templates ||
        !conversion || (conversion->operation != XR_XIR_COPY && conversion->operation != XR_XIR_FUNCTION_WEAKEN) ||
        (conversion->root_mask & ~XR_XIR_CALLABLE_ROOT_FACTS)) return XR_XIR_BAD_STRUCTURE;
    EffectCheckFunction row = roots->function[function];
    if (instruction >= row.values-row.parameters) return XR_XIR_BAD_STRUCTURE;
    EffectCheckNode *node = &roots->node[row.first+row.parameters+instruction];
    if (!node->conversion) return XR_XIR_BAD_STRUCTURE;
    bool weaken = conversion->operation == XR_XIR_FUNCTION_WEAKEN;
    uint8_t kind = weaken ? EFFECT_CHECK_CONVERSION_WEAKEN : EFFECT_CHECK_CONVERSION_COPY;
    uint8_t bound = weaken ? effect_root_node_mask(conversion->root_mask) : 0;
    bool may_suspend = weaken && conversion->may_suspend;
    if ((!node->refined_conversion && !weaken && !node->weaken) ||
        (node->refined_conversion == kind && node->bound == bound && node->suspend_bound == may_suspend)) return XR_XIR_OK;
    node->refined_conversion = kind;
    node->bound = bound;
    node->suspend_bound = may_suspend;
    roots->refinement_dirty = true;
    return XR_XIR_OK;
}

static void effect_refinement_conversion(EffectCheckedRoots *roots,uint32_t function,
    uint32_t value,const EffectCheckNode *source) {
    EffectCheckFunction row = roots->function[function];
    uint8_t bound = source->bound, suspend_bound = source->suspend_bound;
    bool weaken = source->refined_conversion == EFFECT_CHECK_CONVERSION_WEAKEN;
    uint32_t id = row.first+value;
    EffectCheckNode *node = &roots->node[id];
    /* Only originally callable COPY/WEAKEN nodes accept conversion deltas.
     * Generic storage erasure belongs to other nodes and remains intact. */
    node->weaken = node->erased = weaken;
    node->bound = bound;
    node->suspend_bound = suspend_bound;
    node->root_seed = 0;
    effect_check_seed(roots,id,bound,(XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_INDIRECT,
        value-row.parameters,UINT32_MAX,UINT32_MAX,0});
    bool precise_suspend = node->restricted || row.default_callback;
    for (uint32_t a = node->aliases; a != UINT32_MAX; a = roots->alias[a].next) {
        roots->alias[a].root = !weaken;
        roots->alias[a].suspension = !weaken || precise_suspend;
    }
    node->suspend_seed = 0;
    if (weaken && !precise_suspend && suspend_bound)
        effect_check_suspend_seed(roots,id,suspend_bound,value-row.parameters);
}

/* The type of what the declaration's node SOURCE stands for was refined. A
 * fact that the type still allows keeps the witness it was recorded with. */
static void effect_refinement_type_mask(EffectCheckedRoots *roots,uint32_t id,
    const EffectCheckNode *source,uint32_t instruction) {
    EffectCheckNode *node = &roots->node[id];
    if (!source->refined_type_mask) return;
    node->type_mask = source->type_mask;
    if (!node->type_bound) return;
    node->root_seed &= node->type_mask;
    effect_check_seed(roots,id,node->type_mask,(XrXirRootEffectWitness){XR_XIR_ROOT_CAUSE_INDIRECT,
        instruction,UINT32_MAX,UINT32_MAX,0});
}

/* Derived unions are disposable. Their original constants and formal leaves
 * were recorded by the same producers, including generic instantiation and
 * capture ownership discharge. The SCC solver consumes those inputs and the
 * existing numeric dependency edges. */
static void effect_suspend_reset(EffectCheckedRoots *roots) {
    for (uint32_t f = 0; f < roots->functions; ++f) {
        EffectCheckFunction row = roots->function[f];
        for (uint32_t id = row.first; id <= row.last; ++id) {
            EffectCheckNode *node = &roots->node[id];
            uint64_t *suspension = effect_check_suspend_bits(roots,id);
            memset(suspension, 0, (size_t)effect_suspend_words(row.parameters) * sizeof(*suspension));
            suspension[0] = node->suspend_seed;
            uint32_t bit = node->suspend_parameter_seed;
            if (bit) suspension[bit/64] |= UINT64_C(1) << (bit%64);
            for (uint32_t b = 0; b < 2; ++b) {
                bool seed = !!(node->suspend_seed & (1u << b));
                node->suspend_reason[b] = seed ? id : UINT32_MAX;
                node->suspend_call[b] = node->suspend_parameter[b] = UINT32_MAX;
                node->suspend_instruction[b] = node->suspend_order[b] = seed ? node->suspend_seed_instruction[b] : UINT32_MAX;
                node->suspend_distance[b] = seed ? 0 : UINT32_MAX;
            }
        }
        for (uint32_t p = 0; p < row.parameters; ++p) {
            uint32_t bit = roots->node[row.first+p].suspend_parameter_seed;
            if (bit) effect_check_suspend_bits(roots,row.root)[bit/64] |= UINT64_C(1) << (bit%64);
        }
    }
}

static void effect_refinement_reset(EffectCheckedRoots *roots) {
    effect_suspend_reset(roots);
    for (uint32_t f = 0; f < roots->functions; ++f) {
        EffectCheckFunction row = roots->function[f];
        for (uint32_t id = row.first; id <= row.last; ++id) {
            EffectCheckNode *node = &roots->node[id];
            uint64_t *bits = effect_check_bits(roots,id);
            memset(bits,0,(size_t)effect_root_words(row.parameters)*sizeof(*bits));
            bits[0] = node->root_seed;
            uint32_t bit = node->parameter_seed;
            if (bit) bits[bit/64] |= UINT64_C(1) << (bit%64);
            for (uint32_t b = 0; b < EFFECT_ROOT_FACTS; ++b) {
                bool seed = (node->root_seed & (1u << b)) != 0;
                if (!seed && node->reason[b] != UINT32_MAX)
                    roots->root_witnesses[id][b] = (XrXirRootEffectWitness){0};
                node->reason[b] = seed ? id : UINT32_MAX;
            }
            node->closed = 0;
            node->access_denied = node->access_seed;
            node->component = UINT32_MAX;
        }
    }
}

XR_FUNC XrXirStatus xir_effects_construction_close(const XrXirCompileContext *memory,
    const XrXirEffects *borrowed,XrCompileRequestControl *control) {
    if (!xir_effects_prepared_execution(borrowed) ||
        !xir_effects_context_matches(memory,borrowed,borrowed->count)) return XR_XIR_BAD_STRUCTURE;
    XrXirEffects *effects = (XrXirEffects *)borrowed;
    EffectCheckedRoots *roots = effects->checked_roots;
    if (!roots->refinement_dirty) return XR_XIR_OK;
    for (uint32_t f = 0; f < roots->functions; ++f) {
        EffectCheckFunction row = roots->function[f], declaration = roots->function[row.declaration];
        for (uint32_t v = 0; v < row.values; ++v) {
            const EffectCheckNode *source = &roots->node[declaration.first+v];
            const EffectCheckNode *contents = &roots->node[declaration.contents+v];
            uint32_t instruction = v < row.parameters ? UINT32_MAX : v-row.parameters;
            if (source->refined_conversion) effect_refinement_conversion(roots,f,v,source);
            effect_refinement_type_mask(roots,row.first+v,source,instruction);
            effect_refinement_type_mask(roots,row.contents+v,contents,instruction);
            if (v >= row.parameters) continue;
            /* A closure whose captures are not at hand is held to these. */
            if (source->refined_type_mask && !source->cell) roots->node[row.first+v].bound = source->type_mask;
            if (contents->refined_type_mask && !source->cell) roots->node[row.contents+v].bound = contents->type_mask;
        }
    }
    effect_refinement_reset(roots);
    EffectCheckBuild build = {.memory=memory,.roots=roots,.control=control};
    XrXirStatus status = effect_check_effect_projection(&build);
    xr_compile_resources_free(build.application_index);
    if (status == XR_XIR_OK) status = effect_check_cell_roles(&build);
    if (status == XR_XIR_OK) status = effect_check_close(&build);
    if (status == XR_XIR_OK) status = effect_checked_project(memory,effects);
    if (status == XR_XIR_OK) roots->refinement_dirty = false;
    return status;
}
