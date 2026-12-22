/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_effect_control_internal.h - Owned projections of numeric semantic summaries
 *
 * KEY CONCEPT:
 *   Numeric ROOT equations produce control facts and causes once.
 *   Retained projections own values independently of all body storage.
 */
#ifndef XXIR_EFFECT_CONTROL_INTERNAL_H
#define XXIR_EFFECT_CONTROL_INTERNAL_H

#include "xxir.h"

typedef struct EffectControlSummary EffectControlSummary;
struct XrXirEffects;
XR_FUNC void xir_effect_control_free(EffectControlSummary *summary);

typedef struct XirSuspendCauseStep {
    uint32_t function, instruction, callee, parameter;
    bool terminal, parameter_dependency, suspending;
} XirSuspendCauseStep;
typedef XrXirStatus (*XirSuspendCauseVisitor)(void *, const XirSuspendCauseStep *);
/* Consumers borrow the immutable numeric owner only during this call. The trace
 * starts at one call of the function, or at its nearest cause when INSTRUCTION
 * is UINT32_MAX. An instruction that is not a known suspending call has none. */
XR_FUNC XrXirStatus xir_effects_suspend_trace(const struct XrXirEffects *effects,
    uint32_t function, uint32_t instruction, XirSuspendCauseVisitor visit, void *context, XrCompileRequestControl *control);

/* What one instruction may do to its task. */
typedef enum XirInstructionEffect {
    XIR_INSTRUCTION_SUSPENDS = 1,
    XIR_INSTRUCTION_OPEN = 2, /* It may suspend, because not every target is known. */
    XIR_INSTRUCTION_SPAWNS = 4
} XirInstructionEffect;

#endif // XXIR_EFFECT_CONTROL_INTERNAL_H
