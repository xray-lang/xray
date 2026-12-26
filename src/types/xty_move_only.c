/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_move_only.c - Types whose values cannot be copied
 */
#include "xty_move_only.h"

#define MOVE_ONLY_DEPTH 128u

static XrXirType move_only(const XrXirTypes *types, XrXirType type, uint32_t depth) {
    const XrXirTypeNode *node = depth < MOVE_ONLY_DEPTH ? xr_xir_type_node(types, type) : NULL;
    XrXirType found = XR_XIR_UNIT;
    if (!node) return found;
    switch (node->kind) {
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        return move_only(types, node->element, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; found == XR_XIR_UNIT && p < node->parameter_count; ++p)
            found = move_only(types, node->parameters[p].type, depth + 1);
        return found;
    case XR_XIR_TYPE_NOMINAL: {
        const XrXirNominalTable *table = types->nominals;
        const uint32_t declared = node->nominal.declaration;
        if (!table || declared >= table->count) return found;
        const uint32_t flags = table->declarations ? table->declarations[declared].flags : table->identities[declared].flags;
        const uint32_t kind = table->declarations ? table->declarations[declared].kind : table->identities[declared].kind;
        if (kind == XR_XIR_NOMINAL_CLASS) return found;
        if (flags & XR_XIR_NOMINAL_MOVE_ONLY) return type;
        for (uint32_t a = 0; found == XR_XIR_UNIT && a < node->nominal.argument_count; ++a)
            found = move_only(types, node->nominal.arguments[a], depth + 1);
        return found;
    }
    default:
        return found;
    }
}

XR_FUNC XrXirType xr_xir_type_move_only(const XrXirTypes *types, XrXirType type) {
    return move_only(types, type, 0);
}
