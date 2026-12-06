/*
 * xray - Lightweight typed scripting with native concurrency
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XXIR_PARALLEL_AUTH_H
#define XXIR_PARALLEL_AUTH_H
#include "xxir_declarations.h"
#include <string.h>

static inline bool xir_parallel_declaration(const XrXirModule *module, uint32_t function,
    const char *name, size_t length, bool exported) {
    static const char authority[] = "stdlib-module-v1:module=8:parallel:path=20:parallel/parallel.xr";
    if (!module->declarations || function >= module->function_count) return false;
    const XrXirFunction *body = &module->functions[function];
    if (!body->name || body->name_length < length || memcmp(body->name, name, length) ||
        (body->name_length > length && body->name[length] != '$')) return false;
    const XrXirFunctionIdentity *identity = &module->declarations->functions[function];
    if (!!identity->exported != exported || identity->nominal_owner || identity->capture_owner ||
        identity->module >= module->declarations->module_count) return false;
    const XrXirSourceModule *owner = &module->declarations->modules[identity->module];
    return !owner->lexical_scope && owner->name && owner->name_length == sizeof(authority) - 1 &&
        !memcmp(owner->name, authority, sizeof(authority) - 1);
}
#endif
