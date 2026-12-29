/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_summary.inc.c - Owned projections of numeric semantic control facts
 *
 * KEY CONCEPT:
 *   The shared numeric owner produces every control fact and cause.
 *   Each row owns the facts and their first cause together. Neither can
 *   outlive the other or refer back to the instruction storage.
 */
typedef struct EffectControlRow {
    XrXirFunctionEffects facts;
    XrXirEffectWitness witness;
    XrXirRootEffectWitness root_witnesses[XR_XIR_ROOT_CHAIN_PINNED + 1];
} EffectControlRow;

typedef struct EffectControlSummary {
    XrCompileResources *resources;
    uint32_t functions;
} EffectControlSummary;

_Static_assert(_Alignof(EffectControlSummary) >= _Alignof(EffectControlRow) &&
    sizeof(EffectControlSummary) % _Alignof(EffectControlRow) == 0, "Control rows must remain aligned");

static const EffectControlRow *effect_control_rows(const EffectControlSummary *summary) {
    return (const EffectControlRow *)(summary + 1);
}
