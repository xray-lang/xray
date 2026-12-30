/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effects.h - Owned control facts derived from verified XIR
 */
#ifndef XXIR_EFFECTS_H
#define XXIR_EFFECTS_H
#include "xxir.h"
typedef enum XrXirEffect { XR_XIR_EFFECT_NONE, XR_XIR_EFFECT_UNKNOWN, XR_XIR_EFFECT_MAY } XrXirEffect;
typedef struct XrXirFunctionEffects {
    XrXirEffect suspend;
    /* Every suspension term depends on an actual parameter or its contents. */
    bool suspend_conditional;
} XrXirFunctionEffects;

typedef enum XrXirEffectCause {
    XR_XIR_EFFECT_CAUSE_NONE, XR_XIR_EFFECT_CAUSE_SUSPEND,
    XR_XIR_EFFECT_CAUSE_INDIRECT, XR_XIR_EFFECT_CAUSE_CALL
} XrXirEffectCause;
typedef struct XrXirEffectWitness {
    XrXirEffectCause cause;
    uint32_t instruction, callee, distance;
} XrXirEffectWitness;

typedef struct XrXirEffects XrXirEffects;
/* Construction owns temporary compiler memory and retains current input.
 * Success publishes into an empty output; every failure preserves it. */
XR_FUNC XrXirStatus xr_xir_compile_effects_analyze(const XrXirArtifact *artifact, XrXirEffects **output);
/* Every query returns independent numeric values. Invalid queries carry an
 * explicit status; NONE witnesses have a zero cause in an admitted result. */
typedef struct XrXirEffectFacts {
    XrXirStatus status;
    XrXirFunctionEffects control;
    XrXirEffectWitness suspend_witness;
} XrXirEffectFacts;
XR_FUNC XrXirEffectFacts xr_xir_effects_read(const XrXirEffects *effects,uint32_t function);
/* Read only the published control of this Checked function. Failure
 * preserves the caller's output. */
XR_FUNC XrXirStatus xr_xir_checked_control(const XrXirArtifact *, uint32_t function, XrXirFunctionEffects *output);
XR_FUNC void xr_xir_compile_effects_free(XrXirEffects *effects);
#endif // XXIR_EFFECTS_H
