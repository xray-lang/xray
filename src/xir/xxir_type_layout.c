/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xxir_type_layout.c - One target-bound type layout for compiler and runtime
 *
 * KEY CONCEPT:
 *   Compact storage and compiler frames consume the same physical authority.
 */
#include "xxir_type_layout.h"
#include "../types/xty_pool.h"
#include "../types/xcompile_memory.h"
#include "xxir_storage.h"
#include "../types/xty_data_union.h"
#include "../base/xmalloc.h"
static XrXirStatus nullable_storage_layout(const XrXirCompileContext *compile_context,
    const XrXirTypes *types, XrXirType type, XrXirLayout *layout);
/* A data union whose members are all Class identities has no stored tag byte:
 * the value IS one nominal class handle. The discriminant is derived from the
 * handle's runtime class identity (its immutable per-class type plan), never
 * from a compiler type id. Tag width is therefore zero stored bytes; the
 * payload is the 8-byte class handle. Storage/frame use that handle layout and
 * parameter/result/boxed follow the Class row exactly. */
static bool class_handle_union(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || node->kind != XR_XIR_TYPE_DATA_UNION || !xr_xir_data_union_shape(types, type)) return false;
    for (uint32_t p = 0; p < node->parameter_count; ++p)
        if (!xr_xir_type_is_class(types, node->parameters[p].type)) return false;
    return true;
}

XR_FUNC XrXirStatus xir_builtin_value_layout(XrXirType type,
    XrXirLayoutContext context, XrXirLayout *layout) {
    bool carrier = type == XR_XIR_STRING || type == XR_XIR_BUFFER_STORAGE ||
        type == XR_XIR_ERROR || type == XR_XIR_JSON_VALUE;
    if (!layout ||
        context < XR_XIR_LAYOUT_STORAGE || context > XR_XIR_LAYOUT_FRAME ||
        (type != XR_XIR_UNIT && type != XR_XIR_BOOL && type != XR_XIR_RUNE && !xr_xir_type_is_number(type) && !carrier) ||
        (type == XR_XIR_UNIT && context == XR_XIR_LAYOUT_PARAMETER)) return XR_XIR_BAD_LAYOUT;
    XrXirLayout result;
    if (context == XR_XIR_LAYOUT_PARAMETER || context == XR_XIR_LAYOUT_RESULT || context == XR_XIR_LAYOUT_BOXED)
        result = (XrXirLayout){16, 8};
    else if (type == XR_XIR_UNIT) result = (XrXirLayout){0, 1};
    else if (type == XR_XIR_BOOL && context == XR_XIR_LAYOUT_STORAGE) result = (XrXirLayout){1, 1};
    else if (type == XR_XIR_RUNE && context == XR_XIR_LAYOUT_STORAGE) result = (XrXirLayout){4, 4};
    else if (context == XR_XIR_LAYOUT_STORAGE && xr_xir_type_is_integer(type))
        result = (XrXirLayout){xr_xir_integer_bits(type) / 8, xr_xir_integer_bits(type) / 8};
    else if (context == XR_XIR_LAYOUT_STORAGE && xr_xir_float_bits(type))
        result = (XrXirLayout){xr_xir_float_bits(type) / 8, xr_xir_float_bits(type) / 8};
    else result = (XrXirLayout){8, 8};
    *layout = result; return XR_XIR_OK;
}
static XrXirStatus value_layout(const XrXirCompileContext *compile_context,
    const XrXirTypes *types, XrXirType type,
    XrXirLayoutContext context, XrXirLayout *layout) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    if (!layout ||
        context < XR_XIR_LAYOUT_STORAGE || context > XR_XIR_LAYOUT_FRAME) return XR_XIR_BAD_LAYOUT;

    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node) return xir_builtin_value_layout(type, context, layout);
    if (node->kind == XR_XIR_TYPE_DATA_UNION && class_handle_union(types, type)) {
        /* One nominal class handle; no stored tag (see class_handle_union). */
        *layout = (context == XR_XIR_LAYOUT_PARAMETER || context == XR_XIR_LAYOUT_RESULT ||
            context == XR_XIR_LAYOUT_BOXED) ? (XrXirLayout){16, 8} : (XrXirLayout){8, 8};
        return XR_XIR_OK;
    }
    if (node->kind == XR_XIR_TYPE_UNION || node->kind == XR_XIR_TYPE_DATA_UNION) return XR_XIR_BAD_LAYOUT;
    if(node->kind==XR_XIR_TYPE_FIXED_ARRAY && context==XR_XIR_LAYOUT_STORAGE) {
        uint32_t width=xr_xir_fixed_array_element_size(node->element);
        if(!width || !node->parameter_count || node->parameter_count>UINT32_MAX/width ||
            node->parameters || node->result!=XR_XIR_UNIT || node->flags || node->parameter_span)
            return XR_XIR_BAD_LAYOUT;
        *layout=(XrXirLayout){node->parameter_count*width,width};return XR_XIR_OK;
    }
    if (!xr_xir_type_is_owned(types, type) || xr_xir_type_span(types, type) ||
        (xr_xir_type_is_nominal(types, type) && !xr_xir_type_is_class(types, type) &&
         context == XR_XIR_LAYOUT_STORAGE)) return XR_XIR_BAD_LAYOUT;
    if (context == XR_XIR_LAYOUT_STORAGE && xr_xir_type_is_nullable(types, type))
        return nullable_storage_layout(compile_context, types, type, layout);
    *layout = (context == XR_XIR_LAYOUT_PARAMETER || context == XR_XIR_LAYOUT_RESULT ||
        context == XR_XIR_LAYOUT_BOXED) ? (XrXirLayout){16, 8} : (XrXirLayout){8, 8};
    return XR_XIR_OK;
}

XrXirStatus xr_xir_builtin_layout(XrXirType type, const XrXirTarget *target,
    XrXirLayoutContext context, XrXirLayout *layout) {
    if (!xr_xir_target_valid(target)) return XR_XIR_BAD_LAYOUT;
    return xir_builtin_value_layout(type, context, layout);
}

XrXirStatus xr_xir_compile_layout(const XrXirCompileContext *compile_context,
    const XrXirTypes *types, XrXirType type, const XrXirTarget *target,
    XrXirLayoutContext context, XrXirLayout *layout) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    if (!xr_xir_target_valid(target)) return XR_XIR_BAD_LAYOUT;
    return value_layout(compile_context, types, type, context, layout);
}

#include "xxir_nominal_storage.inc.c"

/* Check only concrete aligned records. Their dependencies share the same
 * layout walk, including records reached through multiple instantiations. */
XR_FUNC XrXirStatus xr_xir_check_record_alignments(const XrXirCompileContext *context,
    const XrXirTypes *types, uint32_t *declaration) {
    if (!xir_compile_context_valid(context) || !types || !declaration) return XR_XIR_BAD_STRUCTURE;
    *declaration = UINT32_MAX;
    XrXirCompileContext budget = *context;
    NominalStorageNode *nodes = NULL;
    XrXirStatus status = xr_xir_compile_types_structure_verify(&budget, types);
    for (uint32_t i = 0; i < types->count && status == XR_XIR_OK; ++i) {
        const XrXirTypeNode *type = &types->nodes[i];
        if (type->kind != XR_XIR_TYPE_NOMINAL || type->parameter_span ||
            !nominal_storage_declared_alignment(types, type->nominal.declaration)) continue;
        if (!nodes) {
            nodes = xir_compile_calloc(&budget, types->count, sizeof(*nodes) + sizeof(uint32_t), &status);
            if (!nodes) break;
        }
        if (nodes[i].state) continue;
        uint32_t *stack = (uint32_t *)(nodes + types->count);
        status = nominal_storage_walk(types, &budget, nodes, stack, i, declaration);
        if (status != XR_XIR_OK && *declaration == UINT32_MAX)
            *declaration = type->nominal.declaration;
    }
    xr_compile_resources_free(nodes);
    return status;
}

static XrXirStatus storage_layouts_into(const XrXirCompileContext *compile_context, const XrXirTypes *types,
    XrXirStorageLayout *layouts, uint32_t count, bool ctfe_arena) {
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    if (count != (types ? types->count : 0) || (count != 0) != (layouts != NULL)) return XR_XIR_BAD_LAYOUT;
    XrXirCompileContext budget = *remaining;


    bool nominal = false;
    for (uint32_t i = 0; i < count; ++i) {
        const XrXirTypeNode *node = &types->nodes[i];
        layouts[i].depth = 0; layouts[i].owned_depth = 0; layouts[i].tag_bytes = 0; layouts[i].body = (XrXirLayout){0,0};
        if (node->parameter_span || layouts[i].field_count != node->nominal.field_count ||
            (layouts[i].field_count != 0) != (layouts[i].field_offsets != NULL)) return XR_XIR_BAD_LAYOUT;
        if (node->kind == XR_XIR_TYPE_UNION) {
            layouts[i].value = (XrXirLayout){0,0}; continue;
        }
        if (node->kind == XR_XIR_TYPE_NOMINAL || node->kind == XR_XIR_TYPE_NULLABLE) nominal = true;
        else {
            XrXirStatus status = value_layout(compile_context, types, (XrXirType) (XR_XIR_CONSTRUCTED_TYPE_BASE + i),
                 XR_XIR_LAYOUT_STORAGE, &layouts[i].value);
            if (ctfe_arena && status == XR_XIR_BAD_LAYOUT && node->kind == XR_XIR_TYPE_DATA_UNION) {
                /* Keep the type ordinal without describing LIR storage as an XIR value. */
                layouts[i].value = (XrXirLayout){0, 0};
            } else if (status != XR_XIR_OK) return status;
        }
    }
    if (!nominal) { *remaining = budget; return XR_XIR_OK; }
    uint64_t bytes = (uint64_t) count * (sizeof(NominalStorageNode) + sizeof(uint32_t));
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;
    NominalStorageNode *nodes = xir_compile_calloc(compile_context, 1, (size_t) bytes, &allocation_status);
    if (!nodes) return allocation_status;
    uint32_t *stack = (uint32_t *) (nodes + count);
    for (uint32_t i = 0; i < count; ++i) nodes[i].offsets = (uint32_t *) layouts[i].field_offsets;
    XrXirStatus status = XR_XIR_OK;
    for (uint32_t i = 0; i < count && status == XR_XIR_OK; ++i) {
        if (types->nodes[i].kind != XR_XIR_TYPE_NOMINAL && types->nodes[i].kind != XR_XIR_TYPE_NULLABLE) continue;
        if (!nodes[i].state) status = nominal_storage_walk(types, &budget, nodes, stack, i, NULL);
        if (status == XR_XIR_OK) {
            layouts[i].value = nodes[i].layout;
            layouts[i].depth = nodes[i].depth;
            layouts[i].owned_depth = nodes[i].owned_depth;
            layouts[i].tag_bytes = nodes[i].tag_bytes;
            if (xr_xir_type_is_class(types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+i))) {
                layouts[i].body = nodes[i].layout; layouts[i].value = (XrXirLayout){8,8};
                layouts[i].depth = 0; layouts[i].owned_depth = 1;
            }
        }
    }
    xr_compile_resources_free(nodes);
    if (status == XR_XIR_OK) *remaining = budget;
    return status;
}

static XrXirStatus value_storage_layouts(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirStorageLayout *layouts, uint32_t count, bool ctfe_arena) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    if (count != (types ? types->count : 0) || (!!count != !!layouts)) return XR_XIR_BAD_LAYOUT;
    if (!count) return storage_layouts_into(context, types, layouts, count, ctfe_arena);
    uint64_t fields = 0;
    for (uint32_t i = 0; i < count; ++i) {

        if (!!layouts[i].field_count != !!layouts[i].field_offsets) return XR_XIR_BAD_LAYOUT;
        if (layouts[i].field_count > SIZE_MAX / sizeof(uint32_t) - fields) return XR_XIR_BUDGET;
        fields += layouts[i].field_count;
    }
    XrXirStatus status = XR_XIR_OK;
    XrXirStorageLayout *result = xir_compile_calloc(context, count, sizeof(*result), &status);
    uint32_t *offsets = xir_compile_calloc(context, (size_t)fields, sizeof(*offsets), &status);
    if (status == XR_XIR_OK) {
        size_t offset = 0;
        for (uint32_t i = 0; i < count; ++i) {
            result[i].field_count = layouts[i].field_count;
            result[i].field_offsets = layouts[i].field_count ? offsets + offset : NULL;
            offset += layouts[i].field_count;
        }
        status = storage_layouts_into(context, types, result, count, ctfe_arena);

        if (status == XR_XIR_OK) for (uint32_t i = 0; i < count; ++i) {
            uint32_t *destination = (uint32_t *)layouts[i].field_offsets;
            if (result[i].field_count) memcpy(destination, result[i].field_offsets,
                (size_t)result[i].field_count * sizeof(*destination));
            result[i].field_offsets = destination;
            layouts[i] = result[i];
        }
    }
    xr_compile_resources_free(offsets); xr_compile_resources_free(result); return status;
}

XR_FUNC XrXirStatus xir_value_storage_layouts(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirStorageLayout *layouts, uint32_t count) {
    return value_storage_layouts(context, types, layouts, count, false);
}

XR_FUNC XrXirStatus xir_ctfe_value_storage_layouts(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirStorageLayout *layouts, uint32_t count) {
    return value_storage_layouts(context, types, layouts, count, true);
}

XrXirStatus xr_xir_compile_storage_layouts(const XrXirCompileContext *context,
    const XrXirTypes *types, const XrXirTarget *target, XrXirStorageLayout *layouts, uint32_t count) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    if (!xr_xir_target_valid(target)) return XR_XIR_BAD_LAYOUT;
    return xir_value_storage_layouts(context, types, layouts, count);
}
