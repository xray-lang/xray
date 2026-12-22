/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_math_eval_internal.h - Shared pure math results
 *
 * KEY CONCEPT:
 *   Pure native frames use identical binary64 operations and canonical output in VM, C and CTFE.
 */
#ifndef XXIR_MATH_EVAL_INTERNAL_H
#define XXIR_MATH_EVAL_INTERNAL_H
#include "../shared/xnative_registry.h"
#include "xxir_value.h"
#include "xxir_float.h"
#include "../shared/xr_math_host_ops.h"
#include <math.h>
#include <string.h>

/* Evaluates the operation a registered f64 entry names. Its symbol selects one
 * of the operations the runtime function of that name also uses. */
static inline XrXirRunStatus xir_math_native_evaluate(const XrNativeEntry *entry,const XrXirValue *arguments,
    uint32_t count,XrXirValue *output) {
    if(!entry || count!=entry->parameter_count || (count&&!arguments) || !output ||
        output->type || output->reserved || output->payload)return XR_XIR_RUN_BAD_ARTIFACT;
    for(uint32_t p=0;p<count;++p)
        if(arguments[p].reserved || arguments[p].type!=(uint32_t)XR_XIR_F64)return XR_XIR_RUN_BAD_ARTIFACT;
    double x=0.0,y=0.0,result=0.0;
    if(count)memcpy(&x,&arguments[0].payload,sizeof(x));
    if(count>1)memcpy(&y,&arguments[1].payload,sizeof(y));
#define XR_MATH_CTFE_CALL_1(name) name(x)
#define XR_MATH_CTFE_CALL_2(name) name(x,y)
#define XR_MATH_CTFE_CALL(tag, name, arity) \
    if(count==arity && !strcmp(entry->symbol,"xrt_f64_" #name)) result=XR_MATH_CTFE_CALL_##arity(name); else
    XR_MATH_HOST_OPERATIONS(XR_MATH_CTFE_CALL) return XR_XIR_RUN_BAD_ARTIFACT;
#undef XR_MATH_CTFE_CALL
#undef XR_MATH_CTFE_CALL_2
#undef XR_MATH_CTFE_CALL_1
    uint64_t bits,canonical=0;memcpy(&bits,&result,sizeof(bits));
    if(xr_xir_float_convert(64,64,bits,&canonical)!=XR_XIR_NUMERIC_OK)return XR_XIR_RUN_BAD_ARTIFACT;
    *output=(XrXirValue){XR_XIR_F64,0,0};memcpy(&output->payload,&canonical,sizeof(canonical));
    return XR_XIR_RUN_OK;
}
#endif // XXIR_MATH_EVAL_INTERNAL_H
