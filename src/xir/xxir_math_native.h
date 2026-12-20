/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_math_native.h - Canonical scalar math signatures and standard-module authority
 *
 * KEY CONCEPT:
 *   A full generated free declaration and the owning standard module precede execution.
 */
#ifndef XXIR_MATH_NATIVE_H
#define XXIR_MATH_NATIVE_H
#include "xxir_declarations.h"
#include "../shared/xnative_declaration.h"
#include <string.h>

typedef struct XirMathNativeShape {
    uint32_t id;
    const char *name,*signature;
    uint32_t count;
    bool integer; /* parameters and result are i64 rather than f64 */
} XirMathNativeShape;
static const XirMathNativeShape xir_math_native_shapes[]={
    {XR_NATIVE_CALLABLE_MATH_ABS,"__abs","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_SQRT,"__sqrt","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_POW,"__pow","(base: f64, exp: f64): f64",2,false},
    {XR_NATIVE_CALLABLE_MATH_SIN,"__sin","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_COS,"__cos","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_TAN,"__tan","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_ASIN,"__asin","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_ACOS,"__acos","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_ATAN,"__atan","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_ATAN2,"__atan2","(y: f64, x: f64): f64",2,false},
    {XR_NATIVE_CALLABLE_MATH_LOG,"__log","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_LOG10,"__log10","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_LOG2,"__log2","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_EXP,"__exp","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_RANDOM,"__random","(): f64",0,false},
    {XR_NATIVE_CALLABLE_MATH_RANDOM_INT,"__randomInt","(min: i64, max: i64): i64",2,true},
    {XR_NATIVE_CALLABLE_MATH_SINH,"__sinh","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_COSH,"__cosh","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_TANH,"__tanh","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_HYPOT,"__hypot","(x: f64, y: f64): f64",2,false},
    {XR_NATIVE_CALLABLE_MATH_CBRT,"__cbrt","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_FMOD,"__fmod","(x: f64, y: f64): f64",2,false},
    {XR_NATIVE_CALLABLE_MATH_LOG1P,"__log1p","(x: f64): f64",1,false},
    {XR_NATIVE_CALLABLE_MATH_EXPM1,"__expm1","(x: f64): f64",1,false},
};
enum { XIR_MATH_NATIVE_COUNT=sizeof(xir_math_native_shapes)/sizeof(*xir_math_native_shapes) };
static inline const XirMathNativeShape *xir_math_native_shape(uint32_t id) {
    for(uint32_t n=0;n<XIR_MATH_NATIVE_COUNT;++n)
        if(xir_math_native_shapes[n].id==id)return &xir_math_native_shapes[n];
    return NULL;
}
static inline bool xir_math_native_id(uint32_t id) {
    return xir_math_native_shape(id)!=NULL;
}
static inline bool xir_math_native_random(uint32_t id) {
    return id==XR_NATIVE_CALLABLE_MATH_RANDOM || id==XR_NATIVE_CALLABLE_MATH_RANDOM_INT;
}
static inline bool xir_math_native_signature(uint32_t id,const XrXirType *parameters,
    uint32_t count,XrXirType result,XrXirType error) {
    const XirMathNativeShape *shape=xir_math_native_shape(id);
    const XrNativeCallableDeclaration *native=xr_native_callable_by_id(id);
    if(!shape || !native || native->owner || native->error_e_type ||
        native->ctfe==xir_math_native_random(id) || !native->namespace_id || strcmp(native->namespace_id,"math") ||
        !native->source_path || strcmp(native->source_path,"stdlib/defs/core.def") || !native->member)
        return false;
    const XrNativeMemberDeclaration *member=native->member;
    if(!member->name || strcmp(member->name,shape->name) || !member->signature || strcmp(member->signature,shape->signature) ||
        member->is_public || member->is_method || member->is_static || member->receiver!=XR_NATIVE_RECEIVER_READ ||
        member->operation!=XR_NATIVE_OPERATION_NONE || member->allocation!=XR_NATIVE_ALLOCATION_UNKNOWN ||
        !member->failures || *member->failures || member->ownership!=XR_NATIVE_RESULT_OWNERSHIP_OWNED ||
        member->parameter_count!=shape->count || count!=shape->count || (!!parameters!=!!count) ||
        (!!member->parameters!=!!count) || error!=XR_XIR_NEVER ||
        member->result!=(shape->integer?XR_NATIVE_TERM_I64:XR_NATIVE_TERM_F64) ||
        result!=(shape->integer?XR_XIR_I64:XR_XIR_F64)) return false;
    for(uint32_t p=0;p<count;++p) {
        if(member->parameters[p].type!=(shape->integer?XR_NATIVE_TERM_I64:XR_NATIVE_TERM_F64) ||
            member->parameters[p].optional || member->parameters[p].variadic ||
            parameters[p]!=(shape->integer?XR_XIR_I64:XR_XIR_F64)) return false;
    }
    return true;
}
static inline bool xir_math_native_scope(const XrXirDeclarations *declarations,
    uint32_t function,uint32_t count) {
    static const char identity[]="stdlib-module-v1:module=4:math:path=12:math/math.xr";
    if(!declarations || !declarations->functions || !declarations->modules || function>=count) return false;
    uint32_t owner=declarations->functions[function].module;
    if(owner>=declarations->module_count) return false;
    const XrXirSourceModule *module=declarations->modules+owner;
    return module->name && module->name_length==sizeof(identity)-1 && !module->lexical_scope &&
        !memcmp(module->name,identity,sizeof(identity)-1);
}
#endif // XXIR_MATH_NATIVE_H
