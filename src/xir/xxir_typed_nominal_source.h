/* Copyright (c) 2026 Xinglei Xu. MIT License.
 * Source function producers register their declaration once, before binding. */
#ifndef XXIR_TYPED_NOMINAL_SOURCE_H
#define XXIR_TYPED_NOMINAL_SOURCE_H
#include "xxir_typed_nominal.h"
typedef struct XrXirTypedNominalFunctionSource {uint32_t function,declaration;} XrXirTypedNominalFunctionSource;
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_function_source(XrXirTypedBody *,const XrXirTypedNominalFunctionSource *,
    XrCompileRequestControl *,XrXirTypedNominalFunction *);
/* A literal receiver has an exact Checked node-prefix copy and no Source declarations.
 * This receives shapes only; it grants no default or helper permissions. */
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_checked(XrXirTypedBody *,const XrXirModule *,XrCompileRequestControl *);
typedef struct XrXirTypedNominalCallEmission {XrXirInstruction call;uint32_t anchor;} XrXirTypedNominalCallEmission;
/* The mechanical producer records the actual source call coordinate. */
XR_FUNC XrXirStatus xr_xir_typed_body_nominal_call_emitted(XrXirTypedBody *,XrXirTypedBodyUse,const XrXirTypedNominalCallEmission *);
#endif // XXIR_TYPED_NOMINAL_SOURCE_H
