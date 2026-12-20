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
    XrXirEffect suspend, throws;
    /* Every suspension term depends on an actual parameter or its contents. */
    bool suspend_conditional;
    /* Host revocation or Task.checkCancelled() can cancel without suspending. */
    bool sync_cancel;
} XrXirFunctionEffects;

typedef enum XrXirEffectCause {
    XR_XIR_EFFECT_CAUSE_NONE, XR_XIR_EFFECT_CAUSE_SUSPEND,
    XR_XIR_EFFECT_CAUSE_INDIRECT, XR_XIR_EFFECT_CAUSE_CALL
} XrXirEffectCause;
typedef struct XrXirEffectWitness {
    XrXirEffectCause cause;
    uint32_t instruction, callee, distance;
} XrXirEffectWitness;

/* requires_pinned: the body reaches code that runs only on a thread of its
 * own. The root and main tasks have one, so with requires_root it adds no
 * requirement; a pinned task has one without the root execution. */
typedef struct XrXirRootEffects { bool requires_root, unresolved, requires_pinned; } XrXirRootEffects;
typedef enum XrXirRootEffectCause {
    XR_XIR_ROOT_CAUSE_NONE, XR_XIR_ROOT_CAUSE_MUTABLE_SLOT,
    XR_XIR_ROOT_CAUSE_NON_SENDABLE_CONST, XR_XIR_ROOT_CAUSE_INITIALIZER,
    XR_XIR_ROOT_CAUSE_INDIRECT, XR_XIR_ROOT_CAUSE_REQUIREMENT,
    XR_XIR_ROOT_CAUSE_CALL, XR_XIR_ROOT_CAUSE_CLEANUP,
    XR_XIR_ROOT_CAUSE_PARAMETER, XR_XIR_ROOT_CAUSE_CONTEXT_CALL,
    XR_XIR_ROOT_CAUSE_CELL_ACCESS, XR_XIR_ROOT_CAUSE_CELL_PARAMETER,
    XR_XIR_ROOT_CAUSE_NATIVE, XR_XIR_ROOT_CAUSE_MAIN_SPAWN
} XrXirRootEffectCause;
typedef struct XrXirRootEffectWitness {
    XrXirRootEffectCause cause;
    uint32_t instruction, callee, slot, distance;
} XrXirRootEffectWitness;
typedef struct XrXirEffects XrXirEffects;
typedef struct XrXirRootCauseTrace XrXirRootCauseTrace;
typedef struct XrXirRootCauseStep {
    uint32_t function, instruction, callee, slot, distance;
    XrXirRootEffectCause cause;
} XrXirRootCauseStep;
/* Construction owns temporary compiler memory and retains current input.
 * Success publishes into an empty output; every failure preserves it. */
XR_FUNC XrXirStatus xr_xir_compile_effects_analyze(const XrXirArtifact *artifact, XrXirEffects **output);
/* Every query returns independent numeric values. Invalid queries carry an
 * explicit status; NONE witnesses have a zero cause in an admitted result. */
typedef struct XrXirEffectFacts {
    XrXirStatus status;
    XrXirFunctionEffects control;
    XrXirRootEffects root;
    XrXirEffectWitness suspend_witness;
    XrXirRootEffectWitness root_witness,unresolved_witness,pinned_witness;
} XrXirEffectFacts;
XR_FUNC XrXirEffectFacts xr_xir_effects_read(const XrXirEffects *effects,uint32_t function);
/* Read the final facts already owned by this Checked artifact. Function and
 * witness ordinals belong to its own module. No borrowed storage escapes. */
XR_FUNC XrXirEffectFacts xr_xir_checked_effects_read(const XrXirArtifact *, uint32_t function);
/* Copy every existing cause chain into one independent owner on the same
 * compiler memory owner. Invalid/occupied outputs remain intact. */
XR_FUNC XrXirStatus xr_xir_compile_root_cause_trace_copy(
    const XrXirCompileContext *context, const XrXirEffects *effects,
    uint32_t function, XrXirRootCauseTrace **output);
/* Returned values borrow only the trace, which may outlive all input owners. */
XR_FUNC const XrXirRootEffects *xr_xir_root_cause_trace_facts(const XrXirRootCauseTrace *trace);
/* A trace holds one chain per root fact. An absent chain writes zero;
 * invalid trace/chain/count arguments leave count untouched. */
typedef enum XrXirRootChain {
    XR_XIR_ROOT_CHAIN_ROOT, XR_XIR_ROOT_CHAIN_UNRESOLVED, XR_XIR_ROOT_CHAIN_PINNED
} XrXirRootChain;
XR_FUNC const XrXirRootCauseStep *xr_xir_root_cause_trace_steps(
    const XrXirRootCauseTrace *trace, XrXirRootChain chain, uint32_t *count);
XR_FUNC void xr_xir_compile_root_cause_trace_free(XrXirRootCauseTrace *trace);
XR_FUNC void xr_xir_compile_effects_free(XrXirEffects *effects);
#endif // XXIR_EFFECTS_H
