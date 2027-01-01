/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_container.c - Types whose values have a container in them
 */
#include "xty_container.h"
#include "xty_move_only.h"

#define CONTAINER_DEPTH 128u

static bool has_container(const XrXirContainerQuery *query, XrXirType type, uint32_t depth) {
    if (type == XR_XIR_JSON_VALUE || depth == CONTAINER_DEPTH) return true;
    if (xr_xir_type_is_parameter(type)) return !query->open || query->open(query->context, type);
    const XrXirTypeNode *node = xr_xir_type_node(query->types, type);
    if (!node) return false;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
        return true;
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        return has_container(query, node->element, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (has_container(query, node->parameters[p].type, depth + 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL:
        if (xr_xir_type_is_class(query->types, type)) return false;
        if (xr_xir_type_move_only(query->types, type) != XR_XIR_UNIT) return true;
        for (uint32_t f = 0; f < node->nominal.field_count; ++f)
            if (has_container(query, node->nominal.fields[f], depth + 1)) return true;
        return false;
    default:
        return false;
    }
}

XR_FUNC bool xr_xir_type_has_container(const XrXirContainerQuery *query, XrXirType type) {
    return has_container(query, type, 0);
}
