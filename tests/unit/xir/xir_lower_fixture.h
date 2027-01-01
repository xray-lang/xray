/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 *
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xir_lower_fixture.h - Lower every function of a checked module
 *
 * KEY CONCEPT:
 *   Compile-time evaluation lowers only what its roots reach.  A test that
 *   looks at the lowered form of a whole module names every function a root;
 *   one that runs a function names that function alone.
 */
#ifndef XIR_LOWER_FIXTURE_H
#define XIR_LOWER_FIXTURE_H
#include "xir/xxir_internal.h"
#include "xir/xxir_ctfe_batch_internal.h"
#include "types/xcompile_memory.h"

static inline XrXirStatus xir_fixture_lower(const XrXirArtifact *checked, const XrXirTarget *target,
    XrCompileRequestControl *control, XrXirArtifact **output, XrXirDiagnostic *diagnostic) {
    uint32_t count = checked ? checked->module.function_count : 0;
    XrXirStatus status = XR_XIR_OK;
    uint32_t *roots = count ? xir_compile_calloc(&checked->context, count, sizeof(*roots), &status) : NULL;
    if (!roots) {
        if (status == XR_XIR_OK) status = XR_XIR_BAD_STRUCTURE;
        if (diagnostic) diagnostic->status = status;
        return status;
    }
    for (uint32_t f = 0; f < count; ++f) roots[f] = f;
    XirCtfeFrameScope scope = {.roots = roots, .count = count};
    status = xir_ctfe_lower_borrow(checked, target, &scope, control, output, diagnostic);
    xr_compile_resources_free(scope.reachable);
    xr_compile_resources_free(roots);
    return status;
}

/* One function of a closed program, lowered for evaluation. */
typedef struct XirFixtureEvaluation {
    uint32_t *root;
    XirCtfeFrameScope scope;
    XrXirArtifact *lowered;
} XirFixtureEvaluation;

static inline void xir_fixture_evaluation_free(XirFixtureEvaluation *evaluation) {
    xr_xir_compile_artifact_free(evaluation->lowered);
    xr_compile_resources_free(evaluation->scope.reachable);
    xr_compile_resources_free(evaluation->root);
    *evaluation = (XirFixtureEvaluation){0};
}

static inline XrXirStatus xir_fixture_evaluation_new(const XrXirArtifact *closed, uint32_t function,
    XirFixtureEvaluation *evaluation) {
    const XrXirTarget target = XR_XIR_HOST_TARGET;
    XrXirStatus status = XR_XIR_OK;
    *evaluation = (XirFixtureEvaluation){0};
    evaluation->root = xir_compile_calloc(&closed->context, 1, sizeof(*evaluation->root), &status);
    if (!evaluation->root) return status;
    *evaluation->root = function;
    evaluation->scope = (XirCtfeFrameScope){.roots = evaluation->root, .count = 1};
    status = xir_ctfe_lower_borrow(closed, &target, &evaluation->scope, NULL, &evaluation->lowered, NULL);
    if (status != XR_XIR_OK) xir_fixture_evaluation_free(evaluation);
    return status;
}

static inline XrXirCtfeStatus xir_fixture_evaluate(const XirFixtureEvaluation *evaluation,
    uint64_t output_bytes, XrXirValue *output) {
    XirCtfeBatchRequest request = {evaluation->lowered, evaluation->root, 1, XR_XIR_HOST_TARGET, {0},
        {XR_XIR_CTFE_MAX_STEPS, XR_XIR_CTFE_MAX_FRAME_BYTES, output_bytes}, XR_XIR_CTFE_MAX_CALL_DEPTH, NULL};
    uint32_t failed = UINT32_MAX;
    memcpy(request.checked_identity, evaluation->lowered->checked_identity, sizeof(request.checked_identity));
    return xir_ctfe_scoped_batch_at(&request, &evaluation->scope, NULL, output, &failed);
}
#endif // XIR_LOWER_FIXTURE_H
