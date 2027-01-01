/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_effect_fixture.h - Effects of one artifact, solved again or read
 *
 * KEY CONCEPT:
 *   A solution made here is independent of the one that admitted the source.
 */
#ifndef XIR_EFFECT_FIXTURE_H
#define XIR_EFFECT_FIXTURE_H
#include "xir/xxir_internal.h"

typedef struct XirEffectRead {
    XrXirStatus status;
    XrXirFunctionEffects control;
    XrXirEffectWitness suspend_witness;
} XirEffectRead;

static inline XrXirStatus xir_fixture_effects(const XrXirArtifact *artifact, XrXirEffects **output) {
    return xir_compile_verify_receiving_effects_input(&artifact->context,
        (XirEffectInput){&artifact->module, artifact->construction, NULL}, NULL, output, NULL);
}

static inline XirEffectRead xir_fixture_effect_read(const XrXirCompileContext *context,
    const XrXirEffects *effects, uint32_t function) {
    XirEffectRead read = {0};
    read.status = xir_effects_declaration_read(context, effects, function, &read.control, &read.suspend_witness);
    return read;
}
#endif // XIR_EFFECT_FIXTURE_H
