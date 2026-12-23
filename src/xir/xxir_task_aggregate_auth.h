/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_task_aggregate_auth.h - Canonical aggregate signatures over real Tasks
 *
 * KEY CONCEPT:
 *   A complete declaration identifies the leaf. Its actual Array<Task<T,E>>
 *   supplies both result components; a requested result type grants nothing.
 */
#ifndef XXIR_TASK_AGGREGATE_AUTH_H
#define XXIR_TASK_AGGREGATE_AUTH_H
#include "../types/xty_pool.h"
#include "../shared/xnative_declaration.h"
#include <string.h>
static inline bool xir_task_aggregate_native(uint32_t id) {
    return id==XR_NATIVE_OPERATION_TASK_ALL_BEGIN||id==XR_NATIVE_OPERATION_TASK_FIRST_BEGIN;
}
/* The complete Module or arena has already validated the descriptor graph.
 * Native generic binders remain closed; no contextual parameter is invented. */
static inline bool xir_task_aggregate_signature(uint32_t id,const XrXirTypes *types,
    const XrXirType *parameters,uint32_t count,XrXirType result,XrXirType error) {
    bool all=id==XR_NATIVE_OPERATION_TASK_ALL_BEGIN;
    if(!xir_task_aggregate_native(id)||!types||count!=1||!parameters||error!=XR_XIR_NEVER||
        xr_xir_type_span(types,parameters[0])||xr_xir_type_span(types,result))return false;
    const XrXirTypeNode *array=xr_xir_type_node(types,parameters[0]);
    const XrXirTypeNode *input=array&&array->kind==XR_XIR_TYPE_ARRAY?xr_xir_type_node(types,array->element):NULL;
    const XrXirTypeNode *output=xr_xir_type_node(types,result);
    if(!input||input->kind!=XR_XIR_TYPE_TASK||!output||output->kind!=XR_XIR_TYPE_TASK||
        input->result!=output->result)return false;
    if(!all)return output->element==input->element;
    const XrXirTypeNode *values=xr_xir_type_node(types,output->element);
    return values&&values->kind==XR_XIR_TYPE_ARRAY&&values->element==input->element;
}
#endif // XXIR_TASK_AGGREGATE_AUTH_H
