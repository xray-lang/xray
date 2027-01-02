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

typedef enum ContainerUse {
    CONTAINER_KEPT,
    CONTAINER_TRANSFER,
    CONTAINER_OPERAND,
    CONTAINER_BESIDE_REF
} ContainerUse;

static bool has_container(const XrXirContainerQuery *query, XrXirType type, ContainerUse use, uint32_t depth) {
    if (depth == CONTAINER_DEPTH) return true;
    /* An expression takes a JSON value as it reads it. Keeping it or
     * passing it beside a writer still requires an independent value. */
    if (type == XR_XIR_JSON_VALUE) return use == CONTAINER_KEPT || use == CONTAINER_BESIDE_REF;
    if (xr_xir_type_is_parameter(type)) return !query->open || query->open(query->context, type);
    const XrXirTypeNode *node = xr_xir_type_node(query->types, type);
    if (!node) return false;
    /* Two arguments of one call cannot read and write the same inline
     * record, tuple or fixed array, even when its parts are all scalars. */
    if (use == CONTAINER_BESIDE_REF && (node->kind == XR_XIR_TYPE_FIXED_ARRAY || node->kind == XR_XIR_TYPE_TUPLE ||
        xr_xir_type_is_struct(query->types, type))) return true;
    switch (node->kind) {
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
        return use != CONTAINER_TRANSFER;
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        return has_container(query, node->element, use, depth + 1);
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p)
            if (has_container(query, node->parameters[p].type, use, depth + 1)) return true;
        return false;
    case XR_XIR_TYPE_NOMINAL:
        if (xr_xir_type_is_class(query->types, type)) return false;
        if (node->parameter_span && query->once ? query->once(query->context, type) :
            xr_xir_type_move_only(query->types, type) != XR_XIR_UNIT) return true;
        for (uint32_t f = 0; f < node->nominal.field_count; ++f)
            if (has_container(query, node->nominal.fields[f], use, depth + 1)) return true;
        return false;
    default:
        return false;
    }
}

XR_FUNC bool xr_xir_type_has_container(const XrXirContainerQuery *query, XrXirType type) {
    return has_container(query, type, CONTAINER_KEPT, 0);
}

XR_FUNC bool xr_xir_type_needs_transfer(const XrXirContainerQuery *query, XrXirType type) {
    return has_container(query, type, CONTAINER_TRANSFER, 0);
}

XR_FUNC bool xr_xir_type_read_in_place(const XrXirContainerQuery *query, XrXirType type, bool beside_ref) {
    return has_container(query, type, beside_ref ? CONTAINER_BESIDE_REF : CONTAINER_OPERAND, 0);
}
