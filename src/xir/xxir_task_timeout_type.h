/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 */
#ifndef XXIR_TASK_TIMEOUT_TYPE_H
#define XXIR_TASK_TIMEOUT_TYPE_H
#include "../types/xty_nominal.h"
#include "xxir_prelude_identity.h"
#include "../types/xty_pool.h"
#include <string.h>

static inline bool xir_task_timeout_type(const XrXirTypes *types, XrXirType input) {
    const XrXirTypeNode *node = xr_xir_type_node(types,input);
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || node->nominal.argument_count || node->nominal.field_count ||
        !table || node->nominal.declaration >= table->count || (!table->declarations && !table->identities)) return false;
    uint32_t index = node->nominal.declaration;
    const XrXirNominalDeclaration *declaration = table->declarations ? &table->declarations[index] : NULL;
    const XrXirNominalIdentity *identity = declaration ? NULL : &table->identities[index];
    XrXirLiteral module = declaration ? declaration->module : identity->module;
    XrXirLiteral name = declaration ? declaration->name : identity->name;
    const XrXirNominalVariant *variant = declaration ? declaration->variants : identity->variants;
    return (declaration ? declaration->kind : identity->kind) == XR_XIR_NOMINAL_ENUM &&
        (declaration ? declaration->exported : identity->exported) &&
        !(declaration ? declaration->parameter_count : identity->arity) &&
        !(declaration ? declaration->field_count : identity->field_count) &&
        (declaration ? declaration->variant_count : identity->variant_count) == 1 && variant &&
        !variant->field_count && !variant->field_begin && variant->name.bytes &&
        variant->name.length == sizeof("Timeout") - 1 && !memcmp(variant->name.bytes,"Timeout",variant->name.length) &&
        module.bytes && module.length == sizeof(XIR_PRELUDE_CANONICAL) - 1 && !memcmp(module.bytes,XIR_PRELUDE_CANONICAL,module.length) &&
        name.bytes && name.length == sizeof("Timeout") - 1 && !memcmp(name.bytes,"Timeout",name.length);
}

static inline bool xir_task_timeout_error(const XrXirTypes *types, XrXirType input, XrXirType error) {
    if (!xr_xir_error_bound_accepts(types,input,error)) return false;
    if (error == XR_XIR_ERROR) return input == XR_XIR_ERROR;
    const XrXirTypeNode *bound = xr_xir_type_node(types,error);
    if (!bound || bound->kind != XR_XIR_TYPE_UNION) return xir_task_timeout_type(types,error);
    bool has_timeout = false;
    for (uint32_t i = 0; i < bound->parameter_count; ++i) {
        XrXirType member = bound->parameters[i].type;
        if (xir_task_timeout_type(types,member)) has_timeout = true;
        else if (!xr_xir_error_bound_accepts(types,member,input)) return false;
    }
    return has_timeout;
}
#endif
