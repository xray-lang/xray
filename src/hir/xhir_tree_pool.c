/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xhir_tree_pool.c - The constructed types of one program tree
 *
 * KEY CONCEPT:
 *   Equal types have one descriptor, so two expressions have the same type
 *   when their type ids are equal. A descriptor owns its vectors for the life
 *   of the tree; only the table of descriptors moves while it grows.
 */
#include "xhir_tree_internal.h"
#include "../base/xchecks.h"
#include "../types/xcompile_memory.h"
#include "../types/xty_data_union.h"
#include "../types/xty_pool.h"
#include <string.h>

enum { POOL_BLOCK_BYTES = 4096, POOL_DEPTH_LIMIT = 128 };

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XrHirPoolBlock {
    XrHirPoolBlock *next;
    size_t used, size;
    uint64_t bytes[]; /* vectors hold 32-bit fields */
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

static bool pool_fail(XrHirTree *tree, XrCompileResourceStatus status) {
    if (xr_hir_tree_healthy(tree))
        tree->status = status;
    return false;
}

/* A question about types that was refused is an answer. One that ran out of a
 * resource is none, and then the tree has none either. */
XR_FUNC bool xr_hir_pool_answers(XrHirTree *tree, XrXirStatus status) {
    switch (status) {
    case XR_XIR_OK: return true;
    case XR_XIR_OUT_OF_MEMORY: return pool_fail(tree, XR_COMPILE_RESOURCE_OUT_OF_MEMORY);
    case XR_XIR_MEMORY_LIMIT: return pool_fail(tree, XR_COMPILE_RESOURCE_MEMORY_LIMIT);
    case XR_XIR_BUDGET: case XR_XIR_OVERFLOW: return pool_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
    case XR_XIR_CANCELLED: return pool_fail(tree, XR_COMPILE_RESOURCE_CANCELLED);
    case XR_XIR_DEADLINE: return pool_fail(tree, XR_COMPILE_RESOURCE_DEADLINE);
    case XR_XIR_CLOCK_FAILURE: return pool_fail(tree, XR_COMPILE_RESOURCE_CLOCK_FAILURE);
    default: return false;
    }
}

/* Vector storage that never moves. */
static void *pool_vector(XrHirTree *tree, uint32_t count, size_t size) {
    size_t bytes = ((size_t)count * size + sizeof(uint64_t) - 1) & ~(sizeof(uint64_t) - 1);
    XrHirPoolBlock *block = tree->pool_blocks;
    if (!block || block->size - block->used < bytes) {
        size_t room = bytes > POOL_BLOCK_BYTES ? bytes : POOL_BLOCK_BYTES;
        block = NULL;
        XrCompileResourceStatus status =
            xr_compile_resources_calloc(tree->resources, 1, sizeof(*block) + room, (void **)&block);
        if (status != XR_COMPILE_RESOURCE_OK) {
            pool_fail(tree, status);
            return NULL;
        }
        block->size = room;
        block->next = tree->pool_blocks;
        tree->pool_blocks = block;
    }
    void *vector = (char *)block->bytes + block->used;
    block->used += bytes;
    return vector;
}

XR_FUNC void xr_hir_pool_free(XrHirTree *tree) {
    while (tree->pool_blocks) {
        XrHirPoolBlock *next = tree->pool_blocks->next;
        xr_compile_resources_free(tree->pool_blocks);
        tree->pool_blocks = next;
    }
    xr_compile_resources_free(tree->pool_index);
}

static uint32_t pool_slot(const XrHirTree *tree, const XrXirTypeNode *node) {
    uint32_t mask = tree->pool_index_capacity - 1, slot = xr_xir_type_node_hash(node) & mask;
    while (tree->pool_index[slot] && !xr_xir_type_node_same(&tree->pool.nodes[tree->pool_index[slot] - 1], node))
        slot = (slot + 1) & mask;
    return slot;
}

static bool pool_index_grow(XrHirTree *tree) {
    if (tree->pool.count < tree->pool_index_capacity / 2)
        return true;
    /* The number of type ids bounds the table far below an overflow. */
    uint32_t capacity = tree->pool_index_capacity ? tree->pool_index_capacity * 2 : 256, *grown = NULL;
    XrCompileResourceStatus status =
        xr_compile_resources_calloc(tree->resources, capacity, sizeof(*grown), (void **)&grown);
    if (status != XR_COMPILE_RESOURCE_OK)
        return pool_fail(tree, status);
    xr_compile_resources_free(tree->pool_index);
    tree->pool_index = grown;
    tree->pool_index_capacity = capacity;
    for (uint32_t i = 0; i < tree->pool.count; ++i)
        grown[pool_slot(tree, &tree->pool.nodes[i])] = i + 1;
    return true;
}

static uint32_t pool_span(const XrHirTree *tree, const XrXirTypeNode *node) {
    uint32_t span = xr_xir_type_span(&tree->pool, node->element), next = xr_xir_type_span(&tree->pool, node->result);
    span = next > span ? next : span;
    for (uint32_t i = 0; i < xr_xir_type_parameter_slots(node) + node->nominal.argument_count; ++i) {
        uint32_t slots = xr_xir_type_parameter_slots(node);
        next = xr_xir_type_span(&tree->pool,
            i < slots ? node->parameters[i].type : node->nominal.arguments[i - slots]);
        span = next > span ? next : span;
    }
    return span;
}

static bool pool_settle(XrHirTree *tree, XrXirType *type);

/* A function type that is kept says whether a call of it waits, and what its
 * callback parameters do. One that leaves it open gets the plain `fn`, which
 * never waits. */
XR_FUNC XrHirTypeId xr_hir_pool_settled(XrHirTree *tree, XrHirTypeId type) {
    const XrXirTypeNode *node = xr_xir_held_signature(&tree->pool, xr_hir_type_of(type));
    if (!node || xr_xir_callable_settled(&tree->pool, xr_hir_type_of(type)))
        return type;
    const bool nullable = xr_xir_type_is_nullable(&tree->pool, xr_hir_type_of(type));
    XrXirTypeNode settled = *node;
    if (!(settled.flags & XR_XIR_CALLABLE_WAIT))
        settled.flags |= XR_XIR_CALLABLE_NO_SUSPEND;
    type = xr_hir_pool_add_value(tree, settled, NULL);
    return type && nullable ? xr_hir_pool_of(tree, XR_XIR_TYPE_NULLABLE, type) : type;
}

/* The type of a function value. A call through it does not see the function, so
 * each callback parameter says what it does: what `asked`, the type of the
 * place, says of it, or else that it never waits. */
XR_FUNC XrHirTypeId xr_hir_pool_add_value(XrHirTree *tree, XrXirTypeNode node, const XrXirTypeNode *asked) {
    XrXirCallableParameter *kept = NULL;
    for (uint32_t i = 0; i < node.parameter_count; ++i) {
        if (xr_xir_callable_settled(&tree->pool, node.parameters[i].type))
            continue;
        if (!kept) {
            kept = pool_vector(tree, node.parameter_count, sizeof(*kept));
            if (!kept)
                return 0;
            memcpy(kept, node.parameters, node.parameter_count * sizeof(*kept));
            node.parameters = kept;
        }
        const XrXirType place = asked && i < asked->parameter_count ? asked->parameters[i].type : XR_XIR_UNIT;
        if (xr_xir_callable_parameter_takes(&tree->pool, kept[i].type, place))
            kept[i].type = place;
        else if (!pool_settle(tree, &kept[i].type))
            return 0;
    }
    return xr_hir_pool_add(tree, node);
}

static bool pool_settle(XrHirTree *tree, XrXirType *type) {
    if (xr_xir_callable_settled(&tree->pool, *type))
        return true;
    XrHirTypeId settled = xr_hir_pool_settled(tree, xr_hir_type_id(*type));
    *type = settled ? xr_hir_type_of(settled) : *type;
    return settled != 0;
}

/* Settles the parts of a type, except a callback parameter that ends with the
 * call and the cell of a variable. A nullable function is settled with what
 * holds it, as the function alone would be. */
static bool pool_settle_parts(XrHirTree *tree, XrXirTypeNode *node) {
    if ((node->kind != XR_XIR_TYPE_CELL && node->kind != XR_XIR_TYPE_NULLABLE && !pool_settle(tree, &node->element)) || !pool_settle(tree, &node->result))
        return false;
    const bool function = node->kind == XR_XIR_TYPE_CALLABLE;
    uint32_t slots = xr_xir_type_parameter_slots(node), arguments = node->nominal.argument_count;
    bool open = false;
    for (uint32_t i = 0; i < slots && !open; ++i)
        open = function ? !xr_xir_callable_parameter_settled(&tree->pool, &node->parameters[i]) :
            !xr_xir_callable_settled(&tree->pool, node->parameters[i].type);
    if (open) {
        XrXirCallableParameter *kept = pool_vector(tree, slots, sizeof(*kept));
        for (uint32_t i = 0; kept && i < slots; ++i) {
            kept[i] = node->parameters[i];
            if ((!function || !xr_xir_callable_parameter_settled(&tree->pool, &kept[i])) &&
                !pool_settle(tree, &kept[i].type))
                return false;
        }
        node->parameters = kept;
        if (!kept)
            return false;
    }
    open = false;
    for (uint32_t i = 0; i < arguments && !open; ++i)
        open = !xr_xir_callable_settled(&tree->pool, node->nominal.arguments[i]);
    if (open) {
        XrXirType *kept = pool_vector(tree, arguments, sizeof(*kept));
        for (uint32_t i = 0; kept && i < arguments; ++i) {
            kept[i] = node->nominal.arguments[i];
            if (!pool_settle(tree, &kept[i]))
                return false;
        }
        node->nominal.arguments = kept;
        return kept != NULL;
    }
    return true;
}

/* The vectors of `node` are copied, so a caller may pass storage of its own. */
XR_FUNC XrHirTypeId xr_hir_pool_add(XrHirTree *tree, XrXirTypeNode node) {
    if (!xr_hir_tree_healthy(tree) || !pool_settle_parts(tree, &node) || !pool_index_grow(tree))
        return 0;
    uint32_t slot = pool_slot(tree, &node);
    if (tree->pool_index[slot])
        return xr_hir_type_id((XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + tree->pool_index[slot] - 1));
    if (tree->pool.count == XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE) {
        pool_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
        return 0;
    }
    uint32_t slots = xr_xir_type_parameter_slots(&node), arguments = node.nominal.argument_count;
    node.parameter_span = pool_span(tree, &node);
    node.parameters = slots ? node.parameters : NULL;
    node.nominal.arguments = arguments ? node.nominal.arguments : NULL;
    if (slots) {
        XrXirCallableParameter *kept = pool_vector(tree, slots, sizeof(*kept));
        if (!kept)
            return 0;
        memcpy(kept, node.parameters, slots * sizeof(*kept));
        node.parameters = kept;
    }
    if (arguments) {
        XrXirType *kept = pool_vector(tree, arguments, sizeof(*kept));
        if (!kept)
            return 0;
        memcpy(kept, node.nominal.arguments, arguments * sizeof(*kept));
        node.nominal.arguments = kept;
    }
    XrXirTypeNode *row = xr_hir_tree_append(tree, XR_HIR_TABLE_POOL, 1);
    if (!row)
        return 0;
    *row = node;
    tree->pool.nodes = tree->tables[XR_HIR_TABLE_POOL].rows;
    tree->pool_index[slot] = ++tree->pool.count;
    return xr_hir_type_id((XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + tree->pool.count - 1));
}

XR_FUNC XrHirTypeId xr_hir_pool_of(XrHirTree *tree, XrXirTypeKind kind, XrHirTypeId element) {
    return element ? xr_hir_pool_add(tree, (XrXirTypeNode){.kind = kind, .element = xr_hir_type_of(element)}) : 0;
}

XR_FUNC XrHirTypeId xr_hir_pool_pair(XrHirTree *tree, XrXirTypeKind kind, XrHirTypeId element, XrHirTypeId result) {
    return element && result ? xr_hir_pool_add(tree, (XrXirTypeNode){.kind = kind,
        .element = xr_hir_type_of(element), .result = xr_hir_type_of(result)}) : 0;
}

/* An optional of an optional keeps both layers. */
XR_FUNC XrHirTypeId xr_hir_pool_optional(XrHirTree *tree, XrHirTypeId element) {
    return xr_hir_pool_of(tree, XR_XIR_TYPE_NULLABLE, element);
}

XR_FUNC XrHirTypeId xr_hir_pool_nominal(XrHirTree *tree, XrHirDefId definition, XrXirNominalKind kind,
    const XrXirType *arguments, uint32_t count) {
    if (!definition || !xr_hir_tree_healthy(tree))
        return 0;
    XrHirDefinition *row = (XrHirDefinition *)tree->tables[XR_HIR_TABLE_DEFINITIONS].rows + definition - 1;
    if (!row->nominal) {
        XrXirNominalDeclaration *declared = xr_hir_tree_append(tree, XR_HIR_TABLE_NOMINALS, 1);
        XrHirDefId *owner = declared ? xr_hir_tree_append(tree, XR_HIR_TABLE_NOMINAL_DEFINITIONS, 1) : NULL;
        if (!owner)
            return 0;
        declared->kind = kind;
        declared->parameter_count = count;
        *owner = definition;
        row->nominal = tree->tables[XR_HIR_TABLE_NOMINALS].count;
        tree->pool_nominals = (XrXirNominalTable){tree->tables[XR_HIR_TABLE_NOMINALS].rows, row->nominal, NULL};
        tree->pool.nominals = &tree->pool_nominals;
    }
    return xr_hir_pool_add(tree, (XrXirTypeNode){.kind = XR_XIR_TYPE_NOMINAL,
        .nominal = {.declaration = row->nominal - 1, .arguments = arguments, .argument_count = count}});
}

XR_FUNC XrHirDefId xr_hir_pool_definition(const XrHirTree *tree, XrHirTypeId type) {
    const XrXirTypeNode *node = xr_hir_pool_node(tree, type);
    return node && node->kind == XR_XIR_TYPE_NOMINAL ?
        ((const XrHirDefId *)tree->tables[XR_HIR_TABLE_NOMINAL_DEFINITIONS].rows)[node->nominal.declaration] : 0;
}

XR_FUNC const XrXirTypeNode *xr_hir_pool_node(const XrHirTree *tree, XrHirTypeId type) {
    return type ? xr_xir_type_node(&tree->pool, xr_hir_type_of(type)) : NULL;
}

XR_FUNC bool xr_hir_pool_is(const XrHirTree *tree, XrHirTypeId type, XrXirTypeKind kind) {
    const XrXirTypeNode *node = xr_hir_pool_node(tree, type);
    return node && node->kind == (uint32_t)kind;
}

XR_FUNC XrHirTypeId xr_hir_pool_element(const XrHirTree *tree, XrHirTypeId type) {
    const XrXirTypeNode *node = xr_hir_pool_node(tree, type);
    return node ? xr_hir_type_id(node->element) : 0;
}

/* Normalized members, or zero when the set is not one the language admits. */
XR_FUNC XrHirTypeId xr_hir_pool_union(XrHirTree *tree, XrXirTypeKind kind, const XrXirType *members, uint32_t count) {
    XrXirCompileContext context = {tree->resources, xr_xir_compile_default_limits()};
    XrXirTypeNode node = {.kind = kind};
    XrHirTypeId type = 0;
    if (!xr_hir_tree_healthy(tree))
        return 0;
    if (kind == XR_XIR_TYPE_UNION) {
        XrXirErrorUnion errors = {0};
        if (!xr_hir_pool_answers(tree, xr_xir_compile_error_union(&context, &tree->pool, members, count, &errors)))
            return 0;
        node.parameters = errors.members;
        node.parameter_count = errors.count;
        type = errors.count ? xr_hir_pool_add(tree, node) : xr_hir_type_id(errors.scalar);
        xr_compile_resources_free(errors.members);
        return type;
    }
    XrXirDataUnion values = {0};
    if (!count ||
        !xr_hir_pool_answers(tree, xr_xir_compile_data_union(&context, &tree->pool, members, count, NULL, &values)))
        return 0;
    if (values.count == 1) {
        type = xr_hir_type_id(values.members[0]);
    } else {
        XrXirCallableParameter *rows = pool_vector(tree, values.count, sizeof(*rows));
        for (uint32_t i = 0; rows && i < values.count; ++i)
            rows[i] = (XrXirCallableParameter){.type = values.members[i]};
        node.parameters = rows;
        node.parameter_count = values.count;
        type = rows ? xr_hir_pool_add(tree, node) : 0;
    }
    xr_compile_resources_free(values.members);
    return type;
}

/* The type with its first `count` type parameters replaced. A replacement of
 * zero is not known yet, and then neither is a type that mentions it. */
static XrHirTypeId substitute(XrHirTree *tree, XrHirTypeId type, const XrHirTypeId *with, uint32_t count,
    uint32_t depth) {
    if (!type || !xr_hir_tree_healthy(tree))
        return 0;
    XrXirType plain = xr_hir_type_of(type);
    if (xr_xir_type_is_parameter(plain)) {
        uint32_t at = (uint32_t)plain - XR_XIR_TYPE_PARAMETER_BASE;
        return at < count ? with[at] : 0;
    }
    if (!xr_xir_type_span(&tree->pool, plain))
        return type;
    if (depth == POOL_DEPTH_LIMIT) {
        pool_fail(tree, XR_COMPILE_RESOURCE_OVERFLOW);
        return 0;
    }
    XrXirTypeNode node = *xr_hir_pool_node(tree, type);
    XrHirTypeId element = substitute(tree, xr_hir_type_id(node.element), with, count, depth + 1);
    XrHirTypeId result = substitute(tree, xr_hir_type_id(node.result), with, count, depth + 1);
    if (!element || !result)
        return 0;
    node.element = xr_hir_type_of(element);
    node.result = xr_hir_type_of(result);
    uint32_t slots = xr_xir_type_parameter_slots(&node), arguments = node.nominal.argument_count;
    XrXirCallableParameter *parameters = slots ? pool_vector(tree, slots, sizeof(*parameters)) : NULL;
    XrXirType *filled = arguments ? pool_vector(tree, arguments, sizeof(*filled)) : NULL;
    if ((slots && !parameters) || (arguments && !filled))
        return 0;
    for (uint32_t i = 0; i < slots; ++i) {
        XrHirTypeId next = substitute(tree, xr_hir_type_id(node.parameters[i].type), with, count, depth + 1);
        if (!next)
            return 0;
        parameters[i] = node.parameters[i];
        parameters[i].type = xr_hir_type_of(next);
        /* A function value given for a type parameter outlives the call. */
        if (node.kind == XR_XIR_TYPE_CALLABLE && !xr_xir_held_signature(&tree->pool, node.parameters[i].type) &&
            xr_xir_type_holds_function(&tree->pool, parameters[i].type))
            parameters[i].escaping = 1;
    }
    for (uint32_t i = 0; i < arguments; ++i) {
        XrHirTypeId next = substitute(tree, xr_hir_type_id(node.nominal.arguments[i]), with, count, depth + 1);
        if (!next)
            return 0;
        filled[i] = xr_hir_type_of(next);
    }
    node.parameters = slots ? parameters : NULL;
    node.nominal.arguments = filled;
    if (node.kind == XR_XIR_TYPE_UNION || node.kind == XR_XIR_TYPE_DATA_UNION) {
        XrXirType *members = pool_vector(tree, slots, sizeof(*members));
        for (uint32_t i = 0; members && i < slots; ++i)
            members[i] = parameters[i].type;
        return members ? xr_hir_pool_union(tree, (XrXirTypeKind)node.kind, members, slots) : 0;
    }
    return xr_hir_pool_add(tree, node);
}

XR_FUNC XrHirTypeId xr_hir_pool_substitute(XrHirTree *tree, XrHirTypeId type, const XrHirTypeId *with, uint32_t count) {
    return substitute(tree, type, with, count, 0);
}
