/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_ctfe_instance_internal.h - Owned results retain real generic definitions
 *
 * KEY CONCEPT:
 *   A closed instance, its original substitution and one freshly evaluated
 *   result share the original compiler memory owner. Borrowing grants no permission.
 */
#ifndef XXIR_CTFE_INSTANCE_INTERNAL_H
#define XXIR_CTFE_INSTANCE_INTERNAL_H
#include "xxir_ctfe.h"

typedef struct XirCtfeInstanceBatch XirCtfeInstanceBatch;
typedef struct XirCtfeInstanceRequest {
    const XrXirArtifact *checked;
    uint32_t function;
    XrXirTarget target;
    XrXirCtfeLimits limits;
    uint32_t call_depth;
} XirCtfeInstanceRequest;

typedef struct XirCtfeInstanceView {
    const XrXirArtifact *checked,*definition;
    const XrXirTypes *result_types;
    const XrXirTarget *result_target;
    const XrXirValue *value;
    uint32_t instance_function,definition_function;
} XirCtfeInstanceView;

typedef struct XirCtfeInstanceBatchRequest {
    const XrXirArtifact *checked;
    const uint32_t *functions;
    uint32_t count;
    XrXirTarget target;
    XrXirCtfeLimits limits;
    uint32_t call_depth;
} XirCtfeInstanceBatchRequest;

/* Same ownership and admission. The index starts at UINT32_MAX and reports
 * the actual failed selection. Global admission and success preserve it. */
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_instance_batch_at(
    const XirCtfeInstanceBatchRequest *request,XrCompileRequestControl *control,XirCtfeInstanceBatch **output,uint32_t *failed_index);
/* Complete current correspondence is checked once during this synchronous
 * borrow, followed by every real definition and result. All count views must
 * initially be zero; a failure publishes none. No validation hint survives. */
XR_FUNC XrXirCtfeStatus xr_xir_compile_ctfe_instance_batch_views(
    const XirCtfeInstanceBatch *owner,XirCtfeInstanceView *output,uint32_t count, XrCompileRequestControl *control);
XR_FUNC void xr_xir_compile_ctfe_instance_batch_free(XirCtfeInstanceBatch *owner);
#endif // XXIR_CTFE_INSTANCE_INTERNAL_H
