/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_owner_type.c - What a value of a type owns, and who can see it end
 *
 * KEY CONCEPT:
 *   A class, a handle and a function value each have an identity. Everything
 *   else is storage, and an aggregate is what its parts are.
 */
#include "xxir_owner_type.h"
#include "../types/xty_nominal.h"

/* A type is met where the program uses it or inside a declaration, whose own
 * type parameters stand for arguments that the walk visits by themselves. */
enum { OWNER_USED = 1, OWNER_DECLARED = 2 };
typedef struct OwnerWalk {
    const XrXirTypes *types;
    uint32_t *seen, *queue, count;
    uint32_t place; /* Where the type under work was met. */
    XrXirOwnerKind kind;
    bool borrowed;
} OwnerWalk;

static void owner_walk_storage(OwnerWalk *walk) {
    if (walk->kind == XR_XIR_OWNER_NONE) walk->kind = XR_XIR_OWNER_STORAGE;
}

static void owner_walk_type(OwnerWalk *walk, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(walk->types, type);
    if (!node) {
        if (type == XR_XIR_BUFFER_STORAGE || type == XR_XIR_ERROR ||
            (xr_xir_type_is_parameter(type) && walk->place == OWNER_USED)) walk->kind = XR_XIR_OWNER_IDENTITY;
        else if (xr_xir_type_is_owned(walk->types, type)) owner_walk_storage(walk);
        return;
    }
    uint32_t index = (uint32_t) type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (walk->seen[index] & walk->place) return;
    walk->seen[index] |= walk->place;
    walk->queue[walk->count++] = index * 2 + (walk->place == OWNER_DECLARED);
}

static void owner_walk_nominal(OwnerWalk *walk, const XrXirNominalType *nominal, XrXirType type) {
    const XrXirNominalTable *table = walk->types->nominals;
    const XrXirNominalNativeRecord *native = xr_xir_nominal_native_record(walk->types, type);
    if (xr_xir_type_is_class(walk->types, type) || (native && !nominal->field_count && !xr_xir_type_is_enum(walk->types, type))) {
        walk->kind = XR_XIR_OWNER_IDENTITY;
        return;
    }
    for (uint32_t f = 0; f < nominal->field_count; ++f) owner_walk_type(walk, nominal->fields[f]);
    if (nominal->field_count || !table || !table->declarations) return;
    const XrXirNominalDeclaration *declaration = &table->declarations[nominal->declaration];
    for (uint32_t a = 0; a < nominal->argument_count; ++a) owner_walk_type(walk, nominal->arguments[a]);
    walk->place = OWNER_DECLARED;
    for (uint32_t f = 0; f < declaration->field_count; ++f) owner_walk_type(walk, declaration->fields[f].type);
}

static void owner_walk_node(OwnerWalk *walk, uint32_t index) {
    const XrXirTypeNode *node = &walk->types->nodes[index];
    switch (node->kind) {
    case XR_XIR_TYPE_SLICE: case XR_XIR_TYPE_MUT_SLICE: case XR_XIR_TYPE_PTR: case XR_XIR_TYPE_MUT_PTR:
        walk->borrowed = true;
        return;
    case XR_XIR_TYPE_ARRAY: case XR_XIR_TYPE_MAP: case XR_XIR_TYPE_SET:
        owner_walk_storage(walk);
        owner_walk_type(walk, node->element);
        if (node->kind == XR_XIR_TYPE_MAP) owner_walk_type(walk, node->result);
        return;
    case XR_XIR_TYPE_NULLABLE: case XR_XIR_TYPE_FIXED_ARRAY:
        owner_walk_type(walk, node->element);
        return;
    case XR_XIR_TYPE_TUPLE: case XR_XIR_TYPE_DATA_UNION:
        for (uint32_t p = 0; p < node->parameter_count; ++p) owner_walk_type(walk, node->parameters[p].type);
        return;
    case XR_XIR_TYPE_NOMINAL:
        owner_walk_nominal(walk, &node->nominal, (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + index));
        return;
    case XR_XIR_TYPE_CALLABLE:
        if (node->flags & XR_XIR_CALLABLE_C_ABI) return;
        break;
    default: break;
    }
    walk->kind = XR_XIR_OWNER_IDENTITY;
}

XR_FUNC XrXirOwnerKind xr_xir_type_owner_kind(const XrXirTypes *types, XrXirType type, uint32_t *work) {
    OwnerWalk walk = {.types = types, .seen = work, .queue = work ? work + types->count : NULL, .place = OWNER_USED};
    owner_walk_type(&walk, type);
    for (uint32_t i = 0; i < walk.count && !walk.borrowed; ++i) {
        walk.place = walk.queue[i] % 2 ? OWNER_DECLARED : OWNER_USED;
        owner_walk_node(&walk, walk.queue[i] / 2);
    }
    while (walk.count) {
        walk.seen[walk.queue[--walk.count] / 2] = 0;
        walk.queue[walk.count] = 0;
    }
    return walk.borrowed ? XR_XIR_OWNER_BORROWED : walk.kind;
}
