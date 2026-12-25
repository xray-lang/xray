/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_batch_internal.h - One immutable input, independently executed roots
 *
 * KEY CONCEPT:
 *   Complete current artifact admission belongs to this synchronous operation.
 *   Each root retains its full closure admission and ordinary bounded execution.
 */
#ifndef XXIR_CTFE_BATCH_INTERNAL_H
#define XXIR_CTFE_BATCH_INTERNAL_H
#include "xxir_ctfe.h"
typedef struct XirCtfeBatchRequest {
    const XrXirArtifact *artifact;
    const uint32_t *functions;
    uint32_t count;
    XrXirTarget target;
    uint8_t checked_identity[32];
    XrXirCtfeLimits limits;
    uint32_t call_depth;
    const uint64_t *steps; /* of each root, or NULL for the ones of `limits` */
} XirCtfeBatchRequest;
/* Input and function storage remain immutable and do not overlap output.
 * All roots have zero runtime arguments. Every root receives its own original
 * steps/frame/output/depth limits; the finite compiler memory owner is shared and
 * never renewed. No callbacks, native code or stored validation hint enter.
 * Output has count canonical Unit slots. Any failure restores every slot. */
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_batch(const XirCtfeBatchRequest *request,XrCompileRequestControl *control,
    XrXirValue *output);
/* The index starts at UINT32_MAX. A root-local failure reports its actual
 * selection without retrying. Global admission and success preserve it. */
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_batch_at(const XirCtfeBatchRequest *request,XrCompileRequestControl *control,
    XrXirValue *output,uint32_t *failed_index);
struct XirCtfeFrameScope;
/* The private frames and borrowed roots are rechecked before any evaluation. */
XR_FUNC XrXirCtfeStatus xir_ctfe_scoped_batch_at(const XirCtfeBatchRequest *request,
    const struct XirCtfeFrameScope *scope, XrCompileRequestControl *control,
    XrXirValue *output, uint32_t *failed_index);
#endif // XXIR_CTFE_BATCH_INTERNAL_H
