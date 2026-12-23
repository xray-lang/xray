/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XXIR_PARALLEL_AUTH_H
#define XXIR_PARALLEL_AUTH_H
#include "../types/xty_declarations.h"
#include "../types/xty_nominal.h"
#include <string.h>

static inline bool xir_parallel_owned_name(const XrXirModule *module, uint32_t function,
    const char *name, size_t length, bool exported) {
    static const char authority[] = "stdlib-module-v1:module=8:parallel:path=20:parallel/parallel.xr";
    if (!module->declarations || function >= module->function_count) return false;
    const XrXirFunction *body = &module->functions[function];
    if (!body->name || body->name_length < length || memcmp(body->name, name, length) ||
        (body->name_length > length && body->name[length] != '$')) return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    if (!!identity->exported != exported || identity->capture_owner ||
        identity->module >= module->declarations->module_count) return false;
    const XrXirSourceModule *owner = &module->declarations->modules[identity->module];
    return !owner->lexical_scope && owner->name && owner->name_length == sizeof(authority) - 1 &&
        !memcmp(owner->name, authority, sizeof(authority) - 1);
}

static inline bool xir_parallel_declaration(const XrXirModule *module, uint32_t function,
    const char *name, size_t length, bool exported) {
    return xir_parallel_owned_name(module, function, name, length, exported) &&
        !module->declarations->functions[function].nominal_owner;
}

static inline bool xir_parallel_plan_method(const XrXirModule *module, uint32_t function,
    const char *name, size_t length) {
    static const char plan_name[] = "Plan";
    if (!xir_parallel_owned_name(module, function, name, length, true)) return false;
    uint32_t nominal = module->declarations->functions[function].nominal_owner;
    const XrXirNominalTable *types = module->types ? module->types->nominals : NULL;
    if (!nominal || !types || !types->declarations || nominal > types->count) return false;
    const XrXirNominalDeclaration *plan = &types->declarations[nominal - 1];
    return plan->kind == XR_XIR_NOMINAL_CLASS && (plan->flags & XR_XIR_NOMINAL_FINAL) &&
        plan->name.length == sizeof(plan_name) - 1 && plan->name.bytes &&
        !memcmp(plan->name.bytes, plan_name, sizeof(plan_name) - 1);
}
#endif
