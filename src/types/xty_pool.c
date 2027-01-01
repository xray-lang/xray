/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xty_pool.c - Bounded structural type admission and owned snapshots
 *
 * KEY CONCEPT:
 *   Earlier node edges form a finite graph whose exact contracts have one identity.
 */
#include "xty_pool.h"
#include "xty_task_result.h"
#include "xty_task_shapes.h"
#include "xty_match_internal.h"
#include "xty_view_internal.h"
#include "xcompile_memory.h"
#include "xty_copy_control.h"
#include "xty_class_hierarchy_internal.h"
#include "xty_receive_control.h"
#include "xty_json_domain.h"

#include "xty_interface.h"
#include "xty_constraints.h"
#include "../base/xhash.h"
#include "../base/xmalloc.h"
#include "../shared/xnative_declaration.h"

#include "xty_union.inc.c"
#include "xty_data_union.inc.c"

static XrXirStatus callable_weakening_head(const XrXirTypes *types,
    XrXirType source, XrXirType target, const XrXirTypeNode **from, const XrXirTypeNode **to) {
    *from = xr_xir_held_signature(types, source);
    *to = xr_xir_held_signature(types, target);
    if (xr_xir_type_is_nullable(types, source) || xr_xir_type_is_nullable(types, target)) {
        /* Nothing looks into a nullable function to make another entry for it,
         * so only what the two types promise about a call may differ. */
        if (!*from || !*to || xr_xir_type_is_nullable(types, source) != xr_xir_type_is_nullable(types, target) ||
            !xr_xir_callable_flags_compatible((*from)->flags, (*to)->flags)) return XR_XIR_BAD_TYPE;
        XrXirTypeNode promised = **from;
        promised.flags = (*to)->flags;
        return xr_xir_type_node_same(&promised, *to) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
    }
    if (!*from || !*to || !xr_xir_callable_flags_compatible((*from)->flags, (*to)->flags) ||
        !!(*from)->parameter_count != !!(*from)->parameters ||
        !!(*to)->parameter_count != !!(*to)->parameters ||
        (*from)->parameter_count != (*to)->parameter_count || (*from)->result != (*to)->result ||
        !xr_xir_error_bound_accepts(types, (*from)->element, (*to)->element)) return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}
XR_FUNC bool xr_xir_callable_parameter_takes(const XrXirTypes *types, XrXirType has, XrXirType given) {
    if (has == given) return true;
    const XrXirTypeNode *own = xr_xir_held_signature(types, has), *other = xr_xir_held_signature(types, given);
    if (!own || !other || (own->flags & XR_XIR_CALLABLE_WAIT) ||
        xr_xir_type_is_nullable(types, has) != xr_xir_type_is_nullable(types, given)) return false;
    XrXirTypeNode settled = *own;
    settled.flags |= other->flags & XR_XIR_CALLABLE_WAIT;
    return xr_xir_type_node_same(&settled, other);
}
static bool callable_parameter_fits(const XrXirTypes *types, const XrXirCallableParameter *has,
    const XrXirCallableParameter *given) {
    return has->mode == given->mode && has->escaping == given->escaping &&
        xr_xir_callable_parameter_takes(types, has->type, given->type);
}
XrXirStatus xr_xir_callable_weakening_admit(const XrXirTypes *types,
    XrXirType source, XrXirType target, void *work_owner, bool (*charge)(void *, uint64_t)) {
    if (!work_owner || !charge) return XR_XIR_BAD_STRUCTURE;
    if (!charge(work_owner, 1)) return XR_XIR_BUDGET;
    const XrXirTypeNode *from = NULL, *to = NULL;
    XrXirStatus status = callable_weakening_head(types, source, target, &from, &to);
    if (status != XR_XIR_OK) return status;
    for (uint32_t p = 0; p < from->parameter_count; ++p) {
        if (!charge(work_owner, 1)) return XR_XIR_BUDGET;
        if (!callable_parameter_fits(types, &from->parameters[p], &to->parameters[p])) return XR_XIR_BAD_TYPE;
    }
    return XR_XIR_OK;
}
XrXirStatus xr_xir_compile_callable_weakening(const XrXirCompileContext *context,
    const XrXirTypes *types, XrXirType source, XrXirType target) {
    if (!xir_compile_context_valid(context)) return XR_XIR_BAD_STRUCTURE;
    const XrXirTypeNode *from = NULL, *to = NULL;
    XrXirStatus status = callable_weakening_head(types, source, target, &from, &to);
    if (status != XR_XIR_OK) return status;
    for (uint32_t p = 0; p < from->parameter_count; ++p)
        if (!callable_parameter_fits(types, &from->parameters[p], &to->parameters[p])) return XR_XIR_BAD_TYPE;
    return XR_XIR_OK;
}
static XrXirStatus nominal_identities_verify(const XrXirNominalTable *table, XrXirCompileContext *budget);
static XrXirStatus nominal_copy_identities(const XrXirCompileContext *compile_context, const XrXirNominalTable *table, XrCompileRequestControl *control, XrXirNominalTable **output);
static void nominal_free_identities(XrXirNominalTable *table);
static XrXirStatus nominal_table_verify(const XrXirNominalTable *table,
    const XrXirTypes *types, XrXirCompileContext *budget);
static XrXirStatus nominal_nodes_verify(const XrXirTypes *types, XrXirCompileContext *budget);
static XrXirStatus nominal_copy_table(const XrXirCompileContext *compile_context, const XrXirNominalTable *table, XrCompileRequestControl *control,
    XrXirNominalTable **output);

const XrXirTypeNode *xr_xir_type_node(const XrXirTypes *types, XrXirType type) {
    uint32_t id = (uint32_t) type;
    return types && types->nodes && id >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
        id < XR_XIR_CONSTRUCTED_TYPE_LIMIT && id - XR_XIR_CONSTRUCTED_TYPE_BASE < types->count ?
        &types->nodes[id - XR_XIR_CONSTRUCTED_TYPE_BASE] : NULL;
}
XrXirType xr_xir_callable_error(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_callable_signature(types, type);
    return node ? node->element : XR_XIR_UNIT;
}
XR_FUNC bool xr_xir_type_is_sender(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_SENDER;
}
XR_FUNC bool xr_xir_type_is_receiver(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_RECEIVER;
}
XR_FUNC bool xr_xir_type_is_channel(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && xr_xir_type_kind_is_channel_endpoint(node->kind);
}
XR_FUNC XrXirType xr_xir_channel_element(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && xr_xir_type_kind_is_channel_endpoint(node->kind) ? node->element : XR_XIR_UNIT;
}
XR_FUNC bool xr_xir_type_is_atomic(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_ATOMIC;
}
XR_FUNC XrXirType xr_xir_atomic_element(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_ATOMIC ? node->element : XR_XIR_UNIT;
}
XR_FUNC XrXirType xr_xir_task_element(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_TASK ? node->element : XR_XIR_UNIT;
}
XR_FUNC bool xr_xir_type_is_thread(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_TASK && (node->flags & XR_XIR_TASK_THREAD);
}
XR_FUNC bool xr_xir_task_parameter_supported(const XrXirTypes *types, XrXirType type) {
    /* Copyable arguments use the same closed executable carriers as results.
     * The actual worker certificate still proves the complete Sendable graph,
     * and Call admission prepares owned arguments before Task publication. */
    return type != XR_XIR_UNIT && xr_xir_task_result_shape(types,type);
}
XR_FUNC const XrXirNominalNativeRecord *xr_xir_nominal_native_record(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !types->nominals ||
        node->nominal.declaration >= types->nominals->count) return NULL;
    const XrXirNominalTable *table = types->nominals;
    if (table->declarations && !table->identities) return &table->declarations[node->nominal.declaration].native;
    return table->identities && !table->declarations ? &table->identities[node->nominal.declaration].native : NULL;
}
XR_FUNC bool xr_xir_nominal_native_ordering(const XrXirTypes *types, XrXirType type) {
    if (!xr_xir_type_is_enum(types, type)) return false;
    const XrXirNominalNativeRecord *record = xr_xir_nominal_native_record(types, type);
    const XrNativeTypeDeclaration *native = xr_native_declaration_by_id(XR_NATIVE_DECLARATION_ORDERING);
    return record && record->native_id == XR_NATIVE_DECLARATION_ORDERING && native &&
        native->kind == XR_NATIVE_DECLARATION_VALUE &&
        !memcmp(record->source_fingerprint, native->source_fingerprint.bytes, sizeof(record->source_fingerprint));
}
static bool nominal_native_result(const XrXirTypes *types, XrXirType type, uint32_t id) {
    if (!xr_xir_type_is_enum(types,type)) return false;
    const XrXirNominalNativeRecord *record=xr_xir_nominal_native_record(types,type);
    const XrNativeTypeDeclaration *native=xr_native_declaration_by_id(id);
    return record && record->native_id==id && native && native->kind==XR_NATIVE_DECLARATION_VALUE &&
        !memcmp(record->source_fingerprint,native->source_fingerprint.bytes,sizeof(record->source_fingerprint));
}
XR_FUNC bool xr_xir_nominal_channel_result(const XrXirTypes *types, XrXirType type, uint32_t declaration,
    XrXirType element) {
    const uint32_t fields=xr_native_channel_result(declaration).fields;
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if (!fields || !nominal_native_result(types,type,declaration) || !node ||
        node->nominal.argument_count!=1 || !node->nominal.arguments || node->nominal.arguments[0]!=element) return false;
    if (node->nominal.field_count) {
        if (node->nominal.field_count!=fields || !node->nominal.fields) return false;
        for (uint32_t f=0;f<fields;++f) if (node->nominal.fields[f]!=element) return false;
        return true;
    }
    if (!types->nominals->declarations || types->nominals->identities || node->nominal.fields) return false;
    const XrXirNominalDeclaration *record=&types->nominals->declarations[node->nominal.declaration];
    if (record->field_count!=fields || !record->fields) return false;
    for (uint32_t f=0;f<fields;++f)
        if (record->fields[f].type!=(XrXirType)XR_XIR_TYPE_PARAMETER_BASE) return false;
    return true;
}
XR_FUNC bool xr_xir_nominal_channel_unit(const XrXirTypes *types, XrXirType type) {
    const XrXirNominalNativeRecord *record=xr_xir_nominal_native_record(types,type);
    return record && xr_xir_nominal_channel_result(types,type,record->native_id,XR_XIR_UNIT);
}
static bool type_has_kind(const XrXirTypes *types, XrXirType type, uint32_t kind) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == kind;
}
bool xr_xir_type_is_callable(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_CALLABLE);
}
XR_FUNC bool xr_xir_type_is_c_callable(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_callable_signature(types, type);
    return node && (node->flags & XR_XIR_CALLABLE_C_ABI);
}
#include "xty_class_field_cap.inc.c"
bool xr_xir_type_is_array(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_ARRAY);
}
XR_FUNC bool xr_xir_type_is_map(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_MAP);
}
XR_FUNC bool xr_xir_type_is_set(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_SET);
}
XR_FUNC XrXirType xr_xir_map_key(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_MAP ? node->element : XR_XIR_UNIT;
}
XR_FUNC XrXirType xr_xir_map_element(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_MAP ? node->result : XR_XIR_UNIT;
}
XR_FUNC XrXirType xr_xir_set_element(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_SET ? node->element : XR_XIR_UNIT;
}
XR_FUNC bool xr_xir_type_is_nullable(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_NULLABLE);
}
bool xr_xir_type_is_cell(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_CELL);
}
bool xr_xir_type_is_nominal(const XrXirTypes *types, XrXirType type) {
    return type_has_kind(types, type, XR_XIR_TYPE_NOMINAL);
}
static bool nominal_has_kind(const XrXirTypes *types, XrXirType type, uint32_t kind) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    const XrXirNominalTable *table = types ? types->nominals : NULL;
    if (!node || node->kind != XR_XIR_TYPE_NOMINAL || !table ||
        node->nominal.declaration >= table->count ||
        (table->declarations != NULL) == (table->identities != NULL)) return false;
    uint32_t declaration = node->nominal.declaration;
    return (table->declarations ? table->declarations[declaration].kind :
        table->identities[declaration].kind) == kind;
}
XR_FUNC bool xr_xir_type_is_struct(const XrXirTypes *types, XrXirType type) {
    return nominal_has_kind(types, type, XR_XIR_NOMINAL_STRUCT);
}
XR_FUNC bool xr_xir_type_is_enum(const XrXirTypes *types, XrXirType type) {
    return nominal_has_kind(types, type, XR_XIR_NOMINAL_ENUM);
}
XR_FUNC bool xr_xir_type_is_class(const XrXirTypes *types, XrXirType type) {
    return nominal_has_kind(types, type, XR_XIR_NOMINAL_CLASS);
}
bool xr_xir_type_is_owned(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return type == XR_XIR_JSON_VALUE || type == XR_XIR_STRING || type == XR_XIR_BUFFER_STORAGE || type == XR_XIR_ERROR ||
        (node && (node->kind == XR_XIR_TYPE_CALLABLE || node->kind == XR_XIR_TYPE_ARRAY ||
                  node->kind == XR_XIR_TYPE_CELL || node->kind == XR_XIR_TYPE_NOMINAL || node->kind==XR_XIR_TYPE_FIXED_ARRAY ||
                  node->kind == XR_XIR_TYPE_DATA_UNION || node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_ATOMIC ||
                  node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET ||
                  node->kind == XR_XIR_TYPE_SLICE || (node->kind == XR_XIR_TYPE_MUT_SLICE || node->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(node->kind) || node->kind == XR_XIR_TYPE_PTR || node->kind == XR_XIR_TYPE_MUT_PTR)));
}
XR_FUNC const XrXirTypeNode *xr_xir_tuple_signature(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_TUPLE ? node : NULL;
}
XR_FUNC bool xr_xir_type_is_fixed_array(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_FIXED_ARRAY;
}
XR_FUNC uint32_t xr_xir_fixed_array_length(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_FIXED_ARRAY ? node->parameter_count : 0;
}
XR_FUNC XrXirType xr_xir_fixed_array_element(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    return node && node->kind==XR_XIR_TYPE_FIXED_ARRAY ? node->element : XR_XIR_UNIT;
}
XR_FUNC bool xr_xir_fixed_array_value_element(const XrXirTypes *types, XrXirType element) {
    if (xr_xir_fixed_array_element_admitted(element)) return true;
    if (!xr_xir_type_is_struct(types, element)) return false;
    const XrXirTypeNode *node = xr_xir_type_node(types, element);
    const XrXirNominalTable *table = types->nominals;
    uint32_t index = node->nominal.declaration;
    uint32_t flags = table->declarations ? table->declarations[index].flags : table->identities[index].flags;
    const XrXirNominalNativeRecord *native = xr_xir_nominal_native_record(types, element);
    return native && !native->native_id && !node->parameter_span && !node->nominal.argument_count && !(flags & XR_XIR_NOMINAL_MOVE_ONLY);
}
XR_FUNC uint64_t xr_xir_fixed_array_bytes(const XrXirTypes *types,XrXirType type) {
    const XrXirTypeNode *node=xr_xir_type_node(types,type);
    if (!node || node->kind != XR_XIR_TYPE_FIXED_ARRAY || !node->parameter_count) return 0;
    return (uint64_t)node->parameter_count * xr_xir_fixed_array_element_size(node->element);
}
const XrXirTypeNode *xr_xir_callable_signature(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == XR_XIR_TYPE_CALLABLE ? node : NULL;
}
XR_FUNC XrXirType xr_xir_held_callable(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    if (node && node->kind == XR_XIR_TYPE_NULLABLE) node = xr_xir_type_node(types, type = node->element);
    return node && node->kind == XR_XIR_TYPE_CALLABLE ? type : XR_XIR_NEVER;
}
XR_FUNC const XrXirTypeNode *xr_xir_held_signature(const XrXirTypes *types, XrXirType type) {
    return xr_xir_callable_signature(types, xr_xir_held_callable(types, type));
}
XR_FUNC bool xr_xir_type_holds_function(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_held_signature(types, type);
    return node && !(node->flags & XR_XIR_CALLABLE_C_ABI);
}
static XrXirType type_element(const XrXirTypes *types, XrXirType type, uint32_t kind) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && node->kind == kind ? node->element : XR_XIR_UNIT;
}
XR_FUNC XrXirType xr_xir_iterator_element(const XrXirTypes *types, XrXirType type) {
    return type_element(types, type, XR_XIR_TYPE_ITERATOR);
}
XrXirType xr_xir_cell_element(const XrXirTypes *types, XrXirType type) {
    return type_element(types, type, XR_XIR_TYPE_CELL);
}
XrXirType xr_xir_array_element(const XrXirTypes *types, XrXirType type) {
    return type_element(types, type, XR_XIR_TYPE_ARRAY);
}
XR_FUNC XrXirType xr_xir_nested_array_element_for_leaf(const XrXirTypes *types, XrXirType type, XrXirType leaf) {
    XrXirType element = xr_xir_array_element(types, type);
    if (!xr_xir_type_is_array(types, element)) return XR_XIR_UNIT;
    XrXirType inner = element;
    for (uint32_t depth = 0; depth < 128; ++depth) {
        inner = xr_xir_array_element(types, inner);
        if (inner == leaf) return element;
        if (!xr_xir_type_is_array(types, inner)) break;
    }
    return XR_XIR_UNIT;
}
XR_FUNC XrXirType xr_xir_nested_i64_array_element(const XrXirTypes *types, XrXirType type) {
    return xr_xir_nested_array_element_for_leaf(types, type, XR_XIR_I64);
}
XR_FUNC XrXirType xr_xir_nullable_element(const XrXirTypes *types, XrXirType type) {
    return type_element(types, type, XR_XIR_TYPE_NULLABLE);
}
uint32_t xr_xir_type_span(const XrXirTypes *types, XrXirType type) {
    uint32_t id = (uint32_t) type;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT)
        return id - XR_XIR_TYPE_PARAMETER_BASE + 1;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node ? node->parameter_span : 0;
}
static bool type_component(const XrXirTypes *types, XrXirType type, uint32_t earlier) {
    uint32_t id = (uint32_t) type;
    if (type == XR_XIR_BOOL || type == XR_XIR_RUNE || xr_xir_type_is_number(type) || type == XR_XIR_STRING ||
        type == XR_XIR_JSON_VALUE || type == XR_XIR_ERROR || type == XR_XIR_BUFFER_STORAGE) return true;
    if (id >= XR_XIR_TYPE_PARAMETER_BASE && id < XR_XIR_TYPE_PARAMETER_LIMIT) return true;
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return node && id - XR_XIR_CONSTRUCTED_TYPE_BASE < earlier &&
        (node->kind == XR_XIR_TYPE_CALLABLE || node->kind == XR_XIR_TYPE_ARRAY || node->kind==XR_XIR_TYPE_FIXED_ARRAY ||
         node->kind == XR_XIR_TYPE_DATA_UNION || node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_TUPLE || node->kind == XR_XIR_TYPE_ATOMIC ||
         node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET ||
         node->kind == XR_XIR_TYPE_SLICE || (node->kind == XR_XIR_TYPE_MUT_SLICE || node->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(node->kind) || node->kind == XR_XIR_TYPE_PTR || node->kind == XR_XIR_TYPE_MUT_PTR));
}
static bool callable_component(const XrXirTypes *types, XrXirType type, uint32_t earlier) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    return type_component(types, type, earlier) || (node && node->kind == XR_XIR_TYPE_NOMINAL &&
        (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE < earlier);
}
static bool type_error_component(const XrXirTypes *types, XrXirType type, uint32_t earlier) {
    uint32_t id=(uint32_t)type;
    return type==XR_XIR_NEVER || type==XR_XIR_ERROR ||
        (id>=XR_XIR_TYPE_PARAMETER_BASE && id<XR_XIR_TYPE_PARAMETER_LIMIT) ||
        ((xr_xir_type_is_enum(types,type) || error_union_node(types,type)) &&
            id-XR_XIR_CONSTRUCTED_TYPE_BASE<earlier);
}
/* A function type inside another type says whether a call of it waits. A nullable
 * one is a function type like any other. */
static bool type_parts_settled(const XrXirTypes *types, const XrXirTypeNode *node) {
    if ((node->kind != XR_XIR_TYPE_CELL && node->kind != XR_XIR_TYPE_NULLABLE && !xr_xir_callable_settled(types, node->element)) ||
        !xr_xir_callable_settled(types, node->result)) return false;
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p)
        if (node->kind == XR_XIR_TYPE_CALLABLE ? !xr_xir_callable_parameter_settled(types, &node->parameters[p]) :
            !xr_xir_callable_settled(types, node->parameters[p].type)) return false;
    for (uint32_t a = 0; a < node->nominal.argument_count; ++a)
        if (!xr_xir_callable_settled(types, node->nominal.arguments[a])) return false;
    for (uint32_t f = 0; f < node->nominal.field_count; ++f)
        if (!xr_xir_callable_settled(types, node->nominal.fields[f])) return false;
    return true;
}
static XrXirStatus type_payload(const XrXirTypes *types, uint32_t index, XrXirCompileContext *remaining) {
    const XrXirTypeNode *node = &types->nodes[index];
    uint32_t span = 0;
    if (node->kind != XR_XIR_TYPE_NOMINAL &&
        (node->nominal.declaration || node->nominal.arguments || node->nominal.argument_count ||
         node->nominal.fields || node->nominal.field_count)) return XR_XIR_BAD_STRUCTURE;
    if (node->kind == XR_XIR_TYPE_CALLABLE) {
        if ((node->flags & XR_XIR_CALLABLE_C_ABI) && node->element != XR_XIR_NEVER)
            return XR_XIR_BAD_TYPE;
        if (!type_error_component(types,node->element,index) ||
            !xr_xir_callable_flags_valid(node->flags) ||
            (node->result != XR_XIR_UNIT && !callable_component(types, node->result, index))) return XR_XIR_BAD_TYPE;
        if (node->parameter_count > 65536 || node->parameter_count > remaining->limits.parameters) return XR_XIR_BUDGET;
        uint64_t bytes = (uint64_t) node->parameter_count * sizeof(*node->parameters);
        if (bytes > SIZE_MAX)
            return XR_XIR_BUDGET;

        remaining->limits.parameters -= node->parameter_count;
        if ((node->parameter_count != 0) != (node->parameters != NULL)) return XR_XIR_BAD_STRUCTURE;
        if ((node->flags & XR_XIR_CALLABLE_REST) && (!node->parameter_count ||
            node->parameters[node->parameter_count-1].mode != XR_PARAM_READ ||
            !xr_xir_type_is_array(types,node->parameters[node->parameter_count-1].type))) return XR_XIR_BAD_TYPE;
        span = xr_xir_type_span(types, node->result);
        uint32_t error_span = xr_xir_type_span(types, node->element);
        if (error_span > span) span = error_span;
        for (uint32_t p = 0; p < node->parameter_count; ++p) {
            const XrXirCallableParameter *parameter = &node->parameters[p];
            if (!xr_xir_callable_parameter_storage_valid(types, parameter)) return XR_XIR_BAD_TYPE;
            if (parameter->mode == XR_PARAM_REF) {
                if ((uint32_t)parameter->type - XR_XIR_CONSTRUCTED_TYPE_BASE >= index)
                    return XR_XIR_BAD_TYPE;
            } else if (!callable_component(types, parameter->type, index)) return XR_XIR_BAD_TYPE;
            uint32_t component = xr_xir_type_span(types, node->parameters[p].type);
            if (component > span) span = component;
        }
    } else if (node->kind == XR_XIR_TYPE_MAP || node->kind == XR_XIR_TYPE_SET) {
        if (node->parameters || node->parameter_count || node->flags ||
            (node->kind == XR_XIR_TYPE_SET && node->result != XR_XIR_UNIT)) return XR_XIR_BAD_STRUCTURE;
        if (!callable_component(types, node->element, index) ||
            (node->kind == XR_XIR_TYPE_MAP && node->result != XR_XIR_UNIT &&
             !callable_component(types, node->result, index))) return XR_XIR_BAD_TYPE;
        span = xr_xir_type_span(types, node->element);
        uint32_t value_span = node->kind == XR_XIR_TYPE_MAP ? xr_xir_type_span(types, node->result) : 0;
        if (value_span > span) span = value_span;
    } else if (node->kind == XR_XIR_TYPE_DATA_UNION) {
        if (!xr_xir_data_union_shape(types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+index))) return XR_XIR_BAD_TYPE;
        if (node->parameter_count>remaining->limits.parameters) return XR_XIR_BUDGET;
        remaining->limits.parameters-=node->parameter_count;
    } else if (node->kind == XR_XIR_TYPE_UNION) {
        if (!error_union_shape(types, (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+index))) return XR_XIR_BAD_TYPE;
        if (node->parameter_count > remaining->limits.parameters) return XR_XIR_BUDGET;
        remaining->limits.parameters -= node->parameter_count;
        for (uint32_t p = 0; p < node->parameter_count; ++p) {
            XrXirType member = node->parameters[p].type;
            if (!type_error_component(types, member, index)) return XR_XIR_BAD_TYPE;
            uint32_t component = xr_xir_type_span(types, member);
            if (component > span) span = component;
        }
    } else if (node->kind == XR_XIR_TYPE_FIXED_ARRAY) {
        if(!callable_component(types,node->element,index) ||
            !xr_xir_fixed_array_value_element(types,node->element) || !node->parameter_count ||
            node->parameter_count>65535 || node->parameters || node->result!=XR_XIR_UNIT || node->flags)
            return XR_XIR_BAD_TYPE;
    } else if (node->kind == XR_XIR_TYPE_TUPLE) {
        if (node->element != XR_XIR_UNIT || node->result != XR_XIR_UNIT || node->flags)
            return XR_XIR_BAD_STRUCTURE;
        if (!node->parameter_count || !node->parameters) return XR_XIR_BAD_STRUCTURE;
        if ((node->parameter_count > 65536) || (node->parameter_count > remaining->limits.parameters)) return XR_XIR_BUDGET;
        remaining->limits.parameters -= node->parameter_count;
        for (uint32_t p = 0; p < node->parameter_count; ++p) {
            XrXirType field = node->parameters[p].type;
            if (node->parameters[p].mode || node->parameters[p].escaping ||
                (field != XR_XIR_UNIT && !callable_component(types, field, index))) return XR_XIR_BAD_TYPE;
            uint32_t component = xr_xir_type_span(types, field);
            if (component > span) span = component;
        }
    } else if (node->kind == XR_XIR_TYPE_ARRAY || node->kind == XR_XIR_TYPE_CELL ||
               node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_ATOMIC || node->kind == XR_XIR_TYPE_TASK ||
               node->kind == XR_XIR_TYPE_SLICE || (node->kind == XR_XIR_TYPE_MUT_SLICE || node->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(node->kind) || node->kind == XR_XIR_TYPE_PTR || node->kind == XR_XIR_TYPE_MUT_PTR)) {
        if ((node->kind==XR_XIR_TYPE_PTR || node->kind==XR_XIR_TYPE_MUT_PTR) &&
            node->element!=XR_XIR_U8) return XR_XIR_BAD_TYPE;
        bool latent=node->kind==XR_XIR_TYPE_TASK || node->kind==XR_XIR_TYPE_ITERATOR;
        bool thread=node->kind==XR_XIR_TYPE_TASK && node->flags==XR_XIR_TASK_THREAD;
        if (node->parameters || node->parameter_count || (!latent && node->result != XR_XIR_UNIT) ||
            (node->flags && !thread) || (thread && node->result != XR_XIR_NEVER))
            return XR_XIR_BAD_STRUCTURE;
        if (latent && !type_error_component(types,node->result,index)) return XR_XIR_BAD_TYPE;
        const XrXirTypeNode *element = xr_xir_type_node(types, node->element);
        bool nominal_element = element &&
            element->kind == XR_XIR_TYPE_NOMINAL &&
            (uint32_t) node->element - XR_XIR_CONSTRUCTED_TYPE_BASE < index;
        if (!((node->kind == XR_XIR_TYPE_TASK || node->kind == XR_XIR_TYPE_CELL || node->kind == XR_XIR_TYPE_NULLABLE ||
              (node->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(node->kind))) && node->element == XR_XIR_UNIT) &&
            !nominal_element && !type_component(types, node->element, index)) return XR_XIR_BAD_TYPE;
        if (node->kind == XR_XIR_TYPE_ATOMIC) {
            uint32_t element_id=(uint32_t)node->element;
            bool parameter=element_id>=XR_XIR_TYPE_PARAMETER_BASE && element_id<XR_XIR_TYPE_PARAMETER_LIMIT;
            if (!parameter && node->element!=XR_XIR_I64 && node->element!=XR_XIR_F64 && node->element!=XR_XIR_BOOL)
                return XR_XIR_BAD_TYPE;
        }
        span = xr_xir_type_span(types, node->element);
        uint32_t error_span=latent ? xr_xir_type_span(types,node->result) : 0;
        if (error_span>span) span=error_span;
    } else if (node->kind == XR_XIR_TYPE_NOMINAL) {
        if (!types->nominals || (!types->nominals->declarations && !types->nominals->identities) ||
            node->nominal.declaration >= types->nominals->count) return XR_XIR_BAD_TYPE;
        if (node->element != XR_XIR_UNIT || node->parameters || node->parameter_count ||
            node->result != XR_XIR_UNIT || node->flags ||
            (node->nominal.argument_count != 0) != (node->nominal.arguments != NULL) ||
            (node->nominal.field_count != 0) != (node->nominal.fields != NULL)) return XR_XIR_BAD_STRUCTURE;
        uint32_t count = node->nominal.argument_count;
        if (xr_xir_type_is_class(types,(XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+index))) {

            for (uint32_t f=0; f<node->nominal.field_count; ++f) {
                XrXirType field=node->nominal.fields[f];
                if (!types->nominals->declarations || !xr_xir_type_span(types,field)) {
                    XrXirStatus status=xr_xir_compile_class_field_verify(remaining, types, field);
                    if (status!=XR_XIR_OK) return status;
                }
            }
        }
        uint64_t total = (uint64_t) count + node->nominal.field_count;
        uint64_t bytes = total * sizeof(XrXirType);
        if ((count > 65536) || (total > remaining->limits.parameters) || (bytes > SIZE_MAX)) return XR_XIR_BUDGET;
        remaining->limits.parameters -= (uint32_t) total;
        for (uint32_t a = 0; a < count; ++a) {
            XrXirType argument = node->nominal.arguments[a];
            const XrXirTypeNode *nested = xr_xir_type_node(types, argument);
            bool nominal = nested && nested->kind == XR_XIR_TYPE_NOMINAL &&
                (uint32_t) argument - XR_XIR_CONSTRUCTED_TYPE_BASE < index;
            const XrXirNominalNativeRecord *native=xr_xir_nominal_native_record(types,
                (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE+index));
            bool unit_payload=argument==XR_XIR_UNIT && !a && native &&
                ((count==1 && xr_native_channel_result(native->native_id).variants) ||
                 (count==2 && native->native_id==XR_NATIVE_DECLARATION_TASK_RESULT));
            if (argument != XR_XIR_NEVER && !unit_payload && !nominal &&
                !(error_union_node(types,argument) && (uint32_t)argument-XR_XIR_CONSTRUCTED_TYPE_BASE<index) &&
                !type_component(types, argument, index)) return XR_XIR_BAD_TYPE;
            uint32_t component = xr_xir_type_span(types, argument);
            if (component > span) span = component;
        }
    } else return XR_XIR_BAD_TYPE;
    if (types->nominals && types->nominals->identities && span) return XR_XIR_BAD_TYPE;
    return node->parameter_span == span && type_parts_settled(types, node) ? XR_XIR_OK : XR_XIR_BAD_TYPE;
}
XR_FUNC uint32_t xr_xir_type_node_hash(const XrXirTypeNode *node) {
    uint32_t key[] = {node->kind, (uint32_t)node->element, (uint32_t)node->result, node->flags, node->parameter_count,
        node->nominal.declaration, node->nominal.argument_count};
    uint32_t hash = xr_hash_bytes(key, sizeof(key));
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(node); ++p)
        hash = xr_hash_bytes_update(hash, &node->parameters[p].type, sizeof(XrXirType));
    for (uint32_t a = 0; a < node->nominal.argument_count; ++a)
        hash = xr_hash_bytes_update(hash, &node->nominal.arguments[a], sizeof(XrXirType));
    return hash;
}
XR_FUNC bool xr_xir_type_node_same(const XrXirTypeNode *a, const XrXirTypeNode *b) {
    if (a->kind != b->kind || a->element != b->element || a->parameter_count != b->parameter_count ||
        a->result != b->result || a->flags != b->flags || a->nominal.declaration != b->nominal.declaration ||
        a->nominal.argument_count != b->nominal.argument_count) return false;
    for (uint32_t p = 0; p < xr_xir_type_parameter_slots(a); ++p)
        if (a->parameters[p].type != b->parameters[p].type || a->parameters[p].mode != b->parameters[p].mode ||
            a->parameters[p].escaping != b->parameters[p].escaping) return false;
    for (uint32_t i = 0; i < a->nominal.argument_count; ++i)
        if (a->nominal.arguments[i] != b->nominal.arguments[i]) return false;
    return true;
}
static XrXirStatus type_unique(const XrXirTypes *types, uint32_t index) {
    for (uint32_t j = 0; j < index; ++j)
        if (xr_xir_type_node_same(&types->nodes[j], &types->nodes[index])) return XR_XIR_BAD_STRUCTURE;
    return XR_XIR_OK;
}
XrXirStatus xr_xir_compile_type_descriptors_verify(const XrXirCompileContext *compile_context, const XrXirTypes *types) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    if (!types) return XR_XIR_OK;
    if (!remaining || (types->count != 0) != (types->nodes != NULL) ||
        (!types->count && !types->nominals && !types->interfaces)) return XR_XIR_BAD_STRUCTURE;
    if (types->count > XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE) return XR_XIR_BUDGET;
    uint64_t bytes = sizeof(*types) + (uint64_t) types->count * sizeof(*types->nodes);
    if (bytes > SIZE_MAX) return XR_XIR_BUDGET;

    for (uint32_t i = 0; i < types->count; ++i) {
        XrXirStatus status = type_payload(types, i, remaining);
        if (status == XR_XIR_OK) status = type_unique(types, i);
        if (status != XR_XIR_OK) return status;
    }
    XrXirStatus status = xir_view_types_verify(remaining, types);
    if (status == XR_XIR_OK) status = nominal_table_verify(types->nominals, types, remaining);
    if (status == XR_XIR_OK) status = nominal_nodes_verify(types, remaining);
    if (status == XR_XIR_OK) status = xr_xir_compile_nominal_field_graph_verify(remaining, types);
    return status;
}
static bool type_parameter_count_add(const XrXirCompileContext *context, uint32_t *total, uint64_t amount) {
    if (amount > context->limits.parameters - *total) return false;
    *total += (uint32_t)amount;
    return true;
}
XrXirStatus xr_xir_compile_types_parameter_count(const XrXirCompileContext *context,
    const XrXirTypes *types, uint32_t *output) {
    if (!xir_compile_context_valid(context) || !output) return XR_XIR_BAD_STRUCTURE;
    uint32_t total = 0;
    if (types) {
        for (uint32_t i = 0; i < types->count; ++i) {
            const XrXirTypeNode *node = &types->nodes[i];
            uint64_t slots = (uint64_t)xr_xir_type_parameter_slots(node) + node->nominal.argument_count + node->nominal.field_count;
            if (!type_parameter_count_add(context, &total, slots)) return XR_XIR_BUDGET;
        }
        if (types->nominals) {
            const XrXirNominalTable *table = types->nominals;
            for (uint32_t i = 0; i < table->count; ++i) {
                uint32_t slots = table->declarations ? table->declarations[i].parameter_count : table->identities[i].arity;
                if (!type_parameter_count_add(context, &total, slots)) return XR_XIR_BUDGET;
            }
        }
        if (types->interfaces) for (uint32_t i = 0; i < types->interfaces->count; ++i) {
            const XrXirInterfaceDeclaration *declaration = &types->interfaces->declarations[i];
            if (!type_parameter_count_add(context, &total, declaration->parameter_count)) return XR_XIR_BUDGET;
            for (uint32_t m = 0; m < declaration->method_count; ++m)
                if (!type_parameter_count_add(context, &total, declaration->methods[m].own_parameter_count)) return XR_XIR_BUDGET;
        }
    }
    *output = total;
    return XR_XIR_OK;
}
XrXirStatus xr_xir_compile_types_structure_verify(const XrXirCompileContext *compile_context, const XrXirTypes *types) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirCompileContext compile_state = *compile_context;
    XrXirCompileContext *remaining = &compile_state;
    XrXirStatus status = xr_xir_compile_type_descriptors_verify(remaining, types);
    if (status == XR_XIR_OK && types) status = xr_xir_compile_interfaces_verify_structure(remaining, types->interfaces, types);
    uint32_t parameters;
    if (status == XR_XIR_OK) status = xr_xir_compile_types_parameter_count(compile_context, types, &parameters);
    return status;
}
void xr_xir_compile_types_free(XrXirTypes *types) {
    if (!types) return;
    if (types->nodes)
        for (uint32_t i = 0; i < types->count; ++i) {
            xr_compile_resources_free((void *) types->nodes[i].parameters);
            xr_compile_resources_free((void *) types->nodes[i].nominal.arguments);
            xr_compile_resources_free((void *) types->nodes[i].nominal.fields);
        }
    xr_xir_compile_nominal_free((XrXirNominalTable *) types->nominals);
    xr_xir_compile_interfaces_free((XrXirInterfaceTable *) types->interfaces);
    xr_compile_resources_free((void *) types->nodes); xr_compile_resources_free(types);
}
XR_FUNC XrXirStatus xr_xir_compile_types_clone(const XrXirCompileContext *compile_context, const XrXirTypes *types, XrCompileRequestControl *control, XrXirTypes **output) {
    if (!xir_compile_context_valid(compile_context)) return XR_XIR_BAD_STRUCTURE;
    XrXirStatus allocation_status = XR_XIR_OK;
    if (!output) return XR_XIR_BAD_STRUCTURE;
    allocation_status=xir_type_copy_poll(control);if(allocation_status!=XR_XIR_OK)return allocation_status;
    if (!types) { *output = NULL; return XR_XIR_OK; }
    if ((types->count != 0) != (types->nodes != NULL) || (!types->count && !types->nominals && !types->interfaces) ||
        types->count > XR_XIR_CONSTRUCTED_TYPE_LIMIT - XR_XIR_CONSTRUCTED_TYPE_BASE) return XR_XIR_BAD_STRUCTURE;

    XrXirTypes *copy = xir_compile_calloc(compile_context, 1, sizeof(*copy), &allocation_status);
    if (!copy) return allocation_status;
    XrXirTypeNode *nodes = types->count ? xir_type_copy_zero(compile_context, types->count, sizeof(*nodes), &allocation_status,control) : NULL;
    if (types->count && !nodes) { xr_compile_resources_free(copy); return allocation_status; }
    copy->nodes = nodes; copy->count = types->count;
    for (uint32_t i = 0; i < types->count; ++i) {
        allocation_status=xir_type_copy_rows(control,i);
        if(allocation_status!=XR_XIR_OK) {xr_xir_compile_types_free(copy);return allocation_status;}
        nodes[i] = types->nodes[i];
        nodes[i].parameters = NULL; nodes[i].nominal.arguments = NULL; nodes[i].nominal.fields = NULL;
        uint32_t count = xr_xir_type_parameter_slots(&nodes[i]);
        XrXirCallableParameter *parameters = xir_type_copy_bytes(compile_context, types->nodes[i].parameters, count, sizeof(*parameters), &allocation_status,control);
        nodes[i].parameters = parameters;
        if (count && !parameters) { xr_xir_compile_types_free(copy); return allocation_status; }

        uint32_t arguments = nodes[i].nominal.argument_count;
        XrXirType *owned = xir_type_copy_bytes(compile_context, types->nodes[i].nominal.arguments, arguments, sizeof(*owned), &allocation_status,control);
        nodes[i].nominal.arguments = owned;
        if (arguments && !owned) { xr_xir_compile_types_free(copy); return allocation_status; }

        uint32_t fields = nodes[i].nominal.field_count;
        XrXirType *owned_fields = xir_type_copy_bytes(compile_context, types->nodes[i].nominal.fields, fields, sizeof(*owned_fields), &allocation_status,control);
        nodes[i].nominal.fields = owned_fields;
        if (fields && !owned_fields) { xr_xir_compile_types_free(copy); return allocation_status; }

    }
    XrXirNominalTable *nominals = NULL;
    XrXirStatus status = nominal_copy_table(compile_context, types->nominals, control, &nominals);
    if (status != XR_XIR_OK) { xr_xir_compile_types_free(copy); return status; }
    copy->nominals = nominals;
    XrXirInterfaceTable *interfaces = NULL;
    status = xr_xir_compile_interfaces_copy_verified(compile_context, types->interfaces, control, &interfaces);
    if (status != XR_XIR_OK) { xr_xir_compile_types_free(copy); return status; }
    copy->interfaces = interfaces;
    status=xir_type_copy_poll(control);
    if(status!=XR_XIR_OK) {xr_xir_compile_types_free(copy);return status;}
    *output = copy; return XR_XIR_OK;
}

#include "xty_match.inc.c"
#include "xty_context.inc.c"
#include "xty_nominal_native.inc.c"
#include "xty_nominal.inc.c"
#include "xty_description.inc.c"
#include "xty_nominal_identity.inc.c"
#include "xty_class_hierarchy.inc.c"
#include "xty_nominal_layout.inc.c"
