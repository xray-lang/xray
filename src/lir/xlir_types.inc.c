/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_types.inc.c - Interning and receiving physical type shapes
 *
 * KEY CONCEPT:
 *   Type metadata belongs to the SSA owner. Hash tables contain ordinals,
 *   and growth never leaves pointers into an old descriptor vector.
 */
#include "xlir_map.h"
#include "xlir_pod.h"
#include "shared/xr_json_arms.h"
#include "../types/xty_task_result.h"
#include "xlir_callable_types.inc.c"
#include "xlir_record_identity.inc.c"

enum { LIR_SUM_PAYLOADLESS_ENUM = 1u << 1, LIR_SUM_ERROR_UNION = 1u << 2,
    LIR_SUM_JSON_SCALAR = 1u << 3, LIR_SUM_RECURSIVE_ARRAY = 1u << 4, LIR_SUM_TASK_RESULT = 1u << 8 };

static const XrLirRecordIdentity lir_task_result_identity = {
    .module = "builtin:task", .module_length = sizeof("builtin:task") - 1,
    .name = "TaskResult", .name_length = sizeof("TaskResult") - 1, .flags = LIR_SUM_TASK_RESULT};

static bool lir_fixed_shape(XrLirTypeView shape) {
    return shape.kind == XR_LIR_TYPE_FIXED_ARRAY && xr_lir_fixed_element_size(shape.element) &&
        shape.count && shape.count <= 65535;
}

XR_FUNC uint32_t xr_lir_constructed_type_count(const XrLirModule *m) {
    return xr_lir_module_is_readable(m) ? m->type_count : 0;
}

static bool lir_nullable_array_shape(XrLirTypeView shape) {
    return shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_ARRAY;
}

static bool lir_channel_kind(XrLirTypeKind kind) {
    return kind == XR_LIR_TYPE_SENDER || kind == XR_LIR_TYPE_RECEIVER;
}
/* Whether the row's Array payload names its element beside the shape. */
static bool lir_array_payload_shape(XrLirTypeView shape) {
    return shape.element == XR_LIR_ARRAY && (shape.kind == XR_LIR_TYPE_NULLABLE || lir_channel_kind(shape.kind));
}

static uint32_t lir_type_hash(XrLirTypeView shape, const XrLirCallableType *callable,
    XrLirType cell_element, const XrLirRecordField *record, const XrLirRecordIdentity *identity,
    const XrLirSumVariant *variants) {
    uint32_t fields[] = {(uint32_t)shape.kind, shape.element, shape.count};
    uint32_t hash = xr_hash_bytes(fields, sizeof(fields));
    if (shape.kind == XR_LIR_TYPE_SUM && identity && identity->name)
        return lir_record_identity_hash(identity);
    if (shape.kind == XR_LIR_TYPE_TUPLE) {
        for (uint32_t f = 0; f < shape.count; ++f) {
            hash = (hash ^ record[f].type) * UINT32_C(16777619);
            hash = (hash ^ record[f].array_element) * UINT32_C(16777619);
        }
    }
    if (shape.kind == XR_LIR_TYPE_SUM && variants) {
        for (uint32_t v = 0; v < shape.count; ++v) {
            hash = (hash ^ variants[v].field_begin) * UINT32_C(16777619);
            hash = (hash ^ variants[v].field_count) * UINT32_C(16777619);
            for (uint32_t f = 0; f < variants[v].field_count; ++f) {
                hash = (hash ^ record[variants[v].field_begin + f].type) * UINT32_C(16777619);
                hash = (hash ^ record[variants[v].field_begin + f].array_element) * UINT32_C(16777619);
            }
        }
    }
    if (shape.kind == XR_LIR_TYPE_RECORD) return lir_record_identity_hash(identity);
    if (shape.kind == XR_LIR_TYPE_CELL || lir_array_payload_shape(shape))
        hash ^= xr_hash_bytes(&cell_element, sizeof(cell_element));
    return shape.kind == XR_LIR_TYPE_CALLABLE ? lir_callable_hash(hash, callable) : hash;
}

static bool lir_tuple_fields_equal(const XrLirRecordField *left,
    const XrLirRecordField *right, uint32_t count) {
    for (uint32_t f = 0; f < count; ++f)
        if (left[f].type != right[f].type || left[f].array_element != right[f].array_element) return false;
    return true;
}

static bool lir_sum_shape_equal(const XrLirTypeData *found, XrLirTypeView shape,
    const XrLirRecordField *fields, const XrLirSumVariant *variants) {
    if (found->shape.count != shape.count || !variants || !found->variants ||
        found->variant_count != shape.count) return false;
    for (uint32_t v = 0; v < shape.count; ++v)
        if (found->variants[v].field_begin != variants[v].field_begin ||
            found->variants[v].field_count != variants[v].field_count) return false;
    for (uint32_t f = 0; f < shape.count; ++f) {
        XrLirSumVariant variant = variants[f];
        for (uint32_t n = 0; n < variant.field_count; ++n) {
            XrLirRecordField field = fields[variant.field_begin + n];
            if (found->fields[variant.field_begin + n].type != field.type ||
                found->fields[variant.field_begin + n].array_element != field.array_element) return false;
        }
    }
    return true;
}
static uint32_t lir_type_slot(const XrLirModule *m, XrLirTypeView shape,
    const XrLirCallableType *callable, XrLirType cell_element, const XrLirRecordField *record,
    const XrLirRecordIdentity *identity, const XrLirSumVariant *variants) {
    uint32_t slot = lir_type_hash(shape, callable, cell_element, record, identity, variants) & (m->type_index_capacity - 1);
    while (m->type_index[slot]) {
        const XrLirTypeData *found = &m->types[m->type_index[slot] - 1];
        if (shape.kind == XR_LIR_TYPE_RECORD && found->shape.kind == shape.kind &&
            lir_record_identity_equal(&found->record, identity)) break;
        if (shape.kind == XR_LIR_TYPE_SUM && found->shape.kind == shape.kind) {
            bool nominal = identity && identity->name;
            if (nominal ? found->record.name && found->record.flags == identity->flags &&
                    lir_record_identity_equal(&found->record, identity) :
                !found->record.name && lir_sum_shape_equal(found, shape, record, variants)) break;
        }
        if (shape.kind != XR_LIR_TYPE_RECORD && found->shape.kind == shape.kind && found->shape.element == shape.element &&
            found->shape.count == shape.count && found->cell_element == cell_element &&
            (shape.kind != XR_LIR_TYPE_TUPLE || lir_tuple_fields_equal(found->fields, record, shape.count)) &&
            shape.kind != XR_LIR_TYPE_SUM &&
            (shape.kind != XR_LIR_TYPE_CALLABLE || lir_callable_equal(&found->callable, callable)))
            break;
        slot = (slot + 1) & (m->type_index_capacity - 1);
    }
    return slot;
}

static bool lir_type_index_rebuild(XrLirModule *m, uint64_t next) {
    if (next > UINT32_MAX || next > SIZE_MAX / sizeof(*m->type_index)) {
        lir_fail(m, XR_LIR_OUT_OF_MEMORY);
        return false;
    }
    uint32_t *index = lir_allocate(m, (size_t)next, sizeof(*index));
    if (!index) return false;
    memset(index, 0, (size_t)next * sizeof(*index));
    for (uint32_t n = 0; n < m->type_count; ++n) {
        uint32_t slot = lir_type_hash(m->types[n].shape, &m->types[n].callable,
            m->types[n].cell_element, m->types[n].fields, &m->types[n].record,
            m->types[n].variants) & ((uint32_t)next - 1);
        while (index[slot]) slot = (slot + 1) & ((uint32_t)next - 1);
        index[slot] = n + 1;
    }
    xr_free(m->type_index);
    m->type_index = index;
    m->type_index_capacity = (uint32_t)next;
    return true;
}

static bool lir_type_index_grow(XrLirModule *m) {
    return lir_type_index_rebuild(m, m->type_index_capacity ? (uint64_t)m->type_index_capacity * 2 : 16);
}

/* A class can hold a function whose signature names the class. The handle of
 * the class has a fixed layout, so its row may come before the row of its
 * fields. It is open for the rows between the two, and only a signature may
 * name it there. Everything else needs the fields first, which leaves the
 * signature as the one way back and keeps every other walk finite. */
static uint32_t lir_class_ready(const XrLirTypeData *row, uint32_t ordinal) {
    return row->shape.kind == XR_LIR_TYPE_CLASS && row->shape.element >= XR_LIR_TYPE_COUNT + ordinal ?
        row->shape.element - XR_LIR_TYPE_COUNT + 1 : ordinal;
}
static bool lir_class_open(const XrLirModule *m, XrLirType type, uint32_t earlier) {
    if (type < XR_LIR_TYPE_COUNT || type >= XR_LIR_TYPE_COUNT + earlier) return false;
    const XrLirTypeData *row = &m->types[type - XR_LIR_TYPE_COUNT];
    return row->shape.kind == XR_LIR_TYPE_CLASS && (row->shape.element < XR_LIR_TYPE_COUNT ||
        row->shape.element >= XR_LIR_TYPE_COUNT + earlier);
}
static bool lir_names_open_class(const XrLirModule *m, const XrLirTypeData *row, uint32_t field_count,
    uint32_t earlier) {
    XrLirTypeKind kind = row->shape.kind;
    bool signature = kind == XR_LIR_TYPE_CALLABLE;
    if ((!signature && kind != XR_LIR_TYPE_VALUE_REF && lir_class_open(m, row->shape.element, earlier)) ||
        lir_class_open(m, row->cell_element, earlier) || lir_class_open(m, row->class_parent, earlier) ||
        (signature && lir_class_open(m, row->callable.result_element, earlier))) return true;
    for (uint32_t p = 0; signature && p < row->callable.parameter_count; ++p)
        if (lir_class_open(m, row->callable.parameters[p].array_element, earlier)) return true;
    for (uint32_t f = 0; f < field_count; ++f)
        if (lir_class_open(m, row->fields[f].type, earlier) ||
            lir_class_open(m, row->fields[f].array_element, earlier)) return true;
    for (uint32_t a = 0; row->record.arguments && a < row->record.argument_count; ++a)
        if (lir_class_open(m, row->record.arguments[a].type, earlier) ||
            lir_class_open(m, row->record.arguments[a].array_element, earlier)) return true;
    return false;
}

static bool lir_cell_payload_valid(const XrLirModule *m, XrLirType payload,
    XrLirType element, uint32_t ordinal) {
    if (!xr_lir_internal_type_valid(m, payload, true) || payload >= XR_LIR_TYPE_COUNT + ordinal) return false;
    if (payload == XR_LIR_ARRAY) return xr_lir_internal_array_family(element) != UINT32_MAX;
    if (element) return false;
    if (xr_lir_internal_slice_type(m, payload)) return false;
    if (payload < XR_LIR_TYPE_COUNT) return lir_pod_scalar(payload) < XR_POD_SCALAR_COUNT ||
        payload == XR_LIR_STRING || payload == XR_LIR_MAP_STRING_I64;
    /* Class field guards assume a single executor. Cells cannot transport
     * Class handles across that boundary. */
    while (payload >= XR_LIR_TYPE_COUNT) {
        XrLirTypeView shape = m->types[payload - XR_LIR_TYPE_COUNT].shape;
        if (shape.kind != XR_LIR_TYPE_NULLABLE) return shape.kind != XR_LIR_TYPE_CLASS;
        if (shape.element >= payload) return false;
        payload = shape.element;
    }
    return true;
}

static bool lir_type_element_valid(const XrLirModule *m, XrLirTypeView shape, XrLirType element, uint32_t ordinal) {
    if (shape.kind == XR_LIR_TYPE_CELL) return lir_cell_payload_valid(m, shape.element, element, ordinal);
    if (lir_nullable_array_shape(shape)) return element == XR_LIR_I1 || element == XR_LIR_U8 || element == XR_LIR_I64 ||
        element == XR_LIR_STRING || element == XR_LIR_F64 ||
        (element >= XR_LIR_TYPE_COUNT && element - XR_LIR_TYPE_COUNT < ordinal &&
            xr_lir_internal_array_element(m, element));
    if (lir_array_payload_shape(shape)) return element < XR_LIR_TYPE_COUNT + ordinal &&
        !xr_lir_task_handle(element) && xr_lir_internal_array_element(m, element);
    return element == XR_LIR_TYPE_INVALID;
}

XR_FUNC uint32_t xr_lir_internal_enum_tag_count(const XrLirModule *module, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(module,type);
    if (!data || data->shape.kind != XR_LIR_TYPE_SUM || data->record.flags != LIR_SUM_PAYLOADLESS_ENUM)
        return 0;
    return data->variant_count;
}
static bool lir_payloadless_nominal_enum(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && data->shape.kind == XR_LIR_TYPE_SUM && data->record.name && !data->fields;
}

XR_FUNC bool xr_lir_tuple_field_type(const XrLirModule *m, XrLirType type, XrLirType array_element) {
    if (type == XR_LIR_ARRAY)
        return xr_lir_tuple_scalar_array_element(array_element) ||
            xr_lir_array_collection_backing(m, array_element) || xr_lir_class_replaceable_inline_element(m, array_element) ||
            xr_lir_recursive_array_element(m, array_element);
    XrLirTypeView shape;
    bool optional_i64 = xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE && shape.element == XR_LIR_I64;
    return !array_element && (lir_inline_scalar(type) || xr_lir_internal_fixed_array_type(m, type) ||
        xr_lir_recursive_array_sum_type(m, type) || xr_lir_map_element(type) ||
        xr_lir_json_scalar_type(m, type) || xr_lir_json_map_element(m, type) || xr_lir_record_map_element(m, type) ||
        type == XR_LIR_STRING || optional_i64 || xr_lir_channel_endpoint(m, type) || xr_lir_inline_aggregate_type(m, type) ||
        xr_lir_function_owner_type(m, type) ||
        lir_payloadless_nominal_enum(m, type) || xr_lir_timeout_union(m,type,NULL) ||
        (xr_lir_class_payload(m, type, NULL) && !xr_lir_class_storage(m, type)));
}

/* Copying a plain value needs no count, and nothing has to release it. */
static bool lir_plain_type(const XrLirModule *m, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT) return type == XR_LIR_UNIT || lir_pod_scalar(type) < XR_POD_SCALAR_COUNT;
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && (row->plain || lir_fixed_shape(row->shape));
}

static uint32_t lir_row_fields(const XrLirTypeData *row) {
    uint32_t count = 0;
    if (row->shape.kind == XR_LIR_TYPE_RECORD || row->shape.kind == XR_LIR_TYPE_TUPLE) return row->shape.count;
    for (uint32_t v = 0; row->shape.kind == XR_LIR_TYPE_SUM && v < row->variant_count; ++v) count += row->variants[v].field_count;
    return count;
}

static bool lir_plain_shape(const XrLirModule *m, XrLirTypeView shape, const XrLirRecordField *fields, uint32_t count) {
    if (shape.kind == XR_LIR_TYPE_NULLABLE) return lir_plain_type(m, shape.element);
    if (shape.kind != XR_LIR_TYPE_RECORD && shape.kind != XR_LIR_TYPE_TUPLE && shape.kind != XR_LIR_TYPE_SUM) return false;
    for (uint32_t f = 0; f < count; ++f)
        if (!lir_plain_type(m, fields[f].type)) return false;
    return true;
}

static bool lir_tuple_shape(const XrLirModule *m, XrLirTypeView shape, const XrLirRecordField *fields,
    uint32_t ordinal, XrLirTypeLayout *output) {
    if (shape.element || !fields || !shape.count || shape.count > 65535) return false;
    bool managed = false;
    for (uint32_t f = 0; f < shape.count; ++f) {
        XrLirRecordField field = fields[f];
        if (field.name || field.name_length || field.flags || field.type >= XR_LIR_TYPE_COUNT + ordinal ||
            field.array_element >= XR_LIR_TYPE_COUNT + ordinal)
            return false;
        if (!xr_lir_tuple_field_type(m, field.type, field.array_element)) return false;
        managed |= xr_lir_channel_endpoint(m, field.type) || field.type == XR_LIR_STRING ||
            field.type == XR_LIR_ARRAY || xr_lir_map_element(field.type) || xr_lir_boxed_type(m, field.type) ||
            xr_lir_function_owner_type(m, field.type);
    }
    /* Offsets and extent belong to the common inline plan. Ownership is also
     * needed before that plan exists to construct valid LIR edges. */
    *output = (XrLirTypeLayout){0, 1, 0, managed};
    return true;
}

static bool lir_sum_shape(const XrLirModule *m, XrLirTypeView shape,
    const XrLirRecordField *fields, const XrLirSumVariant *variants, uint32_t ordinal,
    bool recursive_array, XrLirTypeLayout *output, bool *callback_arm) {
    if (shape.element || !shape.count || !variants) return false;
    uint32_t tag = xr_lir_sum_tag_size(shape.count);
    if (tag > 4) return false;
    size_t alignment = tag ? tag : 1, fields_seen = 0, maximum = 0;
    for (uint32_t v = 0; v < shape.count; ++v) {
        XrLirSumVariant variant = variants[v];
        if (variant.field_begin != fields_seen || variant.field_count > SIZE_MAX - fields_seen) return false;
        fields_seen += variant.field_count;
    }
    if (fields_seen > UINT32_MAX) return false;
    if (fields_seen && !fields) return false;
    uint32_t field_count = (uint32_t)fields_seen;
    bool managed = false, deferred = false, backedge = false;
    uint32_t variant_index = 0;
    for (uint32_t f = 0; f < field_count; ++f) {
        XrLirRecordField field = fields[f];
        if (field.flags || (field.type < XR_LIR_TYPE_COUNT && field.type <= XR_LIR_UNIT)) return false;
        if (field.type >= XR_LIR_TYPE_COUNT && field.type >= XR_LIR_TYPE_COUNT + ordinal) return false;
        /* Only this nominal sum's own Array handle can name its row before
         * the sum exists. The handle itself already has a finite layout. */
        if (field.type == XR_LIR_ARRAY && recursive_array && field.array_element == XR_LIR_TYPE_COUNT + ordinal) {
            backedge = true;
        } else if (field.type == XR_LIR_ARRAY) {
            if (!lir_type_element_valid(m, (XrLirTypeView){XR_LIR_TYPE_NULLABLE, XR_LIR_ARRAY, 0},
                    field.array_element, ordinal) || (recursive_array &&
                        !xr_lir_class_reference_array_element(m, field.array_element) &&
                        (xr_lir_internal_array_family(field.array_element) == UINT32_MAX ||
                            xr_lir_task_handle(field.array_element)))) return false;
        } else if (field.array_element || (recursive_array && field.type != XR_LIR_STRING &&
                lir_pod_scalar(field.type) >= XR_POD_SCALAR_COUNT &&
                (!xr_lir_class_payload(m, field.type, NULL) || xr_lir_class_storage(m, field.type)))) return false;
        XrLirTypeLayout child = {0, 1, 0, false};
        if (field.type >= XR_LIR_TYPE_COUNT) {
            XrLirTypeKind kind = m->types[field.type - XR_LIR_TYPE_COUNT].shape.kind;
            if (kind == XR_LIR_TYPE_SLICE || kind == XR_LIR_TYPE_CELL) return false;
            if (kind == XR_LIR_TYPE_CALLABLE) {
                /* Publishing a persistent closure copies one environment
                 * reference. No other owner can be in flight on that arm. */
                while (variant_index < shape.count && f >=
                    variants[variant_index].field_begin + variants[variant_index].field_count) ++variant_index;
                if (variant_index == shape.count || variants[variant_index].field_count != 1) return false;
                const XrLirCallableType *signature = &m->types[field.type - XR_LIR_TYPE_COUNT].callable;
                if (!(signature->flags & XR_LIR_CALLABLE_SENDABLE) || (signature->flags & XR_LIR_CALLABLE_C_ABI))
                    return false;
                *callback_arm = deferred = managed = true;
                continue;
            }
            child = m->types[field.type - XR_LIR_TYPE_COUNT].layout;
        } else {
            XrLirStatus st = xr_lir_type_layout(m, field.type, &child);
            /* Builtin managed fields are the block owners: no Ref, Cell or State. */
            if (st != XR_LIR_OK || (child.managed && field.type != XR_LIR_JSON_CONTAINER &&
                !xr_lir_block_owner_type(m, field.type))) return false;
        }
        /* A tuple's extent belongs to its receiving plan, so a sum carrying one
         * defers its own extent there too and keeps only its ownership here. */
        if (!child.size && field.type >= XR_LIR_TYPE_COUNT && xr_lir_inline_aggregate_type(m, field.type)) {
            deferred = true;
            managed |= child.managed;
            continue;
        }
        if (!child.size || !child.alignment) return false;
        managed |= child.managed;
        if (child.alignment > alignment) alignment = child.alignment;
    }
    if (recursive_array && !backedge) return false;
    if (deferred) {
        *output = (XrLirTypeLayout){0, 1, 0, managed};
        return true;
    }
    size_t payload = (tag + alignment - 1) & ~(alignment - 1);
    for (uint32_t v = 0; v < shape.count; ++v) {
        XrLirSumVariant variant = variants[v];
        size_t end = payload;
        for (uint32_t f = 0; f < variant.field_count; ++f) {
            XrLirTypeLayout child = {0, 1, 0, false};
            XrLirType type = fields[variant.field_begin + f].type;
            if (type >= XR_LIR_TYPE_COUNT) child = m->types[type - XR_LIR_TYPE_COUNT].layout;
            else {
                XrLirStatus st = xr_lir_type_layout(m, type, &child);
                if (st != XR_LIR_OK) return false;
            }
            if (end > SIZE_MAX - (child.alignment - 1)) return false;
            size_t offset = (end + child.alignment - 1) & ~((size_t)child.alignment - 1);
            if (child.size > SIZE_MAX - offset) return false;
            end = offset + child.size;
        }
        if (end > maximum) maximum = end;
    }
    if (maximum > SIZE_MAX - (alignment - 1)) return false;
    size_t size = (maximum + alignment - 1) & ~(alignment - 1);
    if (!size) size = 1;
    if (size > UINT32_MAX) return false;
    /* A managed field makes the sum an owner. Its owners overlap across
     * variants, so the receiving value plan finds them through the tag. */
    *output = (XrLirTypeLayout){size, (uint32_t)alignment, 0, managed};
    return true;
}
/* A value whose bytes are the whole storage that a reference to it names. */
XR_FUNC bool xr_lir_inline_payload(const XrLirModule *m, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT) return type != XR_LIR_I64 && lir_inline_scalar(type);
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    if (!row) return false;
    switch (row->shape.kind) {
        case XR_LIR_TYPE_RECORD: return !row->class_payload_only;
        case XR_LIR_TYPE_TUPLE: case XR_LIR_TYPE_NULLABLE: case XR_LIR_TYPE_SUM: case XR_LIR_TYPE_FIXED_ARRAY: return true;
        case XR_LIR_TYPE_CALLABLE: return xr_lir_function_owner_type(m, type);
        default: return false;
    }
}

static bool lir_shape_layout(const XrLirModule *m, XrLirTypeView shape, const XrLirRecordField *fields,
    const XrLirSumVariant *variants, uint32_t ordinal, bool recursive_array, XrLirTypeLayout *output,
    bool *callback_arm) {
    *callback_arm = false;
    if (shape.kind == XR_LIR_TYPE_ARRAY_ELEMENT) {
        XrLirType nested = xr_lir_array_inner_element(m, shape.element);
        if (shape.count || shape.element >= XR_LIR_TYPE_COUNT + ordinal ||
            (shape.element != XR_LIR_I64 && shape.element != XR_LIR_U8 &&
                shape.element != XR_LIR_F64 && shape.element != XR_LIR_I1 &&
                shape.element != XR_LIR_STRING && !nested && !xr_lir_nullable_array_row(m, shape.element) &&
                !xr_lir_scalar_map_type(shape.element)))
            return false;
        *output = (XrLirTypeLayout){0, 1, 0, false};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_SLICE) {
        if (shape.count > 1 || !xr_lir_array_window_element(shape.element)) return false;
        *output = (XrLirTypeLayout){sizeof(XrtReadonlyArraySlice), _Alignof(XrtReadonlyArraySlice), 0, false};
        return true;
    }
    if (lir_fixed_shape(shape)) {
        uint32_t width = xr_lir_fixed_element_size(shape.element);
        *output = (XrLirTypeLayout){shape.count * width, width, shape.count, false};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_SUM)
        return lir_sum_shape(m, shape, fields, variants, ordinal, recursive_array, output, callback_arm);
    if (shape.kind == XR_LIR_TYPE_TUPLE) return lir_tuple_shape(m, shape, fields, ordinal, output);
    if (shape.kind == XR_LIR_TYPE_RECORD) {
        if (shape.element || shape.count > 65536) return false;
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_CLASS) {
        if (shape.count || shape.element < XR_LIR_TYPE_COUNT || shape.element >= XR_LIR_TYPE_COUNT + ordinal ||
            m->types[shape.element - XR_LIR_TYPE_COUNT].shape.kind != XR_LIR_TYPE_RECORD) return false;
        const XrLirTypeData *row = &m->types[shape.element - XR_LIR_TYPE_COUNT];
        if ((row->record.native_id == XR_NATIVE_DECLARATION_FILE_STORAGE ||
             row->record.native_id == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE ||
             row->record.native_id == XR_NATIVE_DECLARATION_NET_CONN_STORAGE ||
             row->record.native_id == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
             row->record.native_id == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE ||
             row->record.native_id == XR_NATIVE_DECLARATION_BUFFER_STORAGE ||
             row->record.native_id == XR_NATIVE_DECLARATION_BUFFER_MUT_PTR ||
             row->record.native_id == XR_NATIVE_DECLARATION_BUFFER_PTR) && row->shape.count) return false;
        for (uint32_t f = 0; f < row->shape.count; ++f) {
            const XrLirRecordField *field = &row->fields[f];
            if (xr_lir_internal_fixed_array_type(m, field->type) ||
                (field->type == XR_LIR_ARRAY && xr_lir_array_collection_element(m, field->array_element) &&
                    !xr_lir_class_string_matrix_element(m, field->array_element)))
                return false;
        }
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP) {
        if (shape.count || shape.element >= XR_LIR_TYPE_COUNT + ordinal ||
            !xr_lir_json_scalar_type(m, shape.element)) return false;
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_RECORD_MAP) {
        if (shape.count || shape.element < XR_LIR_TYPE_COUNT || shape.element >= XR_LIR_TYPE_COUNT + ordinal)
            return false;
        const XrLirTypeData *row = &m->types[shape.element - XR_LIR_TYPE_COUNT];
        if (row->shape.kind != XR_LIR_TYPE_RECORD || !row->record.name || row->record.native_id ||
            row->class_payload_only) return false;
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_LOCAL_MAP_BINDING) {
        if (shape.count || shape.element >= XR_LIR_TYPE_COUNT + ordinal ||
            (shape.element != XR_LIR_MAP_STRING_STRING && shape.element != XR_LIR_MAP_STRING_BOOL &&
                shape.element != XR_LIR_MAP_STRING_F64 &&
                !xr_lir_record_map_element(m, shape.element))) return false;
        *output = (XrLirTypeLayout){0, 1, 0, true};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_VALUE_REF) {
        if (shape.count || shape.element >= XR_LIR_TYPE_COUNT + ordinal ||
            (!xr_lir_class_payload(m, shape.element, NULL) && !xr_lir_inline_payload(m, shape.element))) return false;
        *output = (XrLirTypeLayout){0, 1, 0, false};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_CALLABLE) {
        *output = (XrLirTypeLayout){0, 1, 0, true};
        return true;
    }
    if (lir_channel_kind(shape.kind)) {
        if (shape.count || shape.element >= XR_LIR_TYPE_COUNT + ordinal || shape.element == XR_LIR_I64 ||
            shape.element == XR_LIR_STRING ||
            (!xr_lir_channel_scalar(shape.element) && !xr_lir_task_owner_argument(m, shape.element))) return false;
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    if (shape.kind == XR_LIR_TYPE_CELL) {
        if (shape.count || shape.element >= XR_LIR_TYPE_COUNT + ordinal) return false;
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    if (shape.kind != XR_LIR_TYPE_NULLABLE || shape.count ||
        shape.element >= XR_LIR_TYPE_COUNT + ordinal) return false;
    if (shape.element >= XR_LIR_TYPE_COUNT) {
        XrLirTypeData child = m->types[shape.element - XR_LIR_TYPE_COUNT];
        if (!child.layout.size && (xr_lir_inline_aggregate_type(m, shape.element) ||
                xr_lir_function_owner_type(m, shape.element))) {
            *output = child.layout;
            return true;
        }
    }
    if (shape.element == XR_LIR_STRING || xr_lir_failure_snapshot(shape.element) ||
        shape.element == XR_LIR_MAP_STRING_I64 || shape.element == XR_LIR_MAP_STRING_STRING ||
        shape.element == XR_LIR_MAP_STRING_BOOL || shape.element == XR_LIR_MAP_STRING_F64 ||
        lir_nullable_array_shape(shape) || xr_lir_boxed_type(m, shape.element)) {
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 0, true};
        return true;
    }
    XrPodLayout payload;
    if (shape.element < XR_LIR_TYPE_COUNT) {
        if (!xr_pod_scalar_layout(lir_pod_scalar(shape.element), &payload)) return false;
    } else {
        XrLirTypeLayout child = m->types[shape.element - XR_LIR_TYPE_COUNT].layout;
        if (child.managed || child.size > UINT32_MAX || xr_lir_internal_slice_type(m, shape.element)) return false;
        payload = (XrPodLayout){(uint32_t)child.size, child.alignment, child.scalar_count};
    }
    XrPodLayout layout;
    if (!xr_pod_nullable_layout(payload, &layout)) return false;
    *output = (XrLirTypeLayout){layout.size, layout.alignment, layout.scalar_count, false};
    return true;
}

XR_FUNC bool xr_lir_record_scalar_optional(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    if (xr_lir_type_view(m, type, &shape) != XR_LIR_OK || shape.kind != XR_LIR_TYPE_NULLABLE)
        return false;
    do {
        if (shape.element >= type) return false;
        type = shape.element;
    } while (type >= XR_LIR_TYPE_COUNT && xr_lir_type_view(m, type, &shape) == XR_LIR_OK &&
        shape.kind == XR_LIR_TYPE_NULLABLE);
    return type == XR_LIR_I64 || type == XR_LIR_I1 || type == XR_LIR_F64;
}

static bool lir_record_fields_valid(const XrLirModule *m, const XrLirRecordField *fields,
    uint32_t count, uint32_t earlier, bool allow_class_fields, bool *class_payload_only) {
    if ((count != 0) != (fields != NULL)) return false;
    for (uint32_t f = 0; f < count; ++f) {
        XrLirRecordField field = fields[f];
        bool matrix = field.type == XR_LIR_ARRAY && xr_lir_class_string_matrix_element(m, field.array_element);
        bool functions = field.type == XR_LIR_ARRAY && xr_lir_function_array_element(m, field.array_element);
        bool replaceable = field.type == XR_LIR_ARRAY && !functions &&
            xr_lir_class_replaceable_inline_element(m, field.array_element);
        bool recursive_array = field.type == XR_LIR_ARRAY &&
            xr_lir_recursive_array_element(m, field.array_element);
        bool guarded_reference = (field.flags & XR_LIR_RECORD_MUTABLE) &&
            (xr_lir_class_reference_field_type(m, field.type) || xr_lir_optional_class_reference(m, field.type));
        bool class_field = allow_class_fields && (xr_lir_atomic_handle(field.type) ||
            xr_lir_internal_class_only_field(m, field.type) ||
            xr_lir_class_map_field(m, field.type) || replaceable || recursive_array ||
            xr_lir_recursive_array_sum_type(m, field.type) ||
            (matrix && (field.flags & XR_LIR_RECORD_MUTABLE)) || guarded_reference);
        if (!lir_record_text_valid(field.name,field.name_length) ||
            (field.flags & ~(XR_LIR_RECORD_PRIVATE|XR_LIR_RECORD_PROTECTED|XR_LIR_RECORD_MUTABLE)) ||
            ((field.flags & (XR_LIR_RECORD_PRIVATE|XR_LIR_RECORD_PROTECTED)) == (XR_LIR_RECORD_PRIVATE|XR_LIR_RECORD_PROTECTED)) ||
            field.type >= XR_LIR_TYPE_COUNT + earlier ||
            (!allow_class_fields && xr_lir_class_optional_enum(m, field.type) &&
                !xr_lir_record_optional_tag_enum(m, field.type)) ||
            (field.type == XR_LIR_ARRAY ? field.array_element >= XR_LIR_TYPE_COUNT + earlier ||
                !(functions || xr_lir_class_array_field_supported(field.array_element) ||
                    (allow_class_fields && (matrix || replaceable || recursive_array)) ||
                    (!allow_class_fields && xr_lir_record_array_field_supported(m, field.array_element,
                        (field.flags & XR_LIR_RECORD_MUTABLE) != 0))) :
                field.array_element || !(field.type == XR_LIR_STRING || lir_inline_scalar(field.type) ||
                    field.type == XR_LIR_RUNE || xr_lir_channel_endpoint(m, field.type) ||
                    (!allow_class_fields && (xr_lir_map_value_type(m, field.type) ||
                        xr_lir_record_scalar_optional(m, field.type) || xr_lir_json_scalar_type(m, field.type) ||
                        xr_lir_internal_fixed_array_type(m, field.type) || xr_lir_record_tag_enum(m, field.type) ||
                        xr_lir_record_rune_enum(m, field.type) ||
                        xr_lir_invoke_string_array_enum(m, field.type) || xr_lir_record_callback_enum(m, field.type))) ||
                    xr_lir_inline_aggregate_type(m, field.type) || xr_lir_class_payload(m, field.type, NULL) ||
                    xr_lir_function_owner_type(m, field.type) || class_field))) return false;
        *class_payload_only |= class_field;
    }
    return true;
}

static const XrLirRecordIdentity lir_json_scalar_identity = {
    .module = "builtin:json", .module_length = sizeof("builtin:json") - 1,
    .name = "JSON.Value", .name_length = sizeof("JSON.Value") - 1, .flags = LIR_SUM_JSON_SCALAR};
static const XrLirRecordField lir_json_scalar_fields[] = {
    {.type = XR_LIR_I1}, {.type = XR_LIR_I64}, {.type = XR_LIR_F64}, {.type = XR_LIR_STRING},
    {.type = XR_LIR_JSON_CONTAINER}, {.type = XR_LIR_JSON_CONTAINER},
};
static const XrLirSumVariant lir_json_scalar_variants[] = {
    [XR_XIR_JSON_NULL_ARM] = {.name = "Null", .name_length = sizeof("Null") - 1},
    [XR_XIR_JSON_BOOL_ARM] = {.name = "Bool", .name_length = sizeof("Bool") - 1, .field_count = 1},
    [XR_XIR_JSON_I64_ARM] = {.name = "I64", .name_length = sizeof("I64") - 1, .field_begin = 1, .field_count = 1},
    [XR_XIR_JSON_F64_ARM] = {.name = "F64", .name_length = sizeof("F64") - 1, .field_begin = 2, .field_count = 1},
    [XR_XIR_JSON_STRING_ARM] = {.name = "String", .name_length = sizeof("String") - 1, .field_begin = 3, .field_count = 1},
    [XR_XIR_JSON_ARRAY_ARM] = {.name = "Array", .name_length = sizeof("Array") - 1, .field_begin = 4, .field_count = 1},
    [XR_XIR_JSON_OBJECT_ARM] = {.name = "Object", .name_length = sizeof("Object") - 1, .field_begin = 5, .field_count = 1},
};
_Static_assert(sizeof(lir_json_scalar_variants) / sizeof(*lir_json_scalar_variants) == XR_XIR_JSON_ARM_COUNT,
    "the JSON value carrier has all governed arms");

static bool lir_json_scalar_key(const XrLirRecordIdentity *identity) {
    return identity && identity->module && identity->name &&
        lir_record_declaration_equal(&lir_json_scalar_identity, identity);
}

static bool lir_json_scalar_valid(XrLirTypeView shape, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, const XrLirSumVariant *variants) {
    if (!lir_json_scalar_key(identity) || identity->native_id || identity->exported ||
        identity->argument_count || identity->arguments ||
        shape.count != sizeof(lir_json_scalar_variants) / sizeof(*lir_json_scalar_variants)) return false;
    for (uint32_t v = 0; v < shape.count; ++v) {
        const XrLirSumVariant *expected = &lir_json_scalar_variants[v];
        XrLirSumVariant actual = variants[v];
        if (actual.field_begin != expected->field_begin || actual.field_count != expected->field_count ||
            actual.name_length != expected->name_length || !actual.name ||
            !xr_lir_internal_name_bytes_equal(actual.name, expected->name, expected->name_length)) return false;
        if (!actual.field_count) continue;
        const XrLirRecordField *field = &fields[actual.field_begin];
        if (field->name || !lir_record_schema_equal(field, &lir_json_scalar_fields[actual.field_begin], 1, true))
            return false;
    }
    return true;
}

/* An error union's identity arguments are its member error enums, one per
 * unnamed single-field variant in the same order, so the member list alone
 * decides the identity even when two members share a display name. */
static bool lir_error_union_valid(const XrLirModule *m, XrLirTypeView shape, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, const XrLirSumVariant *variants, uint32_t earlier) {
    XrLirRecordIdentity key = *identity;
    key.flags = 0;
    if (key.native_id || shape.count < 2 || key.argument_count != shape.count ||
        !lir_record_identity_valid(m, &key, earlier)) return false;
    for (uint32_t v = 0; v < shape.count; ++v) {
        XrLirSumVariant variant = variants[v];
        if (variant.name || variant.name_length || variant.field_count != 1) return false;
        XrLirRecordField field = fields[variant.field_begin];
        if (field.name || field.name_length || field.array_element || key.arguments[v].array_element ||
            field.type != key.arguments[v].type || field.type < XR_LIR_TYPE_COUNT ||
            field.type >= XR_LIR_TYPE_COUNT + earlier) return false;
        const XrLirTypeData *member = &m->types[field.type - XR_LIR_TYPE_COUNT];
        if (member->shape.kind != XR_LIR_TYPE_SUM || !member->record.name || member->record.flags) return false;
        for (uint32_t w = 0; w < v; ++w)
            if (key.arguments[w].type == field.type) return false;
    }
    return true;
}

static bool lir_sum_names_valid(const XrLirModule *m, XrLirTypeView shape, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, const XrLirSumVariant *variants, uint32_t earlier) {
    bool nominal = identity && identity->name;
    if (nominal && identity->module && lir_record_declaration_equal(identity, &lir_task_result_identity)) {
        if (identity->flags != LIR_SUM_TASK_RESULT || identity->native_id || identity->exported ||
            identity->argument_count != 2 || !identity->arguments || shape.count != XR_XIR_TASK_RESULT_COUNT) return false;
        XrLirRecordArgument success = identity->arguments[0];
        XrLirRecordArgument error = identity->arguments[1];
        bool unit = success.type == XR_LIR_UNIT;
        uint32_t first = !unit;
        XrLirRecordIdentity declared = {0};
        return !error.array_element && error.type < XR_LIR_TYPE_COUNT + earlier &&
            (error.type == XR_LIR_UNIT || error.type == XR_LIR_ERASED_ERROR || xr_lir_error_union(m, error.type) ||
                (xr_lir_error_sum_identity(m, error.type, &declared) && !declared.flags && !declared.argument_count)) &&
            variants[XR_XIR_TASK_RESULT_SUCCESS].field_count == first &&
            (unit ? !success.array_element : fields[0].type == success.type && fields[0].array_element == success.array_element) &&
            variants[XR_XIR_TASK_RESULT_ERROR].field_count == 1 && fields[first].type == XR_LIR_ERASED_ERROR &&
            variants[XR_XIR_TASK_RESULT_CANCELLED].field_count == 0;
    }
    if (identity && identity->flags == LIR_SUM_JSON_SCALAR)
        return lir_json_scalar_valid(shape, identity, fields, variants);
    /* A regular named sum cannot acquire the compiler's private identity. */
    if (lir_json_scalar_key(identity)) return false;
    if (nominal && identity->flags == LIR_SUM_ERROR_UNION)
        return lir_error_union_valid(m, shape, identity, fields, variants, earlier);
    bool payloadless = nominal && identity->flags == LIR_SUM_PAYLOADLESS_ENUM;
    if (nominal) {
        XrLirRecordIdentity key = *identity;
        key.flags = 0;
        if (key.native_id || key.argument_count ||
            (identity->flags && !payloadless && identity->flags != LIR_SUM_RECURSIVE_ARRAY) ||
            !lir_record_identity_valid(m, &key, earlier)) return false;
    } else if (identity && identity->flags) return false;
    for (uint32_t v = 0; v < shape.count; ++v) {
        XrLirSumVariant variant = variants[v];
        if (payloadless && variant.field_count) return false;
        if (nominal ? !lir_record_text_valid(variant.name, variant.name_length) :
            variant.name || variant.name_length) return false;
        for (uint32_t n = 0; n < variant.field_count; ++n) {
            XrLirRecordField field = fields[variant.field_begin + n];
            bool requires_collection_union = field.type == XR_LIR_MAP_STRING_BOOL || field.type == XR_LIR_MAP_STRING_F64;
            if (requires_collection_union && (nominal || shape.count != 2 || v != 1 ||
                variants[0].field_count != 1 || variant.field_count != 1 || fields[0].type != XR_LIR_STRING))
                return false;
            /* Field types are the shape's concern; a nominal enum only adds names. */
            if (field.type == XR_LIR_JSON_CONTAINER ||
                (nominal ? !lir_record_text_valid(field.name, field.name_length) :
                field.name || field.name_length)) return false;
        }
    }
    return true;
}

static bool lir_named_sum_equal(const XrLirTypeData *found, XrLirTypeView shape,
    const XrLirRecordIdentity *identity, const XrLirRecordField *fields, const XrLirSumVariant *variants,
    uint32_t field_count) {
    if (!lir_sum_shape_equal(found, shape, fields, variants) ||
        found->record.exported != identity->exported || found->record.flags != identity->flags ||
        !lir_record_schema_equal(found->fields, fields, field_count, true)) return false;
    for (uint32_t v = 0; v < shape.count; ++v)
        if (found->variants[v].name_length != variants[v].name_length ||
            !xr_lir_internal_name_bytes_equal(found->variants[v].name, variants[v].name, variants[v].name_length)) return false;
    return true;
}

static bool lir_class_parent_valid(const XrLirModule *m, XrLirTypeView shape, XrLirType parent, uint32_t earlier) {
    if (!parent) return true;
    if (shape.kind != XR_LIR_TYPE_CLASS || parent < XR_LIR_TYPE_COUNT ||
        parent >= XR_LIR_TYPE_COUNT + earlier) return false;
    const XrLirTypeData *base = &m->types[parent - XR_LIR_TYPE_COUNT];
    if (base->shape.kind != XR_LIR_TYPE_CLASS || lir_class_open(m, parent, earlier) ||
        base->shape.element == shape.element) return false;
    const XrLirTypeData *inherited = &m->types[base->shape.element - XR_LIR_TYPE_COUNT];
    const XrLirTypeData *payload = &m->types[shape.element - XR_LIR_TYPE_COUNT];
    return !inherited->record.native_id && !payload->record.native_id &&
        inherited->shape.count <= payload->shape.count &&
        lir_record_schema_equal(inherited->fields, payload->fields, inherited->shape.count, true);
}
XR_FUNC bool xr_lir_internal_types_valid(const XrLirModule *m) {
    if (m->type_count > m->type_capacity || m->type_count > UINT32_MAX - XR_LIR_TYPE_COUNT ||
        (m->type_capacity && !m->types) || (m->type_index_capacity && !m->type_index) ||
        (m->type_index_capacity & (m->type_index_capacity - 1)) ||
        m->type_count > m->type_index_capacity / 2) return false;
    uint32_t entries = 0;
    for (uint32_t s = 0; s < m->type_index_capacity; ++s) {
        if (m->type_index[s] > m->type_count) return false;
        entries += m->type_index[s] != 0;
    }
    if (entries != m->type_count) return false;
    for (uint32_t n = 0; n < m->type_count; ++n) {
        XrLirTypeData type = m->types[n];
        XrLirTypeLayout expected;
        bool callback_arm;
        bool class_payload_only = false;
        uint32_t ready = lir_class_ready(&type, n);
        if (ready > m->type_count || !lir_shape_layout(m, type.shape, type.fields, type.variants, ready,
                type.record.flags == LIR_SUM_RECURSIVE_ARRAY, &expected, &callback_arm) ||
            callback_arm != type.callback_arm ||
            !lir_class_parent_valid(m, type.shape, type.class_parent, ready) ||
            expected.size != type.layout.size || expected.alignment != type.layout.alignment ||
            expected.scalar_count != type.layout.scalar_count || expected.managed != type.layout.managed ||
            (type.shape.kind == XR_LIR_TYPE_CALLABLE &&
                (type.shape.element != type.callable.result || type.shape.count != type.callable.parameter_count ||
                    !lir_callable_signature_valid(m, &type.callable, n))) ||
            (type.shape.kind != XR_LIR_TYPE_CALLABLE && type.callable.parameters) ||
            (type.shape.kind == XR_LIR_TYPE_RECORD ?
                (!lir_record_fields_valid(m, type.fields, type.shape.count, n, type.class_payload_only,
                     &class_payload_only) || !lir_record_identity_valid(m,&type.record,n) ||
                 !lir_record_payload_identity_valid(&type.record, type.shape.count, class_payload_only) ||
                 !lir_record_name_index_valid(&type)) :
                ((type.shape.kind != XR_LIR_TYPE_TUPLE && type.shape.kind != XR_LIR_TYPE_SUM && type.fields) ||
                 (type.shape.kind != XR_LIR_TYPE_SUM && (
                 type.record.module || type.record.name || type.record.arguments || type.record.module_length ||
                 type.record.name_length || type.record.argument_count || type.record.exported || type.record.flags)) ||
                 type.record_names || type.record_name_capacity)) ||
            (type.shape.kind == XR_LIR_TYPE_SUM ?
                (!type.variants || type.variant_count != type.shape.count ||
                 (type.record.flags == LIR_SUM_RECURSIVE_ARRAY && !type.inline_array_ordinal) ||
                 !lir_sum_names_valid(m,type.shape,&type.record,type.fields,type.variants,n)) :
                (type.variants || type.variant_count)) ||
            class_payload_only != type.class_payload_only ||
            !lir_type_element_valid(m, type.shape, type.cell_element, n) ||
            m->type_index[lir_type_slot(m, type.shape, &type.callable, type.cell_element, type.fields,
                &type.record, type.variants)] != n + 1 ||
            /* Reads the fields, so it follows the checks that they are there. */
            lir_plain_shape(m, type.shape, type.fields, lir_row_fields(&type)) != type.plain ||
            lir_names_open_class(m, &type, lir_row_fields(&type), ready)) return false;
    }
    return lir_record_declarations_valid(m);
}

static bool lir_inline_display_member(const XrLirModule *m, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT)
        return type == XR_LIR_STRING || type == XR_LIR_I64 || type == XR_LIR_F64 || type == XR_LIR_I1;
    return m->types[type - XR_LIR_TYPE_COUNT].inline_display;
}

static bool lir_inline_display_shape(const XrLirModule *m, XrLirTypeView shape, const XrLirRecordField *fields) {
    if (shape.kind == XR_LIR_TYPE_NULLABLE) return lir_inline_display_member(m, shape.element);
    if (shape.kind != XR_LIR_TYPE_TUPLE) return false;
    for (uint32_t i = 0; i < shape.count; ++i)
        if (!lir_inline_display_member(m, fields[i].type)) return false;
    return true;
}

typedef struct LirNominalType {
    const XrLirRecordIdentity *identity;
    bool allow_class_fields;
} LirNominalType;

static XrLirStatus lir_intern_type(XrLirModule *m, XrLirTypeView shape,
    const XrLirCallableType *callable, XrLirType cell_element, XrLirType class_parent, const XrLirRecordField *fields,
    LirNominalType nominal, const XrLirSumVariant *variants, XrLirType *output) {
    const XrLirRecordIdentity *record = nominal.identity;
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    XrLirTypeLayout layout;
    uint32_t field_count = 0;
    if (shape.kind == XR_LIR_TYPE_SUM && variants)
        for (uint32_t v = 0; v < shape.count; ++v) {
            if (variants[v].field_count > UINT32_MAX - field_count) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
            field_count += variants[v].field_count;
        }
    else field_count = shape.count;
    bool recursive_array = shape.kind == XR_LIR_TYPE_SUM && record && record->flags == LIR_SUM_RECURSIVE_ARRAY;
    uint32_t layout_ordinal = m->type_count;
    if (recursive_array && m->type_index_capacity) {
        uint32_t existing = m->type_index[lir_type_slot(m, shape, NULL, 0, fields, record, variants)];
        if (existing) layout_ordinal = existing - 1;
    }
    bool callback_arm;
    const XrLirTypeData candidate = {.shape = shape, .callable = callable ? *callable : (XrLirCallableType){0},
        .cell_element = cell_element, .class_parent = class_parent, .fields = fields,
        .record = record ? *record : (XrLirRecordIdentity){0}};
    if (!output || lir_names_open_class(m, &candidate, fields ? field_count : 0, m->type_count) ||
        !lir_shape_layout(m, shape, fields, variants, layout_ordinal, recursive_array, &layout, &callback_arm) ||
        !lir_class_parent_valid(m, shape, class_parent, m->type_count) ||
        (shape.kind == XR_LIR_TYPE_CALLABLE && !lir_callable_signature_valid(m, callable, m->type_count)) ||
        !lir_type_element_valid(m, shape, cell_element, m->type_count))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    bool class_payload_only = false;
    uint32_t declaration = 0;
    if (shape.kind == XR_LIR_TYPE_RECORD) {
        if (!lir_record_fields_valid(m, fields, shape.count, m->type_count, nominal.allow_class_fields,
                &class_payload_only) ||
            !lir_record_identity_valid(m,record,m->type_count) ||
            !lir_record_payload_identity_valid(record, shape.count, class_payload_only))
            return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        LirDeclarationKey key = {.record = record};
        XrLirDeclarationIndex names = m->record_declarations;
        if (!lir_declaration_prepare(m, &names, key, &declaration)) return m->failure;
        lir_declaration_install(&m->record_declarations, names);
        uint32_t first = m->record_declarations.slots[declaration];
        if (first && !lir_record_declaration_consistent(&m->types[first - 1], record, fields, shape.count))
            return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    } else if (nominal.allow_class_fields) {
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    } else if (shape.kind == XR_LIR_TYPE_SUM) {
        if (!lir_sum_names_valid(m,shape,record,fields,variants,m->type_count))
            return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    } else if (record || variants || (fields && shape.kind != XR_LIR_TYPE_TUPLE))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    if (!m->type_index_capacity || m->type_count >= m->type_index_capacity / 2)
        if (!lir_type_index_grow(m)) return m->failure;
    uint32_t slot = lir_type_slot(m, shape, callable, cell_element, fields, record, variants);
    if (m->type_index[slot]) {
        const XrLirTypeData *found = &m->types[m->type_index[slot] - 1];
        if (found->class_parent != class_parent || found->class_payload_only != class_payload_only)
            return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    }
    if(m->type_index[slot] && shape.kind==XR_LIR_TYPE_RECORD &&
        !lir_record_schema_equal(m->types[m->type_index[slot]-1].fields,fields,shape.count,true))
        return lir_fail(m,XR_LIR_INVALID_ARGUMENT);
    if (m->type_index[slot] && shape.kind == XR_LIR_TYPE_SUM && record &&
        !lir_named_sum_equal(&m->types[m->type_index[slot]-1],shape,record,fields,variants,field_count))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    if (!m->type_index[slot]) {
        if (m->type_count >= UINT32_MAX - XR_LIR_TYPE_COUNT)
            return lir_fail(m, XR_LIR_OUT_OF_MEMORY);
        XrLirTypeData *grown = lir_reserve(m, m->types, m->type_count, &m->type_capacity, sizeof(*grown));
        if (!grown) return m->failure;
        m->types = grown;
        XrLirCallableType received = {0};
        if (callable) {
            received = *callable;
            received.parameters = callable->parameter_count ? lir_copy(m, callable->parameters,
                callable->parameter_count, sizeof(*callable->parameters)) : NULL;
            if (callable->parameter_count && !received.parameters) return m->failure;
        }
        XrLirRecordField *owned_fields = NULL;
        if (fields && field_count) {
            owned_fields = lir_copy(m, fields, field_count, sizeof(*fields));
            if (!owned_fields) return m->failure;
            if (record) {
                /* An error union's fields and variants are unnamed. */
                for (uint32_t f = 0; f < field_count; ++f) owned_fields[f].name = NULL;
                for (uint32_t f = 0; f < field_count; ++f) {
                    if (!fields[f].name_length) continue;
                    owned_fields[f].name = lir_copy(m, fields[f].name, fields[f].name_length, 1);
                    if (!owned_fields[f].name) {
                        for (uint32_t k = 0; k < f; ++k) xr_free((void *)owned_fields[k].name);
                        xr_free(owned_fields);
                        return m->failure;
                    }
                }
            }
        }
        XrLirSumVariant *owned_variants = NULL;
        if (variants) {
            owned_variants = lir_copy(m, variants, shape.count, sizeof(*variants));
            if (!owned_variants) {
                goto nominal_copy_failed;
            }
            if (record)
                for (uint32_t v = 0; v < shape.count; ++v) {
                    if (!variants[v].name_length) { owned_variants[v].name = NULL; continue; }
                    owned_variants[v].name = lir_record_text_copy(m, variants[v].name, variants[v].name_length);
                    if (!owned_variants[v].name) {
                        for (uint32_t k = 0; k < v; ++k) xr_free((void *)owned_variants[k].name);
                        xr_free(owned_variants);
                        goto nominal_copy_failed;
                    }
                }
        }
        XrLirRecordIdentity owned_record={0};uint32_t *names=NULL,name_capacity=0;
        if(record &&
            (!lir_record_identity_copy(m,record,&owned_record) ||
             (shape.kind == XR_LIR_TYPE_RECORD && !lir_record_name_index(m,owned_fields,shape.count,&names,&name_capacity)))) {
            lir_record_identity_free(&owned_record);
            if (owned_variants)
                for (uint32_t v = 0; v < shape.count; ++v) xr_free((void *)owned_variants[v].name);
            xr_free(owned_variants);
            goto nominal_copy_failed;
        }
        bool plain = lir_plain_shape(m, shape, owned_fields, field_count);
        m->types[m->type_count] = (XrLirTypeData){.shape=shape, .layout=layout, .callable=received, .plain=plain,
            .cell_element=cell_element, .class_parent=class_parent, .fields=owned_fields,
            .variants=owned_variants, .variant_count=shape.kind==XR_LIR_TYPE_SUM ? shape.count : 0,
            .record=owned_record,.callback_arm=callback_arm,
            .record_names=names,.record_name_capacity=name_capacity,
            .inline_display=lir_inline_display_shape(m,shape,owned_fields),
            .class_payload_only=class_payload_only};
        m->type_index[slot] = ++m->type_count;
        if (shape.kind == XR_LIR_TYPE_CLASS)
            m->types[shape.element - XR_LIR_TYPE_COUNT].class_type = XR_LIR_TYPE_COUNT + m->type_count - 1;
        if (shape.kind == XR_LIR_TYPE_RECORD && !m->record_declarations.slots[declaration])
            lir_declaration_publish(&m->record_declarations, declaration, m->type_count);
        *output = XR_LIR_TYPE_COUNT + m->type_index[slot] - 1;
        return XR_LIR_OK;
nominal_copy_failed:
        if (record && owned_fields)
            for (uint32_t f = 0; f < field_count; ++f) xr_free((void *)owned_fields[f].name);
        xr_free(owned_fields);
        xr_free((void *)received.parameters);
        return m->failure;
    }
    *output = XR_LIR_TYPE_COUNT + m->type_index[slot] - 1;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_fixed_array_type(XrLirModule *m, XrLirType element,
    uint32_t count, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_FIXED_ARRAY, element, count}, NULL, 0, 0, NULL, (LirNominalType){0}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_nullable_type(XrLirModule *m, XrLirType element, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_NULLABLE, element, 0}, NULL, 0, 0, NULL, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirStatus xr_lir_nullable_array_type(XrLirModule *m, XrLirType element, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_NULLABLE, XR_LIR_ARRAY, 0}, NULL, element, 0, NULL, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirType xr_lir_nullable_array_element(const XrLirModule *m, XrLirType type) {
    XrLirTypeView shape;
    if (xr_lir_type_view(m, type, &shape) != XR_LIR_OK || !lir_nullable_array_shape(shape)) return XR_LIR_TYPE_INVALID;
    return m->types[type - XR_LIR_TYPE_COUNT].cell_element;
}
XR_FUNC XrLirStatus xr_lir_channel_type(XrLirModule *m, bool sending, XrLirType message, XrLirType array_element,
    XrLirType *output) {
    if (output && !array_element && (message == XR_LIR_I64 || message == XR_LIR_STRING)) {
        XrLirStatus status = lir_writable(m);
        if (status != XR_LIR_OK) return status;
        if (message == XR_LIR_I64) *output = sending ? XR_LIR_SENDER_I64 : XR_LIR_RECEIVER_I64;
        else *output = sending ? XR_LIR_SENDER_STRING : XR_LIR_RECEIVER_STRING;
        return XR_LIR_OK;
    }
    XrLirTypeView shape = {sending ? XR_LIR_TYPE_SENDER : XR_LIR_TYPE_RECEIVER, message, 0};
    return lir_intern_type(m, shape, NULL, array_element, 0, NULL, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirType xr_lir_channel_array_element(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && lir_channel_kind(row->shape.kind) ? row->cell_element : XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirStatus xr_lir_tuple_type(XrLirModule *m, const XrLirRecordField *fields,
    uint32_t count, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_TUPLE, 0, count}, NULL, 0, 0, fields, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirStatus xr_lir_tuple_i64_type(XrLirModule *m, uint32_t count, XrLirType *output) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (!count || count > 65535 || !output) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirRecordField *fields = lir_allocate(m, count, sizeof(*fields));
    if (!fields) return m->failure;
    for (uint32_t f = 0; f < count; ++f) fields[f] = (XrLirRecordField){.type=XR_LIR_I64};
    status = xr_lir_tuple_type(m, fields, count, output);
    xr_free(fields);
    return status;
}

static XrLirStatus lir_sum_type(XrLirModule *m, const XrLirRecordIdentity *identity, const XrLirRecordField *fields,
    uint32_t field_count, const XrLirSumVariant *variants, uint32_t variant_count, XrLirType *output) {
    if (!variant_count || !variants || (field_count && !fields)) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    uint32_t total = 0;
    for (uint32_t v = 0; v < variant_count; ++v) {
        if (variants[v].field_count > UINT32_MAX - total) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        total += variants[v].field_count;
    }
    if (total != field_count) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_SUM, 0, variant_count}, NULL, 0, 0,
        fields, (LirNominalType){.identity=identity}, variants, output);
}
XR_FUNC XrLirStatus xr_lir_sum_type(XrLirModule *m, const XrLirRecordField *fields, uint32_t field_count,
    const XrLirSumVariant *variants, uint32_t variant_count, XrLirType *output) {
    return lir_sum_type(m,NULL,fields,field_count,variants,variant_count,output);
}
XR_FUNC XrLirStatus xr_lir_internal_task_result_type(XrLirModule *m, XrLirType error,
    const XrLirRecordField *fields, uint32_t field_count, const XrLirSumVariant *variants, XrLirType *output) {
    if (!fields || !variants || field_count != 1u + !!variants[XR_XIR_TASK_RESULT_SUCCESS].field_count) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirRecordArgument arguments[2] = {{XR_LIR_UNIT, 0}, {error, 0}};
    if (variants[XR_XIR_TASK_RESULT_SUCCESS].field_count)
        arguments[0] = (XrLirRecordArgument){fields[0].type, fields[0].array_element};
    XrLirRecordIdentity identity = lir_task_result_identity;
    identity.arguments = arguments;
    identity.argument_count = 2;
    return lir_sum_type(m, &identity, fields, field_count, variants, XR_XIR_TASK_RESULT_COUNT, output);
}

XR_FUNC bool xr_lir_internal_task_result(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && row->shape.kind == XR_LIR_TYPE_SUM && row->record.flags == LIR_SUM_TASK_RESULT &&
        row->record.argument_count == 2 && row->record.arguments;
}
XR_FUNC XrLirType xr_lir_internal_task_result_error(const XrLirModule *m, XrLirType type) {
    if (!xr_lir_internal_task_result(m, type)) return XR_LIR_TYPE_INVALID;
    XrLirType error = xr_lir_internal_constructed_data(m, type)->record.arguments[1].type;
    return error == XR_LIR_UNIT ? XR_LIR_TYPE_INVALID : error;
}
XR_FUNC XrLirStatus xr_lir_error_sum_type(XrLirModule *m, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, uint32_t field_count, const XrLirSumVariant *variants,
    uint32_t variant_count, XrLirType *output) {
    if (!identity || !identity->name || identity->argument_count || identity->flags)
        return lir_fail(m,XR_LIR_INVALID_ARGUMENT);
    return lir_sum_type(m,identity,fields,field_count,variants,variant_count,output);
}
/* Materialize the one legal backedge while publishing the complete nominal
 * row. Array fields with an empty element key name this constructor's self. */
XR_FUNC XrLirStatus xr_lir_internal_recursive_array_sum(XrLirModule *m, const XrLirRecordIdentity *identity,
    XrLirRecordField *fields, uint32_t field_count, const XrLirSumVariant *variants, uint32_t variant_count,
    XrLirType *output) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (!identity || !identity->name || identity->flags || identity->argument_count || !fields || !field_count ||
        !lir_record_identity_valid(m, identity, m->type_count) || m->type_count >= UINT32_MAX - XR_LIR_TYPE_COUNT)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirRecordIdentity key = *identity;
    key.flags = LIR_SUM_RECURSIVE_ARRAY;
    XrLirType self = XR_LIR_TYPE_COUNT + m->type_count;
    if (m->type_index_capacity) {
        XrLirTypeView shape = {XR_LIR_TYPE_SUM, 0, variant_count};
        uint32_t existing = m->type_index[lir_type_slot(m, shape, NULL, 0, fields, &key, variants)];
        if (existing) self = XR_LIR_TYPE_COUNT + existing - 1;
    }
    for (uint32_t f = 0; f < field_count; ++f)
        if (fields[f].type == XR_LIR_ARRAY && !fields[f].array_element) fields[f].array_element = self;
    XrLirType type = XR_LIR_TYPE_INVALID;
    if (!output) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    status = lir_sum_type(m, &key, fields, field_count, variants, variant_count, &type);
    if (status == XR_LIR_OK) status = xr_lir_require_inline_array_element(m, type);
    if (status == XR_LIR_OK) *output = type;
    return status;
}
XR_FUNC bool xr_lir_recursive_array_sum_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && data->shape.kind == XR_LIR_TYPE_SUM && data->record.flags == LIR_SUM_RECURSIVE_ARRAY;
}
XR_FUNC XrLirStatus xr_lir_internal_payloadless_enum_type(XrLirModule *m, const XrLirRecordIdentity *identity,
    const XrLirSumVariant *variants, uint32_t variant_count, XrLirType *output) {
    if (!identity || !identity->name || identity->argument_count || identity->flags)
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirRecordIdentity key = *identity;
    key.flags = LIR_SUM_PAYLOADLESS_ENUM;
    return lir_sum_type(m, &key, NULL, 0, variants, variant_count, output);
}
XR_FUNC XrLirStatus xr_lir_internal_json_scalar_type(XrLirModule *m, XrLirType *output) {
    return lir_sum_type(m, &lir_json_scalar_identity, lir_json_scalar_fields,
        sizeof(lir_json_scalar_fields) / sizeof(*lir_json_scalar_fields), lir_json_scalar_variants,
        sizeof(lir_json_scalar_variants) / sizeof(*lir_json_scalar_variants), output);
}
XR_FUNC bool xr_lir_json_scalar_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && data->shape.kind == XR_LIR_TYPE_SUM && data->record.flags == LIR_SUM_JSON_SCALAR;
}
XR_FUNC bool xr_lir_error_sum_identity(const XrLirModule *m, XrLirType type, XrLirRecordIdentity *output) {
    if (!output || type < XR_LIR_TYPE_COUNT || !xr_lir_internal_type_valid(m,type,true)) return false;
    const XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
    if (data->shape.kind != XR_LIR_TYPE_SUM || !data->record.name ||
        (data->record.flags && data->record.flags != LIR_SUM_ERROR_UNION)) return false;
    *output = data->record;
    return true;
}
XR_FUNC bool xr_lir_error_union(const XrLirModule *m, XrLirType type) {
    if (type < XR_LIR_TYPE_COUNT || !xr_lir_internal_type_valid(m,type,true)) return false;
    const XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
    return data->shape.kind == XR_LIR_TYPE_SUM && data->record.name && data->record.flags == LIR_SUM_ERROR_UNION;
}
XR_FUNC XrLirStatus xr_lir_error_union_type(XrLirModule *m, const XrLirType *members, uint32_t count,
    XrLirType *output) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (!members || count < 2 || count > 65535 || !output) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    static const char separator[] = " | ", module[] = "error-union";
    size_t length = 0;
    for (uint32_t n = 0; n < count; ++n) {
        XrLirRecordIdentity member = {0};
        if (!xr_lir_error_sum_identity(m, members[n], &member) || member.flags) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
        length += member.name_length + (n ? sizeof(separator) - 1 : 0);
    }
    if (length > UINT32_MAX) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    char *name = lir_allocate(m, length, 1);
    XrLirRecordField *fields = lir_allocate(m, count, sizeof(*fields));
    XrLirSumVariant *variants = lir_allocate(m, count, sizeof(*variants));
    XrLirRecordArgument *arguments = lir_allocate(m, count, sizeof(*arguments));
    if (!name || !fields || !variants || !arguments) {
        xr_free(name); xr_free(fields); xr_free(variants); xr_free(arguments);
        return m->failure;
    }
    size_t at = 0;
    for (uint32_t n = 0; n < count; ++n) {
        const XrLirRecordIdentity *member = &m->types[members[n] - XR_LIR_TYPE_COUNT].record;
        if (n) { memcpy(name + at, separator, sizeof(separator) - 1); at += sizeof(separator) - 1; }
        memcpy(name + at, member->name, member->name_length);
        at += member->name_length;
        fields[n] = (XrLirRecordField){.type = members[n]};
        variants[n] = (XrLirSumVariant){.field_begin = n, .field_count = 1};
        arguments[n] = (XrLirRecordArgument){.type = members[n]};
    }
    XrLirRecordIdentity identity = {.module = module, .module_length = sizeof(module) - 1, .name = name,
        .name_length = (uint32_t)length, .arguments = arguments, .argument_count = count, .flags = LIR_SUM_ERROR_UNION};
    status = lir_sum_type(m, &identity, fields, count, variants, count, output);
    xr_free(name); xr_free(fields); xr_free(variants); xr_free(arguments);
    return status;
}
XR_FUNC bool xr_lir_sum_widen_variant(const XrLirModule *m, XrLirType from, XrLirType to,
    uint32_t from_variant, uint32_t *to_variant) {
    if (!to_variant || !xr_lir_error_union(m, to)) return false;
    const XrLirTypeData *target = &m->types[to - XR_LIR_TYPE_COUNT];
    XrLirType member = from;
    if (xr_lir_error_union(m, from)) {
        const XrLirTypeData *source = &m->types[from - XR_LIR_TYPE_COUNT];
        if (from == to || from_variant >= source->variant_count) return false;
        member = source->fields[source->variants[from_variant].field_begin].type;
    }
    for (uint32_t v = 0; v < target->variant_count; ++v)
        if (target->fields[target->variants[v].field_begin].type == member) { *to_variant = v; return true; }
    return false;
}
XR_FUNC bool xr_lir_sum_variants(const XrLirModule *m, XrLirType type,
    const XrLirRecordField **fields, uint32_t *field_count,
    const XrLirSumVariant **variants, uint32_t *variant_count) {
    XrLirTypeView shape;
    if (!fields || !field_count || !variants || !variant_count ||
        xr_lir_type_view(m, type, &shape) != XR_LIR_OK || shape.kind != XR_LIR_TYPE_SUM)
        return false;
    const XrLirTypeData *data = &m->types[type - XR_LIR_TYPE_COUNT];
    *fields = data->fields; *variants = data->variants;
    *variant_count = data->variant_count;
    uint32_t total = 0;
    for (uint32_t v = 0; v < data->variant_count; ++v) total += data->variants[v].field_count;
    *field_count = total;
    return true;
}

XR_FUNC XrLirStatus xr_lir_record_type(XrLirModule *m, const XrLirRecordIdentity *identity, const XrLirRecordField *fields,
    uint32_t count, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_RECORD, 0, count}, NULL, 0, 0, fields,
        (LirNominalType){.identity=identity}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_internal_class_type(XrLirModule *m, XrLirType payload, XrLirType parent, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_CLASS, payload, 0}, NULL, 0, parent, NULL, (LirNominalType){0}, NULL, output);
}

/* An open row has no fields to tell it from another one. Until it gets them,
 * its own ordinal in the count keeps the two apart. */
XR_FUNC XrLirStatus xr_lir_internal_class_declare(XrLirModule *m, XrLirType *output) {
    XrLirStatus status = lir_writable(m);
    if (status != XR_LIR_OK) return status;
    if (!output) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    if (m->type_count >= UINT32_MAX - XR_LIR_TYPE_COUNT) return lir_fail(m, XR_LIR_OUT_OF_MEMORY);
    if ((!m->type_index_capacity || m->type_count >= m->type_index_capacity / 2) && !lir_type_index_grow(m))
        return m->failure;
    XrLirTypeData *grown = lir_reserve(m, m->types, m->type_count, &m->type_capacity, sizeof(*grown));
    if (!grown) return m->failure;
    m->types = grown;
    XrLirTypeView shape = {XR_LIR_TYPE_CLASS, XR_LIR_TYPE_INVALID, m->type_count + 1};
    uint32_t slot = lir_type_slot(m, shape, NULL, 0, NULL, NULL, NULL);
    m->types[m->type_count] = (XrLirTypeData){.shape = shape, .layout = {sizeof(void *), _Alignof(void *), 0, true}};
    m->type_index[slot] = ++m->type_count;
    *output = XR_LIR_TYPE_COUNT + m->type_count - 1;
    return XR_LIR_OK;
}
XR_FUNC XrLirType xr_lir_internal_signature_object(const XrLirModule *m, XrLirType callable, XrLirType type) {
    XrLirType payload = xr_lir_class_ref_payload(m, type);
    if (payload) type = payload;
    return lir_class_open(m, type, callable - XR_LIR_TYPE_COUNT) ? type : XR_LIR_TYPE_INVALID;
}
XR_FUNC bool xr_lir_internal_class_is_open(const XrLirModule *m, XrLirType type) {
    return lir_class_open(m, type, m->type_count);
}
static XrLirStatus lir_class_define(XrLirModule *m, XrLirType type, XrLirType payload, XrLirType parent) {
    XrLirTypeView shape = {XR_LIR_TYPE_CLASS, payload, 0};
    XrLirTypeLayout layout;
    bool callback_arm;
    if (!lir_class_open(m, type, m->type_count) || lir_class_open(m, parent, m->type_count) ||
        !lir_shape_layout(m, shape, NULL, NULL, m->type_count, false, &layout, &callback_arm) ||
        m->types[payload - XR_LIR_TYPE_COUNT].class_type ||
        !lir_class_parent_valid(m, shape, parent, m->type_count)) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirTypeData *row = &m->types[type - XR_LIR_TYPE_COUNT];
    row->shape = shape;
    row->class_parent = parent;
    m->types[payload - XR_LIR_TYPE_COUNT].class_type = type;
    return lir_type_index_rebuild(m, m->type_index_capacity) ? XR_LIR_OK : m->failure;
}

static XrLirStatus lir_class_fields(XrLirModule *m, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, uint32_t count, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_RECORD, 0, count}, NULL, 0, 0, fields,
        (LirNominalType){.identity=identity, .allow_class_fields=true}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_internal_class_define(XrLirModule *m, XrLirType type, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, uint32_t count, XrLirType parent) {
    XrLirType payload = XR_LIR_TYPE_INVALID;
    XrLirStatus status = lir_class_fields(m, identity, fields, count, &payload);
    return status == XR_LIR_OK ? lir_class_define(m, type, payload, parent) : status;
}

XR_FUNC XrLirStatus xr_lir_internal_named_class_type(XrLirModule *m, const XrLirRecordIdentity *identity,
    const XrLirRecordField *fields, uint32_t count, XrLirType parent, XrLirType *output) {
    if (!output) return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    XrLirType payload = XR_LIR_TYPE_INVALID;
    XrLirStatus status = lir_class_fields(m, identity, fields, count, &payload);
    return status == XR_LIR_OK ? xr_lir_internal_class_type(m, payload, parent, output) : status;
}

XR_FUNC bool xr_lir_class_payload(const XrLirModule *m, XrLirType type, XrLirType *output) {
    XrLirTypeView shape;
    if (xr_lir_type_view(m, type, &shape) != XR_LIR_OK || shape.kind != XR_LIR_TYPE_CLASS) return false;
    if (output) *output = shape.element;
    return true;
}

/* The only field of a class with ROLE. Such a class has no base class and no
 * native storage; the role fixes the field, so anything else has no carrier. */
static const XrLirRecordField *lir_role_field(const XrLirModule *m, XrLirType type, XrLirTypeRole role,
    XrLirRecordIdentity *identity) {
    XrLirType payload;
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    return type >= XR_LIR_TYPE_COUNT && xr_lir_class_payload(m, type, &payload) && !xr_lir_class_parent(m, type) &&
        !xr_lir_class_storage(m, type) && xr_lir_record_identity(m, payload, identity) == XR_LIR_OK &&
        identity->role == role && xr_lir_aggregate_fields(m, payload, &fields, &count) == XR_LIR_OK && count == 1 ?
        fields : NULL;
}

/* The socket a class wraps in its single private field, or 0. Only the module
 * that declares a native storage can name it, so the field alone identifies
 * the wrapper. */
XR_FUNC uint32_t xr_lir_net_argument_storage(const XrLirModule *m, XrLirType type) {
    XrLirRecordIdentity identity;
    const XrLirRecordField *handle = lir_role_field(m, type, XR_LIR_TYPE_ROLE_NONE, &identity);
    if (!handle || !identity.exported || identity.argument_count || handle->flags != XR_LIR_RECORD_PRIVATE) return 0;
    uint32_t storage = xr_lir_class_storage(m, handle->type);
    return storage == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
        storage == XR_NATIVE_DECLARATION_NET_CONN_STORAGE ? storage : 0;
}

/* A key task arguments may share: its private leaf is the default value. */
XR_FUNC bool xr_lir_task_key_argument(const XrLirModule *m,XrLirType type) {
    XrLirRecordIdentity identity;
    const XrLirRecordField *leaf = lir_role_field(m, type, XR_LIR_TYPE_ROLE_TASK_LOCAL_KEY, &identity);
    return leaf && identity.argument_count == 1 && leaf->flags == XR_LIR_RECORD_PRIVATE &&
        leaf->type == identity.arguments[0].type &&
        ((leaf->type >= XR_LIR_I1 && leaf->type <= XR_LIR_F64) || leaf->type == XR_LIR_STRING);
}
/* A Context keeps the head of its binding chain in one private i64. */
XR_FUNC bool xr_lir_context_class(const XrLirModule *m,XrLirType type) {
    XrLirRecordIdentity identity;
    const XrLirRecordField *chain = lir_role_field(m, type, XR_LIR_TYPE_ROLE_CONTEXT, &identity);
    return chain && chain->type == XR_LIR_I64 && chain->flags == XR_LIR_RECORD_PRIVATE;
}
/* An Atomic or a channel endpoint in a field is a handle that tasks may share;
 * the field itself is as fixed as the others. */
static bool lir_shared_class(const XrLirModule *m, XrLirType type, uint32_t depth) {
    enum { SHARED_CLASS_DEPTH = 8 };
    XrLirType payload;
    const XrLirRecordField *fields = NULL;
    uint32_t count = 0;
    if (depth == SHARED_CLASS_DEPTH || type < XR_LIR_TYPE_COUNT || !xr_lir_class_payload(m, type, &payload) ||
        xr_lir_class_parent(m, type) || xr_lir_class_storage(m, type) ||
        xr_lir_aggregate_fields(m, payload, &fields, &count) != XR_LIR_OK) return false;
    for (uint32_t i = 0; i < count; ++i) {
        XrLirType field = fields[i].type;
        if ((fields[i].flags & XR_LIR_RECORD_MUTABLE) ||
            ((field < XR_LIR_I1 || field > XR_LIR_F64) && field != XR_LIR_RUNE && field != XR_LIR_STRING &&
                !xr_lir_task_atomic_argument(field) && !xr_lir_channel_endpoint(m, field) &&
                !lir_shared_class(m, field, depth + 1))) return false;
    }
    return true;
}
XR_FUNC bool xr_lir_shared_class(const XrLirModule *m, XrLirType type) {
    return lir_shared_class(m, type, 0);
}
XR_FUNC XrLirType xr_lir_class_parent(const XrLirModule *m, XrLirType type) {
    return xr_lir_class_payload(m, type, NULL) ? m->types[type - XR_LIR_TYPE_COUNT].class_parent : XR_LIR_TYPE_INVALID;
}
XR_FUNC uint32_t xr_lir_class_storage(const XrLirModule *m, XrLirType type) {
    XrLirType payload;
    /* A native handle has no fields, so a class without them yet is not one. */
    return xr_lir_class_payload(m, type, &payload) && payload ? m->types[payload - XR_LIR_TYPE_COUNT].record.native_id : 0;
}
XR_FUNC XrLirStatus xr_lir_slice_type(XrLirModule *m, XrLirType element, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_SLICE, element, 0}, NULL, 0, 0, NULL, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirStatus xr_lir_mutable_window_type(XrLirModule *m, XrLirType element, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_SLICE, element, 1}, NULL, 0, 0, NULL,
        (LirNominalType){0}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_intern_array_element(XrLirModule *m, XrLirType inner, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_ARRAY_ELEMENT, inner, 0},
        NULL, 0, 0, NULL, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirStatus xr_lir_aggregate_fields(const XrLirModule *m, XrLirType type,
    const XrLirRecordField **fields, uint32_t *count) {
    XrLirTypeView shape;
    if (!fields || !count || xr_lir_type_view(m, type, &shape) != XR_LIR_OK ||
        (shape.kind != XR_LIR_TYPE_RECORD && shape.kind != XR_LIR_TYPE_TUPLE))
        return XR_LIR_INVALID_ARGUMENT;
    *fields = m->types[type - XR_LIR_TYPE_COUNT].fields;
    *count = shape.count;
    return XR_LIR_OK;
}
XR_FUNC XrLirStatus xr_lir_record_identity(const XrLirModule *m,XrLirType type,XrLirRecordIdentity *output) {
    XrLirTypeView shape;
    if(!output || xr_lir_type_view(m,type,&shape)!=XR_LIR_OK || shape.kind!=XR_LIR_TYPE_RECORD)
        return XR_LIR_INVALID_ARGUMENT;
    *output=m->types[type-XR_LIR_TYPE_COUNT].record;return XR_LIR_OK;
}

XR_FUNC bool xr_lir_boxed_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    if (!data || data->class_payload_only) return false;
    return data->shape.kind == XR_LIR_TYPE_RECORD || data->shape.kind == XR_LIR_TYPE_CLASS ||
        data->shape.kind == XR_LIR_TYPE_JSON_SCALAR_MAP || data->shape.kind == XR_LIR_TYPE_RECORD_MAP ||
        ((data->shape.kind == XR_LIR_TYPE_NULLABLE || data->shape.kind == XR_LIR_TYPE_TUPLE ||
            data->shape.kind == XR_LIR_TYPE_SUM) && data->layout.managed);
}

XR_FUNC XrLirStatus xr_lir_json_map_type(XrLirModule *m, XrLirType element, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_JSON_SCALAR_MAP, element, 0}, NULL, 0, 0,
        NULL, (LirNominalType){0}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_record_map_type(XrLirModule *m, XrLirType element, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_RECORD_MAP, element, 0}, NULL, 0, 0,
        NULL, (LirNominalType){0}, NULL, output);
}
XR_FUNC XrLirStatus xr_lir_local_map_binding_type(XrLirModule *m, XrLirType map, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_LOCAL_MAP_BINDING, map, 0}, NULL, 0, 0,
        NULL, (LirNominalType){0}, NULL, output);
}

static XrLirType lir_class_fixed_field(const XrLirModule *m, XrLirType type, uint32_t index) {
    XrLirType payload;
    const XrLirRecordField *fields;
    uint32_t count;
    return xr_lir_class_payload(m, type, &payload) && !xr_lir_class_storage(m, type) &&
        xr_lir_aggregate_fields(m, payload, &fields, &count) == XR_LIR_OK &&
        index < count && (fields[index].flags & XR_LIR_RECORD_PRIVATE) &&
        !(fields[index].flags & XR_LIR_RECORD_MUTABLE) ? fields[index].type : XR_LIR_TYPE_INVALID;
}

XR_FUNC bool xr_lir_class_protected_slot_field(const XrLirModule *m, XrLirType receiver, uint64_t field) {
    return field <= UINT32_MAX && xr_lir_class_storage(m, lir_class_fixed_field(m, receiver, (uint32_t)field)) ==
        XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE;
}

XR_FUNC bool xr_lir_task_owner_argument(const XrLirModule *m, XrLirType type) {
    return xr_lir_channel_endpoint(m, type) || type == XR_LIR_STRING || type == XR_LIR_ARRAY || type == XR_LIR_SET_I64 ||
        xr_lir_map_value_type(m, type) || xr_lir_task_atomic_argument(type) || xr_lir_task_class_argument(m, type);
}

/* A function value owns its environment and a Cell value owns its payload. A C
 * function pointer owns nothing. */
XR_FUNC bool xr_lir_function_owner_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return data && data->shape.kind == XR_LIR_TYPE_CALLABLE && !(data->callable.flags & XR_LIR_CALLABLE_C_ABI);
}

XR_FUNC bool xr_lir_block_owner_type(const XrLirModule *m, XrLirType type) {
    return xr_lir_function_owner_type(m, type) || xr_lir_cell_value_type(m, type, NULL) || xr_lir_channel_endpoint(m, type) || xr_lir_failure_snapshot(type) || xr_lir_atomic_handle(type) ||
        xr_lir_iterator_handle(type) || type == XR_LIR_STRING || type == XR_LIR_ARRAY || xr_lir_map_value_type(m, type) ||
        type == XR_LIR_SET_I64 || (xr_lir_boxed_type(m, type) && !xr_lir_internal_constructed_data(m, type)->plain);
}

/* What an environment can keep: a scalar word, one counted reference, a
 * function value, a struct, a JSON value or an inline nullable value. The
 * bytecode keeps a nullable scalar in storage that no environment has. */
XR_FUNC bool xr_lir_environment_type(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
    return type == XR_LIR_I1 || type == XR_LIR_I64 || type == XR_LIR_U8 || type == XR_LIR_U64 || type == XR_LIR_F64 ||
        type == XR_LIR_STRING || type == XR_LIR_ARRAY || type == XR_LIR_SET_I64 || xr_lir_map_value_type(m, type) ||
        xr_lir_channel_endpoint(m, type) || xr_lir_atomic_handle(type) || xr_lir_function_owner_type(m, type) ||
        xr_lir_cell_value_type(m, type, NULL) || xr_lir_json_scalar_type(m, type) ||
        (data && (data->shape.kind == XR_LIR_TYPE_CLASS || data->shape.kind == XR_LIR_TYPE_RECORD ||
                (data->shape.kind == XR_LIR_TYPE_NULLABLE && xr_lir_inline_aggregate_type(m, type))) &&
            !data->class_payload_only);
}

XR_FUNC bool xr_lir_internal_throwing_callable_abi(const XrLirModule *m,
    const XrLirCallableType *signature) {
    if (!signature->throws || (signature->flags & XR_LIR_CALLABLE_C_ABI)) return false;
    if (signature->result == XR_LIR_UNIT) {
        XrLirRecordIdentity identity;
        const XrLirCallableParameter *parameter = signature->parameters;
        const XrLirTypeData *window = signature->parameter_count == 1 && parameter ?
            xr_lir_internal_constructed_data(m, parameter->type) : NULL;
        bool scoped_bytes = window && window->shape.kind == XR_LIR_TYPE_SLICE && window->shape.count == 1 &&
            window->shape.element == XR_LIR_U8 && parameter->mode == XR_PARAM_READ &&
            !parameter->escaping && !parameter->array_element;
        if ((signature->parameter_count && !scoped_bytes) ||
            !xr_lir_error_sum_identity(m, signature->error_type, &identity) ||
            identity.flags || identity.argument_count) return false;
        const XrLirRecordField *fields;
        const XrLirSumVariant *variants;
        uint32_t field_count, variant_count;
        if (!xr_lir_sum_variants(m, signature->error_type, &fields, &field_count, &variants, &variant_count) ||
            !variant_count) return false;
        for (uint32_t field = 0; field < field_count; ++field) {
            XrLirType type = fields[field].type;
            if (type != XR_LIR_STRING && (type == XR_LIR_UNIT || lir_pod_scalar(type) >= XR_POD_SCALAR_COUNT))
                return false;
        }
        return true;
    }
    const XrLirTypeData *result = xr_lir_internal_constructed_data(m, signature->result);
    if (!result || result->shape.kind != XR_LIR_TYPE_RECORD || !result->record.name || result->class_payload_only ||
        !xr_lir_fieldless_error(m, signature->error_type, NULL)) return false;
    for (uint32_t p = 0; p < signature->parameter_count; ++p) {
        XrLirCallableParameter parameter = signature->parameters[p];
        if (parameter.mode == XR_PARAM_REF || parameter.escaping || parameter.array_element) return false;
        if (parameter.type == XR_LIR_STRING || parameter.type == XR_LIR_I1 || parameter.type == XR_LIR_I64)
            continue;
        const XrLirTypeData *row = xr_lir_internal_constructed_data(m, parameter.type);
        if (!row || row->shape.kind != XR_LIR_TYPE_SUM || row->record.flags != LIR_SUM_PAYLOADLESS_ENUM)
            return false;
    }
    return true;
}

XR_FUNC XrLirStatus xr_lir_callable_type(XrLirModule *m, const XrLirCallableType *signature,
    XrLirType *output) {
    if (!signature || signature->parameter_count > 65536 || (signature->parameter_count && !signature->parameters))
        return lir_fail(m, XR_LIR_INVALID_ARGUMENT);
    if ((signature->throws && !signature->error_type) || signature->result == XR_LIR_MAP_STRING_STRING)
        return lir_fail(m, XR_LIR_UNSUPPORTED);
    for (uint32_t p = 0; p < signature->parameter_count; ++p)
        if (signature->parameters[p].type == XR_LIR_MAP_STRING_STRING) return lir_fail(m, XR_LIR_UNSUPPORTED);
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_CALLABLE,
        signature->result, signature->parameter_count}, signature, 0, 0, NULL, (LirNominalType){0}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_cell_type(XrLirModule *m, XrLirCellType cell, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_CELL, cell.payload, 0}, NULL, cell.array_element, 0, NULL, (LirNominalType){0}, NULL, output);
}

XR_FUNC XrLirStatus xr_lir_value_ref_type(XrLirModule *m, XrLirType payload, XrLirType *output) {
    return lir_intern_type(m, (XrLirTypeView){XR_LIR_TYPE_VALUE_REF, payload, 0}, NULL,
        0, 0, NULL, (LirNominalType){0}, NULL, output);
}

XR_FUNC XrLirType xr_lir_value_ref_payload(const XrLirModule *m, XrLirType type) {
    const XrLirTypeData *row = xr_lir_internal_constructed_data(m, type);
    return row && row->shape.kind == XR_LIR_TYPE_VALUE_REF ? row->shape.element : XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirType xr_lir_class_ref_payload(const XrLirModule *m, XrLirType type) {
    XrLirType payload = xr_lir_value_ref_payload(m, type);
    return payload && xr_lir_class_payload(m, payload, NULL) ? payload : XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirType xr_lir_inline_ref_payload(const XrLirModule *m, XrLirType type) {
    XrLirType payload = xr_lir_value_ref_payload(m, type);
    return payload && !xr_lir_class_payload(m, payload, NULL) ? payload : XR_LIR_TYPE_INVALID;
}
XR_FUNC XrLirType xr_lir_field_host(const XrLirModule *m, XrLirType type) {
    XrLirType row;
    if (xr_lir_class_payload(m, type, &row)) return row;
    const XrLirTypeData *lent = xr_lir_internal_constructed_data(m, xr_lir_inline_ref_payload(m, type));
    return lent && lent->shape.kind == XR_LIR_TYPE_RECORD ? xr_lir_inline_ref_payload(m, type) : XR_LIR_TYPE_INVALID;
}

XR_FUNC XrLirStatus xr_lir_cell_type_view(const XrLirModule *m, XrLirType type, XrLirCellType *output) {
    XrLirTypeView shape;
    if (!output || xr_lir_type_view(m, type, &shape) != XR_LIR_OK || shape.kind != XR_LIR_TYPE_CELL)
        return XR_LIR_INVALID_ARGUMENT;
    *output = (XrLirCellType){shape.element, m->types[type - XR_LIR_TYPE_COUNT].cell_element};
    return XR_LIR_OK;
}
XR_FUNC bool xr_lir_cell_value_type(const XrLirModule *m, XrLirType type, XrLirCellType *output) {
    XrLirCellType cell;
    if (xr_lir_cell_type_view(m, type, &cell) != XR_LIR_OK || cell.array_element ||
        (cell.payload != XR_LIR_I64 && cell.payload != XR_LIR_MAP_STRING_I64)) return false;
    if (output) *output = cell;
    return true;
}

XR_FUNC bool xr_lir_inline_aggregate_type(const XrLirModule *m, XrLirType type) {
    while (m && type >= XR_LIR_TYPE_COUNT && type - XR_LIR_TYPE_COUNT < m->type_count) {
        XrLirTypeData data = m->types[type - XR_LIR_TYPE_COUNT];
        if (data.shape.kind == XR_LIR_TYPE_RECORD) return !data.class_payload_only;
        if (data.shape.kind == XR_LIR_TYPE_TUPLE) return true;
        if (data.shape.kind != XR_LIR_TYPE_NULLABLE || data.shape.element >= type) return false;
        if (data.layout.managed) return true;
        /* Named error sums and stored enum payloads retain their inline layouts when optional. */
        if (lir_payloadless_nominal_enum(m, data.shape.element) || xr_lir_class_enum_payload(m, data.shape.element)) return true;
        type = data.shape.element;
    }
    return false;
}

XR_FUNC XrLirStatus xr_lir_type_view(const XrLirModule *m, XrLirType type,
    XrLirTypeView *output) {
    if (!m || m->failure != XR_LIR_OK || !output) return XR_LIR_INVALID_ARGUMENT;
    if (type >= XR_LIR_TYPE_COUNT) {
        const XrLirTypeData *data = xr_lir_internal_constructed_data(m, type);
        if (!data) return XR_LIR_INVALID_ARGUMENT;
        *output = data->shape;
    } else {
        if (!xr_lir_internal_type_valid(m, type, true)) return XR_LIR_INVALID_ARGUMENT;
        *output = (XrLirTypeView){XR_LIR_TYPE_BUILTIN, XR_LIR_TYPE_INVALID, 0};
    }
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_type_layout(const XrLirModule *m, XrLirType type,
    XrLirTypeLayout *output) {
    if (m && output && m->failure == XR_LIR_OK && type == XR_LIR_JSON_CONTAINER) {
        *output = (XrLirTypeLayout){sizeof(void *), _Alignof(void *), 1, true};
        return XR_LIR_OK;
    }
    XrLirTypeView view;
    XrLirStatus status = xr_lir_type_view(m, type, &view);
    if (!output || status != XR_LIR_OK) return XR_LIR_INVALID_ARGUMENT;
    if (view.kind == XR_LIR_TYPE_CALLABLE || view.kind == XR_LIR_TYPE_TUPLE ||
        (view.kind == XR_LIR_TYPE_NULLABLE && !m->types[type - XR_LIR_TYPE_COUNT].layout.size) ||
        (view.kind == XR_LIR_TYPE_CELL && !xr_lir_cell_value_type(m,type,NULL))) return XR_LIR_UNSUPPORTED;
    XrLirTypeLayout layout = {0, 1, 1, false};
    if (view.kind != XR_LIR_TYPE_BUILTIN) {
        layout = m->types[type - XR_LIR_TYPE_COUNT].layout;
    } else {
        switch (type) {
        case XR_LIR_UNIT: layout.scalar_count = 0; break;
        case XR_LIR_I1: case XR_LIR_I8: case XR_LIR_U8: layout.size = 1; break;
        case XR_LIR_I16: case XR_LIR_U16: layout.size = 2; layout.alignment = 2; break;
        case XR_LIR_I32: case XR_LIR_U32: case XR_LIR_F32:
            layout.size = 4; layout.alignment = 4; break;
        case XR_LIR_I64: case XR_LIR_U64: case XR_LIR_F64: case XR_LIR_RUNE: case XR_LIR_PTR:
            layout.size = 8; layout.alignment = 8; break;
        case XR_LIR_ERASED_ERROR:
        case XR_LIR_SENDER_STRING: case XR_LIR_RECEIVER_STRING:
        case XR_LIR_ATOMIC_F64: case XR_LIR_ATOMIC_BOOL: case XR_LIR_ATOMIC_I64:
        case XR_LIR_SENDER_I64: case XR_LIR_RECEIVER_I64: case XR_LIR_ITERATOR_I64: case XR_LIR_ITERATOR_RUNE:
        case XR_LIR_STRING: case XR_LIR_ARRAY: case XR_LIR_MAP_STRING_I64: case XR_LIR_MAP_STRING_STRING: case XR_LIR_MAP_STRING_BOOL:
        case XR_LIR_MAP_STRING_F64: case XR_LIR_SET_I64:
            layout.size = 8; layout.alignment = 8; layout.managed = true; break;
        default: return XR_LIR_UNSUPPORTED;
        }
    }
    *output = layout;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_type_scalar(const XrLirModule *m, XrLirType type,
    uint32_t ordinal, XrLirScalarPart *output) {
    XrLirTypeLayout layout;
    XrLirStatus status = xr_lir_type_layout(m, type, &layout);
    if (status != XR_LIR_OK) return status;
    if (!output || ordinal >= layout.scalar_count) return XR_LIR_INVALID_ARGUMENT;
    uint64_t offset = 0;
    while (type >= XR_LIR_TYPE_COUNT) {
        XrLirTypeView shape = m->types[type - XR_LIR_TYPE_COUNT].shape;
        if (shape.kind == XR_LIR_TYPE_FIXED_ARRAY) {
            *output = (XrLirScalarPart){shape.element,
                offset + (uint64_t)ordinal * xr_lir_fixed_element_size(shape.element)};
            return XR_LIR_OK;
        }
        if (!ordinal) { *output = (XrLirScalarPart){XR_LIR_U8, offset}; return XR_LIR_OK; }
        --ordinal;
        XrLirTypeLayout payload;
        status = xr_lir_type_layout(m, shape.element, &payload);
        if (status != XR_LIR_OK) return status;
        offset += payload.alignment;
        type = shape.element;
    }
    *output = (XrLirScalarPart){type, offset};
    return XR_LIR_OK;
}

#include "xlir_callable_import.inc.c"

XR_FUNC XrLirStatus xr_lir_import_type(XrLirModule *target, const XrLirModule *source,
    XrLirType type, XrLirType *output) {
    XrLirStatus status = lir_writable(target);
    if (status != XR_LIR_OK) return status;
    XrLirTypeView view;
    if (!output || xr_lir_type_view(source, type, &view) != XR_LIR_OK)
        return lir_fail(target, XR_LIR_INVALID_ARGUMENT);
    if (type >= XR_LIR_TYPE_COUNT) return lir_import_dependencies(target, source, type, output);
    *output = type;
    return XR_LIR_OK;
}

XR_FUNC XrLirStatus xr_lir_copy_types(XrLirModule *target, const XrLirModule *source) {
    XrLirStatus status = lir_writable(target);
    if (status != XR_LIR_OK) return status;
    if (!xr_lir_module_is_readable(source) || target->type_count)
        return lir_fail(target, XR_LIR_INVALID_ARGUMENT);
    for (uint32_t n = 0; n < source->type_count; ++n) {
        XrLirType imported = XR_LIR_TYPE_INVALID, named = source->types[n].class_type;
        status = lir_class_ready(&source->types[n], n) != n ? xr_lir_internal_class_declare(target, &imported) :
            lir_intern_type(target, source->types[n].shape,
            source->types[n].shape.kind == XR_LIR_TYPE_CALLABLE ? &source->types[n].callable : NULL,
            source->types[n].cell_element, source->types[n].class_parent, source->types[n].fields,
            (LirNominalType){.identity=source->types[n].record.name ? &source->types[n].record : NULL,
                .allow_class_fields=source->types[n].class_payload_only},
            source->types[n].shape.kind==XR_LIR_TYPE_SUM ? source->types[n].variants : NULL, &imported);
        if (status != XR_LIR_OK) return status;
        XR_DCHECK(imported == XR_LIR_TYPE_COUNT + n, "a fresh receiving pool preserves canonical order");
        target->types[n].error_sendable = source->types[n].error_sendable;
        target->types[n].inline_array_ordinal = source->types[n].inline_array_ordinal;
        if (named && named < imported) status = lir_class_define(target, named, imported,
            source->types[named - XR_LIR_TYPE_COUNT].class_parent);
        if (status != XR_LIR_OK) return status;
    }
    target->inline_array_count = source->inline_array_count;
    return XR_LIR_OK;
}
