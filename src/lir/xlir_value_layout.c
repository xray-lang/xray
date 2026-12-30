/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_value_layout.c - Metered natural inline layouts from the owned LIR type DAG
 *
 * KEY CONCEPT:
 *   The closed type pool supplies identities and dependencies. This cold
 *   producer alone computes field positions and flattened physical owner leaves.
 */
#include "xlir_value_layout.h"
#include "xlir_internal.h"
#include "xray_native_function.h"
#include "xray_native_array_slice.h"
#include "shared/xr_value_format_core.h"
#include "base/xchecks.h"
#include <stdalign.h>
#include <string.h>

typedef struct LayoutRow {
    XrLirValueLayoutKey key;
    uint32_t inline_array_ordinal;
    XrtValuePlan *plan;
    uint32_t id;
    bool needed;
    /* The search for rows that name each other. An open row waits for the rows
     * that it names, or for an earlier one that they lead back to. */
    bool open;
    uint32_t visit, low, edge;
    size_t parent, next;
} LayoutRow;
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4200) /* C11 flexible array member */
#endif
struct XrLirValueLayouts {
    XrtBillingOwner *billing;
    size_t bytes, rows, count, constructed, array_rows, functions;
    size_t open; /* The latest open row. Each names the one before it. */
    uint32_t visited;
    LayoutRow **ordered;
    XrLirOwnershipTypeFact *types;
    uint32_t type_count;
    LayoutRow values[];
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
_Static_assert(sizeof(XrLirValueLayouts) % alignof(LayoutRow) == 0, "layout rows follow an aligned fixed prefix");
_Static_assert(sizeof(LayoutRow) % alignof(LayoutRow *) == 0 &&
    sizeof(LayoutRow *) % alignof(XrLirOwnershipTypeFact) == 0,
    "ordered rows and ownership facts remain aligned in the same billed block");

static XrLirValueLayoutStatus memory_status(XrtManagedStatus status) {
    switch (status) {
    case XRT_MANAGED_OK: return XR_LIR_VALUE_LAYOUT_OK;
    case XRT_MANAGED_OOM: return XR_LIR_VALUE_LAYOUT_OOM;
    case XRT_MANAGED_LIMIT: return XR_LIR_VALUE_LAYOUT_LIMIT;
    case XRT_MANAGED_CLOSED: return XR_LIR_VALUE_LAYOUT_CLOSED;
    case XRT_MANAGED_REFCOUNT: return XR_LIR_VALUE_LAYOUT_REFCOUNT;
    case XRT_MANAGED_OVERFLOW: return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    default: return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    }
}
static bool extent_add(size_t *size, size_t count, size_t stride) {
    if (stride && count > (SIZE_MAX - *size) / stride) return false;
    *size += count * stride;
    return true;
}
static bool align_size(size_t *size, size_t alignment) {
    if (!alignment || (alignment & (alignment - 1)) || *size > SIZE_MAX - (alignment - 1)) return false;
    *size = (*size + alignment - 1) & ~(alignment - 1);
    return true;
}
/* A record declaration may raise its own alignment; every other row is natural. */
static uint32_t declared_record_alignment(const XrLirModule *module, XrLirType type) {
    return module && type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < module->type_count ?
        xr_lir_record_alignment(module->types[type - XR_LIR_TYPE_COUNT].record.flags) : 0;
}
static XrLirValueLayoutStatus key_index(const XrLirValueLayouts *set, XrLirValueLayoutKey key, size_t *index) {
    if (key.environment_function) {
        if (key.array_element || key.environment_function > set->functions) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        *index = XR_LIR_TYPE_COUNT + set->constructed + set->array_rows + key.environment_function - 1;
        return key.type && set->values[*index].key.type == key.type ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_ARGUMENT;
    }
    if (key.type == XR_LIR_ARRAY) {
        size_t arrays = XR_LIR_TYPE_COUNT + set->constructed;
        uint32_t family = xr_lir_internal_array_family(key.array_element);
        if (family < XR_LIR_ARRAY_FAMILY_COUNT) {
            *index = arrays + family;
            return XR_LIR_VALUE_LAYOUT_OK;
        }
        if (key.array_element >= XR_LIR_TYPE_COUNT && key.array_element < arrays) {
            uint32_t ordinal = set->values[key.array_element].inline_array_ordinal;
            if (ordinal) {
                *index = arrays + XR_LIR_ARRAY_FAMILY_COUNT + ordinal - 1;
                return XR_LIR_VALUE_LAYOUT_OK;
            }
        }
        return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    }
    if (key.array_element || !key.type || key.type >= XR_LIR_TYPE_COUNT + set->constructed)
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    *index = key.type;
    return XR_LIR_VALUE_LAYOUT_OK;
}
static XrLirValueLayoutStatus shaped_row(const XrLirValueLayouts *set, XrLirType type, XrLirType element, size_t *index) {
    if (type != XR_LIR_ARRAY && element) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    return key_index(set, (XrLirValueLayoutKey){type, element, 0}, index);
}
static XrLirValueLayoutStatus closure_dependency(const XrLirModule *module, const XrLirValueLayouts *set,
    uint32_t function, uint32_t n, size_t *index) {
    const XrLirFunctionData *target = &module->functions[function - 1];
    bool assertion = target->kind == XR_LIR_FUNCTION_EXTERNAL && target->extern_kind == XR_LIR_EXTERN_ASSERT_CONDITION;
    if (!target->closure.callable || (target->kind != XR_LIR_FUNCTION_DEFINITION && !assertion))
        return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    if (!n) return shaped_row(set, target->closure.callable, 0, index);
    return n > target->closure.capture_count ? XR_LIR_VALUE_LAYOUT_OK :
        shaped_row(set, target->parameter_types[n - 1], target->values[n - 1].array_element, index);
}
/* The rows of an Array. An Array of Arrays names the row of the inner one. */
static XrLirValueLayoutStatus array_dependency(const XrLirModule *module, const XrLirValueLayouts *set,
    XrLirType element, size_t *index) {
    XrLirType inner = xr_lir_array_inner_element(module, element);
    return inner ? shaped_row(set, XR_LIR_ARRAY, inner, index) :
        shaped_row(set, xr_lir_array_item_type(module, element), 0, index);
}
XR_FUNC XrLirType xr_lir_lent_payload(const XrLirModule *module, XrLirType type) {
    switch (type) {
    case XR_LIR_I64_REF: return XR_LIR_I64;
    case XR_LIR_STRING_REF: return XR_LIR_STRING;
    case XR_LIR_ARRAY_REF: return XR_LIR_ARRAY;
    case XR_LIR_MAP_STRING_I64_REF: return XR_LIR_MAP_STRING_I64;
    default: return xr_lir_value_ref_payload(module, type);
    }
}
static XrLirValueLayoutStatus callable_dependency(const XrLirModule *module, const XrLirValueLayouts *set,
    XrLirType type, uint32_t n, size_t *index) {
    XrLirCallableType signature;
    if (xr_lir_callable_type_view(module, type, &signature) != XR_LIR_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (!n) return shaped_row(set, signature.result, signature.result_element, index);
    if (signature.throws && n == 1) return shaped_row(set, signature.error_type, 0, index);
    n -= signature.throws ? 2 : 1;
    if (n >= signature.parameter_count) return XR_LIR_VALUE_LAYOUT_OK;
    XrLirCallableParameter parameter = signature.parameters[n];
    XrLirType payload = xr_lir_lent_payload(module, parameter.type);
    return shaped_row(set, payload ? payload : parameter.type, parameter.array_element, index);
}
/* The N-th row that ROW names, or none after the last one. */
static XrLirValueLayoutStatus row_dependency(const XrLirModule *module, const XrLirValueLayouts *set,
    size_t row, uint32_t n, size_t *index) {
    *index = 0;
    XrLirValueLayoutKey key = set->values[row].key;
    if (key.environment_function) return closure_dependency(module, set, key.environment_function, n, index);
    if (key.type == XR_LIR_ARRAY)
        return n || key.array_element < XR_LIR_TYPE_COUNT ? XR_LIR_VALUE_LAYOUT_OK :
            array_dependency(module, set, key.array_element, index);
    if (key.type < XR_LIR_TYPE_COUNT) return XR_LIR_VALUE_LAYOUT_OK;
    XrLirType type = key.type;
    XrLirTypeView shape;
    if (xr_lir_type_view(module, type, &shape) != XR_LIR_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    const XrLirRecordField *fields = NULL;
    const XrLirSumVariant *variants = NULL;
    uint32_t count = 0, variant_count = 0;
    XrLirCellType cell;
    switch (shape.kind) {
    case XR_LIR_TYPE_SLICE:
        return n || shape.element < XR_LIR_TYPE_COUNT ? XR_LIR_VALUE_LAYOUT_OK :
            shaped_row(set, shape.element, 0, index);
    case XR_LIR_TYPE_CALLABLE: return callable_dependency(module, set, type, n, index);
    case XR_LIR_TYPE_ARRAY_ELEMENT:
        return n ? XR_LIR_VALUE_LAYOUT_OK : array_dependency(module, set, type, index);
    case XR_LIR_TYPE_NULLABLE:
        return n ? XR_LIR_VALUE_LAYOUT_OK :
            shaped_row(set, shape.element, xr_lir_nullable_array_element(module, type), index);
    case XR_LIR_TYPE_MAP: case XR_LIR_TYPE_SET:
        if (n == 1 && shape.kind == XR_LIR_TYPE_MAP)
            return shaped_row(set, xr_lir_hash_key_type(module, type), 0, index);
        return n ? XR_LIR_VALUE_LAYOUT_OK : shaped_row(set, shape.element, xr_lir_map_value_array(module, type), index);
    case XR_LIR_TYPE_SENDER: case XR_LIR_TYPE_RECEIVER:
        return n || xr_lir_channel_scalar(shape.element) ? XR_LIR_VALUE_LAYOUT_OK :
            shaped_row(set, shape.element, xr_lir_channel_array_element(module, type), index);
    case XR_LIR_TYPE_TASK:
        if (n == 1 && xr_lir_task_error(module, type))
            return shaped_row(set, xr_lir_task_error(module, type), 0, index);
        return n ? XR_LIR_VALUE_LAYOUT_OK :
            shaped_row(set, shape.element, xr_lir_task_array_element(module, type), index);
    case XR_LIR_TYPE_ITERATOR:
        if (!n) return shaped_row(set, shape.element, xr_lir_iterator_array_element(module, type), index);
        return n == 1 && shape.count ? shaped_row(set, xr_lir_iterator_error_carrier((XrLirType)shape.count),
            xr_lir_iterator_error_row((XrLirType)shape.count), index) :
            XR_LIR_VALUE_LAYOUT_OK;
    case XR_LIR_TYPE_CLASS:
        if (n == 1 && xr_lir_class_parent(module, type))
            return shaped_row(set, xr_lir_class_parent(module, type), 0, index);
        return n ? XR_LIR_VALUE_LAYOUT_OK : shaped_row(set, shape.element, 0, index);
    case XR_LIR_TYPE_CELL:
        if (!xr_lir_cell_value_type(module, type, &cell)) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
        return n ? XR_LIR_VALUE_LAYOUT_OK : shaped_row(set, cell.payload, 0, index);
    case XR_LIR_TYPE_FIXED_ARRAY:
        /* Every position has the same element plan. */
        return n ? XR_LIR_VALUE_LAYOUT_OK : shaped_row(set, shape.element, 0, index);
    case XR_LIR_TYPE_RECORD: case XR_LIR_TYPE_TUPLE:
        if (xr_lir_aggregate_fields(module, type, &fields, &count) != XR_LIR_OK || count != shape.count ||
            (count && !fields)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        break;
    case XR_LIR_TYPE_SUM:
        if (!xr_lir_sum_variants(module, type, &fields, &count, &variants, &variant_count) ||
            (count && !fields) || !variant_count) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        break;
    default: return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    }
    return n >= count ? XR_LIR_VALUE_LAYOUT_OK : shaped_row(set, fields[n].type, fields[n].array_element, index);
}
static void need_row(XrLirValueLayouts *set, size_t row) {
    if (set->values[row].needed) return;
    set->values[row].needed = true;
    set->values[row].next = set->open;
    set->open = row;
}
static XrLirValueLayoutStatus mark_dependencies(const XrLirModule *module, XrLirValueLayouts *set) {
    while (set->open) {
        size_t row = set->open, index = 0;
        set->open = set->values[row].next;
        for (uint32_t n = 0; ; ++n) {
            XrLirValueLayoutStatus status = row_dependency(module, set, row, n, &index);
            if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
            if (!index) break;
            need_row(set, index);
        }
    }
    return XR_LIR_VALUE_LAYOUT_OK;
}
static XrtValueKind layout_array_kind(XrLirType element) {
    switch (element) {
    case XR_LIR_I64: return XRT_VALUE_ARRAY_I64;
    case XR_LIR_STRING: return XRT_VALUE_ARRAY_STRING;
    case XR_LIR_U8: return XRT_VALUE_ARRAY_U8;
    case XR_LIR_U64: return XRT_VALUE_ARRAY_U64;
    case XR_LIR_F64: return XRT_VALUE_ARRAY_F64;
    case XR_LIR_I1: return XRT_VALUE_ARRAY_BOOL;
    case XR_LIR_RUNE: return XRT_VALUE_ARRAY_RUNE;
    case XR_LIR_U32: return XRT_VALUE_ARRAY_U32;
    case XR_LIR_I8: return XRT_VALUE_ARRAY_I8;
    case XR_LIR_I16: return XRT_VALUE_ARRAY_I16;
    case XR_LIR_U16: return XRT_VALUE_ARRAY_U16;
    case XR_LIR_I32: return XRT_VALUE_ARRAY_I32;
    case XR_LIR_F32: return XRT_VALUE_ARRAY_F32;
    default: return XRT_VALUE_ARRAY_INLINE;
    }
}
static XrLirValueLayoutStatus scalar_spec(XrLirValueLayoutKey key, XrtValuePlanSpec *spec) {
    size_t size = 0, alignment = 1;
    XrtValueKind kind;
    switch (key.type) {
    case XR_LIR_UNIT: kind = XRT_VALUE_UNIT; break;
    case XR_LIR_I1: kind = XRT_VALUE_BOOL; size = alignment = 1; break;
    case XR_LIR_I8: kind = XRT_VALUE_I8; size = alignment = 1; break;
    case XR_LIR_U8: kind = XRT_VALUE_U8; size = alignment = 1; break;
    case XR_LIR_I16: kind = XRT_VALUE_I16; size = alignment = 2; break;
    case XR_LIR_U16: kind = XRT_VALUE_U16; size = alignment = 2; break;
    case XR_LIR_I32: kind = XRT_VALUE_I32; size = alignment = 4; break;
    case XR_LIR_U32: kind = XRT_VALUE_U32; size = alignment = 4; break;
    case XR_LIR_RUNE: kind = XRT_VALUE_RUNE; size = alignment = 4; break;
    case XR_LIR_F32: kind = XRT_VALUE_F32; size = alignment = 4; break;
    case XR_LIR_I64: kind = XRT_VALUE_I64; size = alignment = 8; break;
    case XR_LIR_U64: kind = XRT_VALUE_U64; size = alignment = 8; break;
    case XR_LIR_F64: kind = XRT_VALUE_F64; size = alignment = 8; break;
    case XR_LIR_SENDER_STRING: kind = XRT_VALUE_SENDER_STRING; size = alignment = 8; break;
    case XR_LIR_RECEIVER_STRING: kind = XRT_VALUE_RECEIVER_STRING; size = alignment = 8; break;
    case XR_LIR_ATOMIC_F64: kind = XRT_VALUE_ATOMIC_F64; size = alignment = 8; break;
    case XR_LIR_ATOMIC_BOOL: kind = XRT_VALUE_ATOMIC_BOOL; size = alignment = 8; break;
    case XR_LIR_ATOMIC_I64: kind = XRT_VALUE_ATOMIC_I64; size = alignment = 8; break;
    case XR_LIR_SENDER_I64: kind = XRT_VALUE_SENDER_I64; size = alignment = 8; break;
    case XR_LIR_RECEIVER_I64: kind = XRT_VALUE_RECEIVER_I64; size = alignment = 8; break;
    case XR_LIR_ERASED_ERROR: kind = XRT_VALUE_ERASED_ERROR; size = alignment = sizeof(void *); break;
    case XR_LIR_STRING: kind = XRT_VALUE_STRING; size = alignment = 8; break;
    case XR_LIR_JSON_CONTAINER: kind = XRT_VALUE_JSON_CONTAINER; size = alignment = sizeof(void *); break;
    case XR_LIR_MAP_STRING_I64: kind = XRT_VALUE_MAP_STRING_I64; size = alignment = 8; break;
    case XR_LIR_ARRAY:
        kind = layout_array_kind(key.array_element);
        size = alignment = 8;
        break;
    default: return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    }
    *spec = (XrtValuePlanSpec){.kind=kind, .size=size, .alignment=alignment};
    if (xrt_value_kind_is_handle(kind) || kind == XRT_VALUE_ERASED_ERROR ||
        kind == XRT_VALUE_STRING || xrt_value_kind_is_array(kind) || kind == XRT_VALUE_MAP_STRING_I64 ||
        kind == XRT_VALUE_JSON_CONTAINER)
        spec->owned_count = 1;
    return XR_LIR_VALUE_LAYOUT_OK;
}
static const XrtValuePlan *dependency(const XrLirValueLayouts *set, XrLirType type) {
    return set->values[type].plan;
}
static const XrtValuePlan *shaped_dependency(const XrLirValueLayouts *set, XrLirType type, XrLirType element) {
    size_t index = 0;
    XR_CHECK(key_index(set, (XrLirValueLayoutKey){type, element, 0}, &index) == XR_LIR_VALUE_LAYOUT_OK && set->values[index].plan,
        "shaped dependencies precede their containing value plan");
    return set->values[index].plan;
}
/* What a handle points at. A row of its own group may not exist yet. */
static const XrtValuePlan *indirect_dependency(const XrLirValueLayouts *set, XrLirType type, XrLirType element) {
    size_t index = 0;
    XR_CHECK(key_index(set, (XrLirValueLayoutKey){type, element, 0}, &index) == XR_LIR_VALUE_LAYOUT_OK,
        "the search for dependencies named every row");
    return set->values[index].plan;
}
static XrLirValueLayoutStatus environment_spec(const XrLirModule *module, const XrLirValueLayouts *set,
    uint32_t function, XrtValuePlanSpec *spec, size_t *scratch_bytes) {
    const XrLirFunctionData *target = &module->functions[function - 1];
    *spec = (XrtValuePlanSpec){.kind=XRT_VALUE_ENVIRONMENT,.alignment=1,.capture_count=target->closure.capture_count,
        .entry={function,dependency(set,target->closure.callable)}};
    for (uint32_t p = 0; p < target->closure.capture_count; ++p) {
        XrtValuePlanSpec child;
        if (xrt_value_plan_view(shaped_dependency(set, target->parameter_types[p], target->values[p].array_element),
                &child) != XRT_MANAGED_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        if (!xrt_value_plan_capture(&child)) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
        spec->dynamic_owners |= child.dynamic_owners;
        if (child.alignment > spec->alignment) spec->alignment = child.alignment;
        if (!align_size(&spec->size,child.alignment) || !extent_add(&spec->size,child.size,1) ||
            !extent_add(&spec->owned_count,child.owned_count,1)) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (!align_size(&spec->size,spec->alignment) ||
        !extent_add(scratch_bytes,spec->capture_count,sizeof(XrtValueSlotSpec)) ||
        !extent_add(scratch_bytes,spec->owned_count,sizeof(size_t))) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    return XR_LIR_VALUE_LAYOUT_OK;
}
static void fill_environment(const XrLirModule *module, const XrLirValueLayouts *set,
    uint32_t function, XrtValuePlanSpec *spec, void *scratch) {
    if (!spec->capture_count) return;
    const XrLirFunctionData *target = &module->functions[function - 1];
    XrtValueSlotSpec *captures = scratch; size_t *owned = (size_t *)(captures + spec->capture_count);
    spec->captures = captures; spec->owned_offsets = spec->owned_count ? owned : NULL;
    size_t offset = 0, leaves = 0;
    for (uint32_t p = 0; p < target->closure.capture_count; ++p) {
        const XrtValuePlan *plan = shaped_dependency(set, target->parameter_types[p], target->values[p].array_element);
        XrtValuePlanSpec child;
        XR_CHECK(xrt_value_plan_view(plan,&child) == XRT_MANAGED_OK && align_size(&offset,child.alignment),
            "environment offsets were checked before receiving scratch allocation");
        captures[p] = (XrtValueSlotSpec){.type = plan, .offset = offset};
        for (size_t n = 0; n < child.owned_count; ++n) owned[leaves++] = offset + child.owned_offsets[n];
        offset += child.size;
    }
    XR_CHECK(leaves == spec->owned_count,"every environment owning leaf has one physical offset");
}
/* A record array repeats its element's complete inline layout, including any
 * trailing alignment padding. Only the physical plan uses tuple slots. */
static XrLirValueLayoutStatus fixed_spec(const XrLirValueLayouts *set, XrLirTypeView shape,
    XrtValuePlanSpec *spec, size_t *scratch_bytes) {
    const XrtValuePlan *plan = dependency(set, shape.element);
    XrtValuePlanSpec element;
    if (!shape.count || xrt_value_plan_view(plan, &element) != XRT_MANAGED_OK || !element.size)
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    spec->alignment = element.alignment;
    if (!extent_add(&spec->size, shape.count, element.size)) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    if (xr_lir_fixed_element_size(shape.element)) {
        spec->kind = XRT_VALUE_FIXED_INT;
        spec->count = shape.count;
        spec->element = plan;
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    if (element.kind != XRT_VALUE_RECORD) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    spec->kind = XRT_VALUE_TUPLE;
    spec->field_count = shape.count;
    spec->dynamic_owners = element.dynamic_owners;
    if (!extent_add(&spec->owned_count, shape.count, element.owned_count) ||
        !extent_add(scratch_bytes, shape.count, sizeof(XrtValueSlotSpec)) ||
        !extent_add(scratch_bytes, spec->owned_count, sizeof(size_t))) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    return XR_LIR_VALUE_LAYOUT_OK;
}
static XrLirValueLayoutStatus composite_spec(const XrLirModule *module, const XrLirValueLayouts *set,
    XrLirType type, XrtValuePlanSpec *spec, size_t *scratch_bytes) {
    XrLirTypeView shape;
    if (xr_lir_type_view(module, type, &shape) != XR_LIR_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    *spec = (XrtValuePlanSpec){0};
    if (shape.kind == XR_LIR_TYPE_MAP || shape.kind == XR_LIR_TYPE_SET) {
        const bool map = shape.kind == XR_LIR_TYPE_MAP;
        *spec = (XrtValuePlanSpec){.kind=map ? XRT_VALUE_MAP : XRT_VALUE_SET,.size=sizeof(void *),
            .alignment=alignof(void *),.owned_count=1,
            .element=indirect_dependency(set,shape.element,xr_lir_map_value_array(module,type)),
            .key=map ? dependency(set,(XrLirType)shape.count) : NULL};
        return extent_add(scratch_bytes,1,sizeof(size_t)) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (shape.kind == XR_LIR_TYPE_CLASS) {
        XrLirType parent = xr_lir_class_parent(module, type);
        *spec = (XrtValuePlanSpec){.kind=XRT_VALUE_CLASS,.size=sizeof(void *),.alignment=alignof(void *),
            .owned_count=1,.element=indirect_dependency(set,shape.element,0),
            .class_parent=parent ? shaped_dependency(set,parent,0) : NULL,
            .class_storage=xr_lir_class_storage(module,type),.task_local_key=xr_lir_task_key_argument(module,type),
            .net_wrapper_storage=xr_lir_net_argument_storage(module,type),
            .context_snapshot=xr_lir_context_class(module,type)};
        return extent_add(scratch_bytes,1,sizeof(size_t)) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (shape.kind == XR_LIR_TYPE_CELL) {
        XrLirCellType cell;
        if (!xr_lir_cell_value_type(module, type, &cell)) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
        *spec = (XrtValuePlanSpec){.kind=XRT_VALUE_CELL,.size=sizeof(void *),.alignment=alignof(void *),
            .owned_count=1,.element=dependency(set,cell.payload)};
        return extent_add(scratch_bytes,1,sizeof(size_t)) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (shape.kind == XR_LIR_TYPE_SENDER || shape.kind == XR_LIR_TYPE_RECEIVER) {
        /* Every scalar message travels as one integer word, so its ends share
         * the plan of an integer channel. */
        bool sending = shape.kind == XR_LIR_TYPE_SENDER, scalar = xr_lir_channel_scalar(shape.element);
        *spec = (XrtValuePlanSpec){.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .kind=scalar ? (sending ? XRT_VALUE_SENDER_I64 : XRT_VALUE_RECEIVER_I64) :
                sending ? XRT_VALUE_SENDER : XRT_VALUE_RECEIVER,
            .element=scalar ? NULL : indirect_dependency(set, shape.element, xr_lir_channel_array_element(module, type))};
        return extent_add(scratch_bytes,1,sizeof(size_t)) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (shape.kind == XR_LIR_TYPE_TASK) {
        const XrLirType error = xr_lir_task_error(module, type);
        *spec = (XrtValuePlanSpec){.kind=XRT_VALUE_TASK,.size=sizeof(void *),.alignment=alignof(void *),.owned_count=1,
            .element=shaped_dependency(set, shape.element, xr_lir_task_array_element(module, type)),
            .key=error ? dependency(set, error) : NULL};
        return extent_add(scratch_bytes,1,sizeof(size_t)) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (shape.kind == XR_LIR_TYPE_ITERATOR) {
        *spec = (XrtValuePlanSpec){.kind=XRT_VALUE_ITERATOR,.size=sizeof(void *),.alignment=alignof(void *),
            .owned_count=1,
            .element=indirect_dependency(set, shape.element, xr_lir_iterator_array_element(module, type)),
            .key=shape.count ? indirect_dependency(set, xr_lir_iterator_error_carrier((XrLirType)shape.count),
                xr_lir_iterator_error_row((XrLirType)shape.count)) : NULL};
        return extent_add(scratch_bytes,1,sizeof(size_t)) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (shape.kind == XR_LIR_TYPE_SLICE) {
        switch (shape.element) {
        case XR_LIR_I64: spec->kind = shape.count ? XRT_VALUE_MUTABLE_WINDOW_I64 : XRT_VALUE_SLICE_I64; break;
        case XR_LIR_U8: spec->kind = shape.count ? XRT_VALUE_MUTABLE_WINDOW_U8 : XRT_VALUE_SLICE_U8; break;
        case XR_LIR_U32: spec->kind = shape.count ? XRT_VALUE_MUTABLE_WINDOW_U32 : XRT_VALUE_SLICE_U32; break;
        case XR_LIR_U64: spec->kind = shape.count ? XRT_VALUE_MUTABLE_WINDOW_U64 : XRT_VALUE_SLICE_U64; break;
        default: {
            if (shape.count || shape.element < XR_LIR_TYPE_COUNT) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
            XrtValuePlanSpec element;
            spec->element = dependency(set, shape.element);
            if (xrt_value_plan_view(spec->element, &element) != XRT_MANAGED_OK || element.kind != XRT_VALUE_RECORD)
                return XR_LIR_VALUE_LAYOUT_ARGUMENT;
            spec->kind = XRT_VALUE_SLICE_RECORD;
            break;
        }
        }
        spec->size = sizeof(XrtReadonlyArraySlice); spec->alignment = alignof(XrtReadonlyArraySlice);
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    if (shape.kind == XR_LIR_TYPE_CALLABLE) {
        XrLirCallableType signature;
        if (xr_lir_callable_type_view(module, type, &signature) != XR_LIR_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        spec->kind = XRT_VALUE_FUNCTION; spec->size = sizeof(XrtFunction); spec->alignment = alignof(XrtFunction);
        spec->owned_count = 1;
        if (signature.throws) spec->element = dependency(set, signature.error_type);
        spec->signature = (XrtValueSignatureSpec){.parameter_count=signature.parameter_count,
            .result=indirect_dependency(set, signature.result, signature.result_element),
            .flags=((signature.flags & XR_LIR_CALLABLE_NO_SUSPEND) ? XRT_VALUE_NO_SUSPEND : 0u) |
                ((signature.flags & XR_LIR_CALLABLE_C_ABI) ? XRT_VALUE_C_ABI : 0u) |
                ((signature.flags & XR_LIR_CALLABLE_SENDABLE) ? XRT_VALUE_SENDABLE : 0u), .throws=signature.throws};
        if (!extent_add(scratch_bytes, signature.parameter_count, sizeof(XrtValueParameterSpec)) ||
            !extent_add(scratch_bytes, 1, sizeof(size_t))) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    if (shape.kind == XR_LIR_TYPE_FIXED_ARRAY) return fixed_spec(set, shape, spec, scratch_bytes);
    if (shape.kind == XR_LIR_TYPE_NULLABLE) {
        XrtValuePlanSpec child;
        const XrtValuePlan *plan = shaped_dependency(set, shape.element, xr_lir_nullable_array_element(module, type));
        if (xrt_value_plan_view(plan, &child) != XRT_MANAGED_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        spec->kind = XRT_VALUE_NULLABLE; spec->alignment = child.alignment;
        spec->nullable = (XrtValueNullableSpec){0, child.alignment, plan};
        spec->size = child.alignment; spec->owned_count = child.owned_count;
        spec->dynamic_owners = child.dynamic_owners;
        if (!extent_add(&spec->size, child.size, 1) || !align_size(&spec->size, child.alignment) ||
            !extent_add(scratch_bytes, child.owned_count, sizeof(size_t))) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    if (shape.kind == XR_LIR_TYPE_SUM) {
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        if (!xr_lir_sum_variants(module, type, &fields, &field_count, &variants, &variant_count) ||
            (field_count && !fields) || !variant_count) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        uint32_t tag = xr_lir_sum_tag_size(variant_count);
        size_t alignment = tag ? tag : 1;
        bool dynamic = false;
        for (uint32_t f = 0; f < field_count; ++f) {
            XrtValuePlanSpec child;
            if (xrt_value_plan_view(shaped_dependency(set, fields[f].type, fields[f].array_element), &child) !=
                    XRT_MANAGED_OK || !child.size) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
            /* Owners in overlapping variants have no fixed offsets: a field
             * with owners makes the sum dynamic, found only by the owner walk. */
            dynamic |= !xrt_value_spec_owner_free(&child);
            if (child.alignment > alignment) alignment = child.alignment;
        }
        size_t payload = (tag + alignment - 1) & ~(alignment - 1), maximum = 0;
        for (uint32_t v = 0; v < variant_count; ++v) {
            size_t end = payload;
            for (uint32_t f = 0; f < variants[v].field_count; ++f) {
                XrtValuePlanSpec child;
                const XrLirRecordField *field = &fields[variants[v].field_begin + f];
                if (xrt_value_plan_view(shaped_dependency(set, field->type, field->array_element), &child) !=
                    XRT_MANAGED_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
                if (end > SIZE_MAX - (child.alignment - 1)) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
                size_t offset = (end + child.alignment - 1) & ~(child.alignment - 1);
                if (child.size > SIZE_MAX - offset) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
                end = offset + child.size;
            }
            if (end > maximum) maximum = end;
        }
        if (maximum > SIZE_MAX - (alignment - 1)) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
        spec->kind = XRT_VALUE_SUM;
        spec->json_scalar = xr_lir_json_scalar_type(module, type);
        spec->size = xrt_value_sum_size(maximum, alignment);
        spec->alignment = alignment;
        spec->field_count = field_count;
        spec->dynamic_owners = dynamic;
        spec->sum = (XrtValueSumSpec){0, tag, payload, NULL, variant_count};
        /* The sum's plan variant rows are the copied LIR rows; fill_composite
         * replaces them with module-owned copies. */
        if (!extent_add(scratch_bytes, field_count, sizeof(XrtValueSlotSpec)) ||
            !extent_add(scratch_bytes, variant_count, sizeof(XrtValueSumVariantSpec)))
            return XR_LIR_VALUE_LAYOUT_OVERFLOW;
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    if (shape.kind != XR_LIR_TYPE_RECORD && shape.kind != XR_LIR_TYPE_TUPLE) return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    const XrLirRecordField *fields = NULL; uint32_t count = 0;
    if (xr_lir_aggregate_fields(module, type, &fields, &count) != XR_LIR_OK) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    spec->kind = shape.kind == XR_LIR_TYPE_TUPLE ? XRT_VALUE_TUPLE : XRT_VALUE_RECORD;
    spec->alignment = 1; spec->field_count = count;
    bool value_record = shape.kind == XR_LIR_TYPE_RECORD && xr_lir_inline_aggregate_type(module, type);
    if (!count) {
        /* Portable C has no empty structure: one private byte carries the
         * record, and a declared alignment pads that one home. */
        spec->size = 1;
        uint32_t declared = declared_record_alignment(module, type);
        if (shape.kind == XR_LIR_TYPE_RECORD && declared) {
            spec->alignment = declared; spec->size = declared;
        }
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    for (uint32_t f = 0; f < count; ++f) {
        XrtValuePlanSpec child;
        if (xrt_value_plan_view(shaped_dependency(set, fields[f].type, fields[f].array_element), &child) != XRT_MANAGED_OK || !child.size)
            return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        spec->dynamic_owners |= child.dynamic_owners;
        spec->record_scalar_optionals |= value_record && xr_lir_record_scalar_optional(module, fields[f].type);
        spec->record_json_fields |= value_record && xr_lir_json_scalar_type(module, fields[f].type);
        spec->record_enum_fields |= value_record && xr_lir_enum_field(module, fields[f].type);
        spec->record_array_rows |= value_record && fields[f].type == XR_LIR_ARRAY &&
            xr_lir_array_of_rows(module, fields[f].array_element);
        if (child.alignment > spec->alignment) spec->alignment = child.alignment;
        if (!align_size(&spec->size, child.alignment) || !extent_add(&spec->size, child.size, 1) ||
            !extent_add(&spec->owned_count, child.owned_count, 1)) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    }
    if (!align_size(&spec->size, spec->alignment) || !extent_add(scratch_bytes, count, sizeof(XrtValueSlotSpec)) ||
        !extent_add(scratch_bytes, spec->owned_count, sizeof(size_t))) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    if (shape.kind == XR_LIR_TYPE_RECORD) {
        /* A declared align(N) raises the record above its fields and pads the
         * total size; a promise below the natural alignment cannot be kept. */
        uint32_t declared = declared_record_alignment(module, type);
        if (declared) {
            if (declared < spec->alignment) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
            spec->alignment = declared;
            if (!align_size(&spec->size, declared)) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
        }
    }
    return XR_LIR_VALUE_LAYOUT_OK;
}
static void fill_composite(const XrLirModule *module, const XrLirValueLayouts *set, XrLirType type,
    XrtValuePlanSpec *spec, void *scratch) {
    size_t *owned;
    if (spec->kind == XRT_VALUE_CELL || spec->kind == XRT_VALUE_CLASS || xrt_value_kind_is_handle(spec->kind) ||
        xrt_value_kind_is_hash(spec->kind)) {
        owned = scratch; *owned = 0; spec->owned_offsets = owned;
        return;
    }
    if (spec->kind == XRT_VALUE_FUNCTION) {
        XrLirCallableType signature;
        XR_CHECK(xr_lir_callable_type_view(module, type, &signature) == XR_LIR_OK,
            "finished callable contracts stay borrowed during projection");
        XrtValueParameterSpec *parameters = scratch;
        owned = (size_t *)(parameters + signature.parameter_count);
        *owned = offsetof(XrtFunction, owner); spec->owned_offsets = owned;
        spec->signature.parameters = signature.parameter_count ? parameters : NULL;
        for (uint32_t p = 0; p < signature.parameter_count; ++p) {
            XrLirCallableParameter parameter = signature.parameters[p];
            XrLirType payload = xr_lir_lent_payload(module, parameter.type);
            parameters[p] = (XrtValueParameterSpec){
                .type=indirect_dependency(set, payload ? payload : parameter.type, parameter.array_element),
                .mode=parameter.mode, .escaping=parameter.escaping};
        }
        return;
    }
    if (spec->kind == XRT_VALUE_SUM) {
        const XrLirRecordField *fields = NULL; uint32_t field_count = 0;
        const XrLirSumVariant *variants = NULL; uint32_t variant_count = 0;
        XR_CHECK(xr_lir_sum_variants(module, type, &fields, &field_count, &variants, &variant_count) == true &&
            field_count == spec->field_count && variant_count == spec->sum.variant_count,
            "sum variant ranges stay borrowed during projection");
        XrtValueSlotSpec *slots = scratch;
        XrtValueSumVariantSpec *sum_variants = (XrtValueSumVariantSpec *)(slots + field_count);
        spec->fields = field_count ? slots : NULL; spec->sum.variants = variant_count ? sum_variants : NULL;
        size_t payload = spec->sum.payload_offset;
        for (uint32_t v = 0; v < variant_count; ++v) {
            sum_variants[v] = (XrtValueSumVariantSpec){variants[v].field_begin, variants[v].field_count};
            size_t end = payload;
            for (uint32_t f = 0; f < variants[v].field_count; ++f) {
                uint32_t at = (uint32_t)(variants[v].field_begin + f);
                const XrLirRecordField *field = &fields[at];
                const XrtValuePlan *plan = shaped_dependency(set, field->type, field->array_element);
                XrtValuePlanSpec child;
                XR_CHECK(xrt_value_plan_view(plan, &child) == XRT_MANAGED_OK && child.alignment,
                    "sum field offsets were checked before scratch allocation");
                XR_CHECK(end <= SIZE_MAX - (child.alignment - 1), "sum field alignment overflow was pre-checked");
                size_t offset = (end + child.alignment - 1) & ~(child.alignment - 1);
                slots[at] = (XrtValueSlotSpec){plan, offset, NULL, 0, 0};
                end = offset + child.size;
            }
        }
        return;
    }
    if (spec->kind == XRT_VALUE_NULLABLE) {
        XrtValuePlanSpec child;
        XR_CHECK(xrt_value_plan_view(spec->nullable.element, &child) == XRT_MANAGED_OK, "nullable dependency is independently owned");
        owned = scratch; spec->owned_offsets = owned;
        for (size_t i = 0; i < child.owned_count; ++i) owned[i] = spec->nullable.payload_offset + child.owned_offsets[i];
        return;
    }
    if (!xrt_value_kind_has_fields(spec->kind)) return;
    const XrLirTypeData *row = xr_lir_internal_constructed_data(module, type);
    XR_CHECK(row && row->shape.count == spec->field_count, "each position has one physical field");
    const uint32_t count = row->shape.count;
    if (!count) return;
    const XrLirRecordField repeated = {.type=row->shape.element};
    const bool fixed = xr_lir_fixed_record_array(module, type);
    XR_CHECK(fixed || row->fields, "non-repeated fields belong to the finished module");
    XrtValueSlotSpec *slots = scratch;
    owned = (size_t *)(slots + count);
    spec->fields = slots; spec->owned_offsets = spec->owned_count ? owned : NULL;
    size_t offset = 0, leaves = 0;
    for (uint32_t f = 0; f < count; ++f) {
        const XrLirRecordField *field = fixed ? &repeated : &row->fields[f];
        const XrtValuePlan *plan = shaped_dependency(set, field->type, field->array_element);
        XrtValuePlanSpec child;
        XR_CHECK(xrt_value_plan_view(plan, &child) == XRT_MANAGED_OK && align_size(&offset, child.alignment),
            "record offsets were checked before scratch allocation");
        uint32_t flags = row->class_row && (field->flags & XR_LIR_RECORD_MUTABLE) ? XRT_VALUE_FIELD_MUTABLE : 0;
        if (flags && (field->flags & XR_LIR_RECORD_GUARDED)) flags |= XRT_VALUE_FIELD_GUARDED;
        slots[f] = (XrtValueSlotSpec){plan, offset, field->name, field->name_length, flags};
        for (size_t i = 0; i < child.owned_count; ++i) owned[leaves++] = offset + child.owned_offsets[i];
        offset += child.size;
    }
    XR_CHECK(leaves == spec->owned_count, "every transitive owner leaf has one physical offset");
}
static void order_row(XrLirValueLayouts *set, size_t row) {
    set->values[row].id = (uint32_t)set->count + 1;
    set->ordered[set->count++] = &set->values[row];
}

/* One row's description. SCRATCH holds its vectors. */
typedef struct RowSpec {
    XrtValuePlanSpec spec;
    void *scratch;
    size_t bytes, zero;
} RowSpec;
static XrLirValueLayoutStatus row_spec(const XrLirModule *module, const XrLirValueLayouts *set, size_t row, RowSpec *out) {
    XrtValuePlanSpec *spec = &out->spec;
    uint32_t environment = set->values[row].key.environment_function;
    bool composite = row >= XR_LIR_TYPE_COUNT && row < XR_LIR_TYPE_COUNT + set->constructed;
    XrLirValueLayoutStatus status = environment ? environment_spec(module, set, environment, spec, &out->bytes) :
        composite ? composite_spec(module, set, (XrLirType)row, spec, &out->bytes) :
        scalar_spec(set->values[row].key, spec);
    if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
    if (spec->kind == XRT_VALUE_ARRAY_INLINE) {
        size_t element = 0;
        status = array_dependency(module, set, set->values[row].key.array_element, &element);
        if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
        spec->element = set->values[element].plan;
    }
    if (out->bytes) {
        status = memory_status(xrt_managed_metadata_allocate(set->billing, out->bytes, &out->scratch));
        if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
    }
    if (environment) fill_environment(module, set, environment, spec, out->scratch);
    else if (composite) fill_composite(module, set, (XrLirType)row, spec, out->scratch);
    else if (spec->owned_count) spec->owned_offsets = &out->zero;
    return XR_LIR_VALUE_LAYOUT_OK;
}
static void row_spec_release(const XrLirValueLayouts *set, RowSpec *row) {
    if (row->scratch) xrt_managed_metadata_free(set->billing, row->scratch, row->bytes);
}
static XrLirValueLayoutStatus build_row(const XrLirModule *module, XrLirValueLayouts *set, size_t row) {
    RowSpec built = {0};
    XrLirValueLayoutStatus status = row_spec(module, set, row, &built);
    /* A program can declare a shape the runtime has no plan for. */
    if (status == XR_LIR_VALUE_LAYOUT_OK)
        status = !xrt_value_plan_admits(&built.spec) ? XR_LIR_VALUE_LAYOUT_ARGUMENT :
            memory_status(xrt_value_plan_new(set->billing, &built.spec, &set->values[row].plan));
    row_spec_release(set, &built);
    if (status == XR_LIR_VALUE_LAYOUT_OK) order_row(set, row);
    return status;
}
/* Whether the value of ROW is a pointer to its contents. */
static bool row_defers_contents(const XrLirModule *module, const XrLirValueLayouts *set, size_t row) {
    XrLirValueLayoutKey key = set->values[row].key;
    XrLirTypeView shape;
    if (key.environment_function || key.type == XR_LIR_ARRAY || key.type < XR_LIR_TYPE_COUNT ||
        xr_lir_type_view(module, key.type, &shape) != XR_LIR_OK)
        return key.type == XR_LIR_ARRAY && !key.environment_function;
    return shape.kind == XR_LIR_TYPE_MAP || shape.kind == XR_LIR_TYPE_SET || shape.kind == XR_LIR_TYPE_CALLABLE ||
        shape.kind == XR_LIR_TYPE_SENDER || shape.kind == XR_LIR_TYPE_RECEIVER || shape.kind == XR_LIR_TYPE_CLASS ||
        shape.kind == XR_LIR_TYPE_ITERATOR;
}
/* Whether the group can receive ROW now. A handle is there before its contents,
 * but a class follows the class that it extends. */
static XrLirValueLayoutStatus row_ready(const XrLirModule *module, const XrLirValueLayouts *set, size_t row, bool *ready) {
    size_t index = 0;
    *ready = false;
    if (row_defers_contents(module, set, row)) {
        XrLirType parent = xr_lir_class_parent(module, set->values[row].key.type);
        *ready = !parent || dependency(set, parent);
        return XR_LIR_VALUE_LAYOUT_OK;
    }
    for (uint32_t n = 0; ; ++n) {
        XrLirValueLayoutStatus status = row_dependency(module, set, row, n, &index);
        if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
        if (!index) break;
        if (!set->values[index].plan) return XR_LIR_VALUE_LAYOUT_OK;
    }
    *ready = true;
    return XR_LIR_VALUE_LAYOUT_OK;
}
static XrLirValueLayoutStatus group_add(const XrLirModule *module, XrLirValueLayouts *set, size_t row,
    XrtValuePlan **first) {
    RowSpec built = {0};
    XrLirValueLayoutStatus status = row_spec(module, set, row, &built);
    if (status == XR_LIR_VALUE_LAYOUT_OK)
        status = memory_status(xrt_value_plan_group_add(set->billing, &built.spec, *first, &set->values[row].plan));
    row_spec_release(set, &built);
    if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
    if (!*first) *first = set->values[row].plan;
    order_row(set, row);
    return status;
}
/* The rows from the latest open one to LAST name each other. The handles among
 * them come first, then every other row after those that it contains. */
static XrLirValueLayoutStatus build_group(const XrLirModule *module, XrLirValueLayouts *set, size_t last) {
    const size_t end = set->values[last].next;
    XrtValuePlan *first = NULL;
    XrLirValueLayoutStatus status = XR_LIR_VALUE_LAYOUT_OK;
    for (int contents = 0; contents < 2; ++contents)
        for (bool waiting = true; waiting && status == XR_LIR_VALUE_LAYOUT_OK;) {
            bool added = false;
            waiting = false;
            for (size_t row = set->open; row != end && status == XR_LIR_VALUE_LAYOUT_OK; row = set->values[row].next) {
                if (set->values[row].plan || row_defers_contents(module, set, row) == contents) continue;
                bool ready = false;
                status = row_ready(module, set, row, &ready);
                if (ready) status = group_add(module, set, row, &first);
                added |= ready;
                waiting |= !ready;
            }
            /* A value cannot contain itself without a handle in between. */
            if (waiting && !added && status == XR_LIR_VALUE_LAYOUT_OK) status = XR_LIR_VALUE_LAYOUT_ARGUMENT;
        }
    for (size_t row = set->open; row != end && status == XR_LIR_VALUE_LAYOUT_OK; row = set->values[row].next) {
        if (!row_defers_contents(module, set, row)) continue;
        RowSpec complete = {0};
        status = row_spec(module, set, row, &complete);
        if (status == XR_LIR_VALUE_LAYOUT_OK) xrt_value_plan_group_complete(set->values[row].plan, &complete.spec);
        row_spec_release(set, &complete);
    }
    return status == XR_LIR_VALUE_LAYOUT_OK ? memory_status(xrt_value_plan_group_seal(first)) : status;
}
static void open_row(XrLirValueLayouts *set, size_t row, size_t parent) {
    LayoutRow *entry = &set->values[row];
    entry->visit = entry->low = ++set->visited;
    entry->parent = parent;
    entry->open = true;
    entry->next = set->open;
    set->open = row;
}
/* Build what ROOT names before ROOT itself. Rows that name each other close
 * together, when the search leaves the first of them that it entered. */
static XrLirValueLayoutStatus build_rows(const XrLirModule *module, XrLirValueLayouts *set, size_t root) {
    if (!set->values[root].needed || set->values[root].visit) return XR_LIR_VALUE_LAYOUT_OK;
    open_row(set, root, 0);
    for (size_t row = root; row;) {
        LayoutRow *entry = &set->values[row];
        size_t index = 0;
        XrLirValueLayoutStatus status = row_dependency(module, set, row, entry->edge++, &index);
        if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
        if (index) {
            const LayoutRow *named = &set->values[index];
            if (index == row) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
            if (!named->visit) {
                open_row(set, index, row);
                row = index;
            } else if (named->open && named->visit < entry->low) entry->low = named->visit;
            continue;
        }
        if (entry->low == entry->visit) {
            if (set->open != row) status = build_group(module, set, row);
            /* An Array row stands for the element identity of a nested Array. */
            else if (!xr_lir_array_collection_element(module, (XrLirType)row)) status = build_row(module, set, row);
            if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
            for (size_t member = set->open; member != entry->next; member = set->values[member].next)
                set->values[member].open = false;
            set->open = entry->next;
        }
        row = entry->parent;
        if (row && entry->low < set->values[row].low) set->values[row].low = entry->low;
    }
    return XR_LIR_VALUE_LAYOUT_OK;
}
XR_FUNCDEF void xr_lir_value_layouts_destroy(XrLirValueLayouts *set) {
    if (!set) return;
    XrtBillingOwner *billing = set->billing;
    for (size_t i = set->rows; i; --i) xrt_value_plan_drop(set->values[i - 1].plan);
    xrt_managed_metadata_free(billing, set, set->bytes);
    xrt_billing_owner_drop(billing);
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_layouts_create(const XrLirModule *module,
    const XrLirValueLayoutKey *roots, size_t count, XrtBillingOwner *billing, XrLirValueLayouts **output) {
    if (!module || !module->finished || module->failure != XR_LIR_OK || !billing || !output || *output || (count && !roots))
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    size_t rows = XR_LIR_TYPE_COUNT + (size_t)module->type_count, bytes = sizeof(XrLirValueLayouts);
    size_t array_rows = (size_t)XR_LIR_ARRAY_FAMILY_COUNT + module->inline_array_count;
    if (!extent_add(&rows, array_rows, 1) || !extent_add(&rows,module->function_count,1) ||
        !extent_add(&bytes, rows, sizeof(LayoutRow)) ||
        !extent_add(&bytes, rows, sizeof(LayoutRow *)) ||
        !extent_add(&bytes, module->type_count, sizeof(XrLirOwnershipTypeFact)))
        return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    if (rows > UINT32_MAX) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
    if (!xrt_billing_owner_retain(billing)) return XR_LIR_VALUE_LAYOUT_REFCOUNT;
    void *memory = NULL;
    XrLirValueLayoutStatus status = memory_status(xrt_managed_metadata_allocate(billing, bytes, &memory));
    if (status != XR_LIR_VALUE_LAYOUT_OK) { xrt_billing_owner_drop(billing); return status; }
    XrLirValueLayouts *set = memory;
    *set = (XrLirValueLayouts){.billing=billing, .bytes=bytes, .rows=rows,
        .constructed=module->type_count,.array_rows=array_rows,.functions=module->function_count};
    set->ordered = (LayoutRow **)(set->values + rows);
    set->types = (XrLirOwnershipTypeFact *)(set->ordered + rows);
    for (size_t i = 0; i < rows; ++i) set->values[i] = (LayoutRow){.key={(XrLirType)i, 0, 0}};
    size_t arrays = XR_LIR_TYPE_COUNT + set->constructed, environments = arrays + array_rows;
    for (size_t i = 0; i < XR_LIR_ARRAY_FAMILY_COUNT; ++i)
        set->values[arrays + i].key = (XrLirValueLayoutKey){XR_LIR_ARRAY, xr_lir_internal_array_element_at((uint32_t)i),0};
    for (uint32_t t = 0; t < module->type_count; ++t) {
        uint32_t ordinal = module->types[t].inline_array_ordinal;
        if (!ordinal) continue;
        XrLirType element = XR_LIR_TYPE_COUNT + t;
        set->values[element].inline_array_ordinal = ordinal;
        set->values[arrays + XR_LIR_ARRAY_FAMILY_COUNT + ordinal - 1].key = (XrLirValueLayoutKey){XR_LIR_ARRAY, element, 0};
    }
    for (uint32_t f = 0; f < module->function_count; ++f)
        set->values[environments + f].key = (XrLirValueLayoutKey){module->functions[f].closure.callable,0,f + 1};
    for (size_t i = 0; i < count && status == XR_LIR_VALUE_LAYOUT_OK; ++i) {
        size_t index = 0;
        status = key_index(set, roots[i], &index);
        if (status == XR_LIR_VALUE_LAYOUT_OK) need_row(set, index);
    }
    if (status == XR_LIR_VALUE_LAYOUT_OK) status = mark_dependencies(module, set);
    // Scalar Array families have no inline dependencies and precede aggregates.
    for (size_t i = arrays; i < arrays + XR_LIR_ARRAY_FAMILY_COUNT && status == XR_LIR_VALUE_LAYOUT_OK; ++i)
        status = build_rows(module, set, i);
    for (size_t i = 1; i < arrays && status == XR_LIR_VALUE_LAYOUT_OK; ++i) {
        uint32_t ordinal = set->values[i].inline_array_ordinal;
        status = build_rows(module, set, i);
        if (ordinal && status == XR_LIR_VALUE_LAYOUT_OK)
            status = build_rows(module, set, arrays + XR_LIR_ARRAY_FAMILY_COUNT + ordinal - 1);
    }
    for (size_t i = environments; i < rows && status == XR_LIR_VALUE_LAYOUT_OK; ++i)
        status = build_rows(module, set, i);
    for (size_t i = XR_LIR_TYPE_COUNT; i < arrays && status == XR_LIR_VALUE_LAYOUT_OK; ++i) {
        if (!set->values[i].plan) continue;
        XrtValuePlanSpec spec;
        status = memory_status(xrt_value_plan_view(set->values[i].plan, &spec));
        if (status == XR_LIR_VALUE_LAYOUT_OK && (xrt_value_kind_has_fields(spec.kind) || spec.kind == XRT_VALUE_NULLABLE ||
            spec.kind == XRT_VALUE_CELL || spec.kind == XRT_VALUE_CLASS || spec.kind == XRT_VALUE_SUM ||
            xrt_value_kind_is_handle(spec.kind) || xrt_value_kind_is_hash(spec.kind))) {
            XR_CHECK(set->type_count < set->constructed, "each ownership fact belongs to one generated constructed plan");
            set->types[set->type_count++] = (XrLirOwnershipTypeFact){(XrLirType)i, !xrt_value_spec_owner_free(&spec)};
        }
    }
    if (status != XR_LIR_VALUE_LAYOUT_OK) { xr_lir_value_layouts_destroy(set); return status; }
    *output = set;
    return XR_LIR_VALUE_LAYOUT_OK;
}
XR_FUNCDEF size_t xr_lir_value_layouts_count(const XrLirValueLayouts *set) { return set ? set->count : 0; }
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_layouts_ownership(const XrLirValueLayouts *set,
    const XrLirOwnershipTypeFact **types, uint32_t *count) {
    if (!set || !types || !count) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    *types = set->type_count ? set->types : NULL;
    *count = set->type_count;
    return XR_LIR_VALUE_LAYOUT_OK;
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_layouts_get(const XrLirValueLayouts *set,
    XrLirValueLayoutKey key, const XrtValuePlan **output) {
    uint32_t id;
    return xr_lir_value_layouts_lookup(set, key, output, &id);
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_layouts_lookup(const XrLirValueLayouts *set,
    XrLirValueLayoutKey key, const XrtValuePlan **output, uint32_t *id) {
    if (!set || !output || !id) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    size_t index = 0;
    XrLirValueLayoutStatus status = key_index(set, key, &index);
    if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
    if (!set->values[index].plan) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    *output = set->values[index].plan;
    *id = set->values[index].id;
    return XR_LIR_VALUE_LAYOUT_OK;
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_value_layouts_at(const XrLirValueLayouts *set, size_t ordinal,
    XrLirValueLayoutKey *key, const XrtValuePlan **output) {
    if (!set || !key || !output || ordinal >= set->count) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    const LayoutRow *row = set->ordered[ordinal];
    XR_CHECK(row && row->plan, "a sealed ordinal names its independently owned receiving plan");
    *key = row->key; *output = row->plan;
    return XR_LIR_VALUE_LAYOUT_OK;
}

typedef struct ErrorRewrite {
    const uint8_t *next;
    size_t remaining;
    uint8_t *output;
    size_t capacity, count;
} ErrorRewrite;
static bool rewrite_read(ErrorRewrite *r, uint32_t *word) {
    if (r->remaining < 4) return false;
    *word = xr_error_metadata_u32(r->next);
    r->next += 4; r->remaining -= 4;
    return true;
}
static bool rewrite_bytes(ErrorRewrite *r, const void *bytes, size_t length) {
    if (length > r->capacity - r->count) return false;
    if (r->output && length) memcpy(r->output + r->count, bytes, length);
    r->count += length;
    return true;
}
static bool rewrite_word(ErrorRewrite *r, uint32_t word) {
    uint8_t raw[4] = {(uint8_t)word, (uint8_t)(word >> 8), (uint8_t)(word >> 16), (uint8_t)(word >> 24)};
    return rewrite_bytes(r, raw, sizeof(raw));
}
static bool rewrite_copy(ErrorRewrite *r, uint32_t *word) {
    return rewrite_read(r, word) && rewrite_word(r, *word);
}
static bool rewrite_name(ErrorRewrite *r) {
    uint32_t length = 0;
    if (!rewrite_copy(r, &length) || !length || length > r->remaining || !rewrite_bytes(r, r->next, length))
        return false;
    r->next += length; r->remaining -= length;
    return true;
}
/* What a field's type describes holds no type key, so its words stay as they
 * are. The plan says how far they reach. */
static bool rewrite_value(ErrorRewrite *r, const XrtValuePlan *plan, int depth);
static bool rewrite_fields(ErrorRewrite *r, const XrtValuePlan *plan, int depth) {
    XrtValuePlanSpec body;
    uint32_t fields;
    if (xrt_value_plan_view(plan,&body) != XRT_MANAGED_OK || !rewrite_name(r) || !rewrite_copy(r,&fields) ||
        fields != body.field_count) return false;
    for (uint32_t f=0; f<fields; ++f)
        if (!rewrite_value(r,body.fields[f].type,depth+1)) return false;
    return true;
}
static bool rewrite_variants(ErrorRewrite *r, const XrtValuePlanSpec *sum, int depth) {
    uint32_t kind, variants, fields, seen = 0;
    if (!rewrite_copy(r,&kind) || (kind != XR_ERROR_METADATA_ENUM && kind != XR_ERROR_METADATA_UNION)) return false;
    const bool named = kind == XR_ERROR_METADATA_ENUM;
    if ((named && !rewrite_name(r)) || !rewrite_copy(r,&variants) || variants != sum->sum.variant_count) return false;
    for (uint32_t v=0; v<variants; ++v) {
        fields = 1;
        if (named && (!rewrite_name(r) || !rewrite_copy(r,&fields))) return false;
        if (fields > sum->field_count - seen) return false;
        for (uint32_t f=0; f<fields; ++f)
            if ((named && !rewrite_name(r)) || !rewrite_value(r,sum->fields[seen++].type,named ? depth+1 : depth)) return false;
    }
    return seen == sum->field_count;
}
static bool rewrite_value(ErrorRewrite *r, const XrtValuePlan *plan, int depth) {
    XrtValuePlanSpec shape;
    if (xrt_value_plan_view(plan,&shape) != XRT_MANAGED_OK) return false;
    if (xrt_value_task_key_leaf(shape.kind) || xrt_value_kind_is_scalar_array(shape.kind) ||
        shape.kind == XRT_VALUE_MAP_STRING_I64 || xr_value_format_depth_exceeded(depth)) return true;
    switch (shape.kind) {
    case XRT_VALUE_ARRAY_INLINE: case XRT_VALUE_SET: return rewrite_value(r,shape.element,depth+1);
    case XRT_VALUE_MAP: return rewrite_value(r,shape.key,depth+1) && rewrite_value(r,shape.element,depth+1);
    case XRT_VALUE_NULLABLE: return rewrite_value(r,shape.nullable.element,depth);
    case XRT_VALUE_TUPLE:
        for (size_t f=0; f<shape.field_count; ++f)
            if (!rewrite_value(r,shape.fields[f].type,depth+1)) return false;
        return true;
    case XRT_VALUE_CLASS: return !shape.class_storage && rewrite_fields(r,shape.element,depth);
    case XRT_VALUE_RECORD: return rewrite_fields(r,plan,depth);
    case XRT_VALUE_SUM: return rewrite_variants(r,&shape,depth);
    default: return false;
    }
}
/* Keep the nominal LIR key for admission and add the size and the row of its
 * physical image before materializing either product's diagnostic literal. */
static XrLirValueLayoutStatus rewrite_error_row(const XrLirValueLayouts *set, ErrorRewrite *r,
    XrtValuePlanSpec *sum) {
    uint32_t key, id;
    const XrtValuePlan *plan = NULL;
    if (!rewrite_copy(r, &key)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){key, 0, 0}, &plan, &id) != XR_LIR_VALUE_LAYOUT_OK)
        return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    return xrt_value_plan_view(plan, sum) == XRT_MANAGED_OK && sum->kind == XRT_VALUE_SUM &&
        sum->size <= UINT32_MAX && rewrite_word(r, (uint32_t)sum->size) && rewrite_word(r, id) ?
        XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_ARGUMENT;
}
/* One field of that sum: its LIR key becomes its image row and its offset. */
static XrLirValueLayoutStatus rewrite_error_slot(const XrLirValueLayouts *set, ErrorRewrite *r,
    const XrtValuePlanSpec *sum, size_t slot, const XrtValuePlan **plan) {
    uint32_t type = 0, element = 0, id = 0;
    if (slot >= sum->field_count || !rewrite_read(r, &type) || !rewrite_read(r, &element))
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (xr_lir_value_layouts_lookup(set, (XrLirValueLayoutKey){type, element, 0}, plan, &id) != XR_LIR_VALUE_LAYOUT_OK)
        return XR_LIR_VALUE_LAYOUT_UNSUPPORTED;
    return *plan == sum->fields[slot].type && rewrite_word(r, id) &&
        rewrite_word(r, (uint32_t)sum->fields[slot].offset) ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_ARGUMENT;
}
/* Malformed input is ARGUMENT, a missing key UNSUPPORTED, a short buffer OVERFLOW. */
static XrLirValueLayoutStatus rewrite_enum(const XrLirValueLayouts *set, ErrorRewrite *r) {
    uint32_t word = 0, variants = 0, arguments = 0;
    size_t slot = 0;
    XrtValuePlanSpec sum;
    XrLirValueLayoutStatus row = rewrite_error_row(set, r, &sum);
    if (row != XR_LIR_VALUE_LAYOUT_OK) return row;
    if (!rewrite_copy(r, &word)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (!rewrite_copy(r, &variants) || !variants || !rewrite_copy(r, &arguments) ||
        !rewrite_name(r) || !rewrite_name(r)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    for (uint32_t a = 0; a < arguments; ++a)
        if (!rewrite_copy(r, &word) || !rewrite_copy(r, &word)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    for (uint32_t v = 0; v < variants; ++v) {
        uint32_t fields = 0;
        if (!rewrite_name(r) || !rewrite_copy(r, &fields)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        for (uint32_t f = 0; f < fields; ++f) {
            const XrtValuePlan *plan = NULL;
            row = rewrite_error_slot(set, r, &sum, slot++, &plan);
            if (row != XR_LIR_VALUE_LAYOUT_OK) return row;
            if (!rewrite_name(r) || !rewrite_value(r, plan, 1)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
        }
    }
    return rewrite_copy(r, &word) && word <= 1 ? XR_LIR_VALUE_LAYOUT_OK : XR_LIR_VALUE_LAYOUT_ARGUMENT;
}
/* One record from its header: the header changes form, an enum record
 * rewrites its fields, and a union record rewrites its member types and then
 * each embedded member record. */
static XrLirValueLayoutStatus rewrite_record(const XrLirValueLayouts *set, ErrorRewrite *r, bool member) {
    uint32_t version = 0, form = 0, kind = 0;
    if (!rewrite_read(r, &version) || !rewrite_read(r, &form) || !rewrite_read(r, &kind) ||
        version != XR_ERROR_METADATA_VERSION || form != XR_ERROR_METADATA_LIR_KEYS ||
        (kind != XR_ERROR_METADATA_ENUM && (member || kind != XR_ERROR_METADATA_UNION)) ||
        !rewrite_word(r, version) || !rewrite_word(r, XR_ERROR_METADATA_IMAGE_IDS) || !rewrite_word(r, kind))
        return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (kind == XR_ERROR_METADATA_ENUM) return rewrite_enum(set, r);
    XrtValuePlanSpec sum;
    XrLirValueLayoutStatus row = rewrite_error_row(set, r, &sum);
    if (row != XR_LIR_VALUE_LAYOUT_OK) return row;
    uint32_t word = 0, members = 0;
    if (!rewrite_copy(r, &word)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (!rewrite_copy(r, &members) || members < 2) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    for (uint32_t n = 0; n < members; ++n) {
        const XrtValuePlan *plan = NULL;
        row = rewrite_error_slot(set, r, &sum, n, &plan);
        if (row != XR_LIR_VALUE_LAYOUT_OK) return row;
    }
    for (uint32_t n = 0; n < members; ++n) {
        XrLirValueLayoutStatus status = rewrite_record(set, r, true);
        if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
    }
    return XR_LIR_VALUE_LAYOUT_OK;
}
XR_FUNCDEF XrLirValueLayoutStatus xr_lir_error_metadata_resolve(const XrLirValueLayouts *set,
    const uint8_t *metadata, size_t length, uint8_t *output, size_t capacity, size_t *written) {
    if (!set || !metadata || !written || (output ? !capacity : capacity)) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    ErrorRewrite measure = {metadata, length, NULL, SIZE_MAX, 0};
    XrLirValueLayoutStatus status = rewrite_record(set, &measure, false);
    if (status != XR_LIR_VALUE_LAYOUT_OK) return status;
    if (measure.remaining) return XR_LIR_VALUE_LAYOUT_ARGUMENT;
    if (output) {
        if (measure.count > capacity) return XR_LIR_VALUE_LAYOUT_OVERFLOW;
        ErrorRewrite write = {metadata, length, output, measure.count, 0};
        XR_CHECK(rewrite_record(set, &write, false) == XR_LIR_VALUE_LAYOUT_OK && write.count == measure.count,
            "a measured error metadata rewrite writes the same bytes");
    }
    *written = measure.count;
    return XR_LIR_VALUE_LAYOUT_OK;
}
