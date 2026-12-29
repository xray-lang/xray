/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_outcomes.inc.c - Sole Final ownership of public effect outcomes
 *
 * KEY CONCEPT:
 *   Construction moves the actual allocations once. Published reads cannot
 *   recover provisional fields or borrow a constructor's mutable inventory.
 */
static bool effect_outcomes_empty(const EffectFinalOutcomes *outcomes) {
    return !outcomes->resources && !outcomes->count && !outcomes->owns_formulas &&
        !outcomes->control_summary && !outcomes->root_witnesses && !outcomes->contracts;
}

static bool effect_outcomes_ready(const XrXirEffects *effects, const EffectFinalOutcomes *records) {
    const EffectControlSummary *summary = records->control_summary;
    return summary && summary->resources == effects->resources && summary->functions == effects->count &&
        records->root_witnesses && records->contracts;
}

/* Shape rejects invalid requests. Fresh receiving verification separately
 * compares all current Input fields and every reconstructed result row. */
static const EffectFinalOutcomes *effect_final_outcomes(const XrXirEffects *effects) {
    if (!effects || !effects->checked_roots ||
        effects->outcomes_owner || !effect_outcomes_empty(&effects->outcomes_work)) return NULL;
    const EffectFinalOutcomes *final=effects->final_outcomes;
    if (!final || final->resources!=effects->resources || final->count!=effects->count ||
        !final->count || !effect_outcomes_ready(effects, final))
        return NULL;
    return final;
}

/* Only a live constructor can read the control rows before publication. */
static const EffectFinalOutcomes *effect_control_read(const XrXirEffects *effects) {
    if (!effects || !effects->outcomes_owner) return effect_final_outcomes(effects);
    const EffectFinalOutcomes *records = &effects->outcomes_work;
    return !effects->final_outcomes && effect_outcomes_ready(effects, records) ? records : NULL;
}

/* All fallible work precedes the ownership move. No allocation or callback
 * separates the last current-input comparison from the only public owner. */
static XrXirStatus effect_outcomes_publish(const XrXirCompileContext *work,
    const XrXirModule *source,XrXirEffects *effects) {
    if (!xir_effects_context_matches(work,effects,source?source->function_count:0) ||
        !effects->checked_roots || effects->final_outcomes ||
        !effects->outcomes_owner) return XR_XIR_BAD_STRUCTURE;
    EffectFinalOutcomes *records=&effects->outcomes_work;
    if (records->resources || records->count || !effect_outcomes_ready(effects, records))
        return XR_XIR_BAD_STRUCTURE;

    EffectFinalOutcomes *final=effects->outcomes_owner;
    *final=*records;final->resources=effects->resources;final->count=effects->count;
    effects->final_outcomes=final;effects->outcomes_owner=NULL;
    *records=(EffectFinalOutcomes){0};
    return XR_XIR_OK;
}

/* Presentation uses the actual dense context only for closed Source bodies.
 * An open generic keeps its original symbolic function namespace. */

/* These public records are a semantic projection of the same immutable ROOT
 * proof. Every output is compared before a receiving trace allocates storage;
 * shape alone never blesses an overwritten permission or cause. */
