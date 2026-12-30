/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_types.inc.c - Checked types and their LIR storage
 *
 * KEY CONCEPT:
 *   The same type mapping selects storage, boxing and owner operations.
 */
static XrLirType lower_constructed_type(const Lower *c, XrXirType type) {
    uint32_t id = (uint32_t)type;
    return c->constructed_types && id >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
        id - XR_XIR_CONSTRUCTED_TYPE_BASE < c->source->types->count
        ? c->constructed_types[id - XR_XIR_CONSTRUCTED_TYPE_BASE] : XR_LIR_TYPE_INVALID;
}
static const XrXirInstruction *lower_place_definition(const XrXirFunction *f, uint32_t value) {
    if (value < f->parameter_count || value - f->parameter_count >= f->instruction_count) return NULL;
    return &f->instructions[value - f->parameter_count];
}
/* A field of an object under construction. It has states and no storage. */
static bool lower_unfinished_field(const XrXirFunction *f, uint32_t value) {
    const XrXirInstruction *made = lower_place_definition(f, value);
    return made && made->op == XR_XIR_LOCAL_UNINIT;
}
/* A reference that the object lends to the call that follows. */
static bool lower_borrows_contents(const XrXirFunction *f, uint32_t value) {
    const XrXirInstruction *borrow = lower_place_definition(f, value);
    return borrow && borrow->op == XR_XIR_PLACE_BORROW && xr_xir_place_is_contents(f, borrow->args[0]);
}
/* A class whose one content the runtime keeps under a lock. */
static bool lower_private_storage(const Lower *c, XrXirType type) {
    return xir_native_nominal_identity(c->source->types, type, XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE);
}
/* What the binding or the Cell VALUE holds, or NEVER for any other value. A
 * field of an unfinished record has states and no storage of its own. */
static XrXirType lower_binding_contents(const Lower *c, const XrXirFunction *f, uint32_t value) {
    const XrXirTypes *types = c->source->types;
    XrXirType type = xr_xir_operand_type(f, value);
    if (xr_xir_type_is_cell(types, type)) return xr_xir_cell_element(types, type);
    const XrXirInstruction *made = lower_place_definition(f, value);
    return made && (made->op == XR_XIR_LOCAL_NEW || made->op == XR_XIR_SLOT_PLACE) ? type : XR_XIR_NEVER;
}
/* Only the original loan addresses the array. A subrange names a window. */
static XrXirType lower_fixed_loan(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    if (op->op != XR_XIR_RANGE_BORROW || op->immediate || op->args[1] != 3) return XR_XIR_NEVER;
    XrXirType type = lower_binding_contents(c, f, f->operands[op->args[0]]);
    return xr_xir_type_is_fixed_array(c->source->types, type) ? type : XR_XIR_NEVER;
}
static bool lower_is_fieldless_nominal_enum(const Lower *, XrXirType);
static bool lower_receive_error_union(Lower *, XrXirType, const XrXirTypeNode *);
static bool lower_receive_array_row(Lower *, XrXirType);
static bool lower_is_reportable_error_enum(const Lower *, XrXirType);
static bool lower_is_reportable_error(const Lower *, XrXirType);
static bool lower_record_error_bound(Lower *, XrXirType);

/* Whether a task of TYPE delivers its result as the only row of an Array. A
 * number, a truth value, a String and an Array travel as they are. */
static bool lower_task_wraps(const Lower *c, XrXirType type) {
    const XrXirTypeNode *task = xr_xir_type_node(c->source->types, type);
    return task && task->kind == XR_XIR_TYPE_TASK && task->element != XR_XIR_UNIT && task->element != XR_XIR_BOOL &&
        task->element != XR_XIR_I64 && task->element != XR_XIR_STRING &&
        !xr_xir_type_is_array(c->source->types, task->element);
}
/* Whether a channel transports a message of TYPE as the only row of an Array:
 * it is neither a word nor one reference. */
static bool lower_message_boxes(const Lower *c, XrLirType type) {
    return !xr_lir_channel_scalar(type) && !xr_lir_task_owner_argument(c->module, type);
}
/* Whether a task receives an argument of TYPE as the only row of an Array: it
 * is neither a word nor one reference. */
static bool lower_task_boxes(const Lower *c, XrLirType type) {
    return !xr_lir_word_scalar(type) && !xr_lir_task_owner_argument(c->module, type) &&
        !xr_lir_task_callable_argument(c->module, type);
}
/* The same for what a generator yields, and for what its Iterator keeps for it. */
static bool lower_element_boxes(const Lower *c, XrLirType type) {
    return type != XR_LIR_UNIT && !xr_lir_iterator_handle(c->module, type) && lower_message_boxes(c, type);
}
static bool lower_generator_boxes(const Lower *c, XrLirType type) {
    return !xr_lir_generator_argument(c->module, type);
}
static bool lower_argument_boxes(const Lower *c, const XrXirInstruction *op, XrLirType type) {
    return op->op == XR_XIR_GENERATOR_NEW ? lower_generator_boxes(c, type) : lower_task_boxes(c, type);
}
/* The declared business error a read of TaskResult.Error rebuilds, or zero. */
static XrXirType lower_task_result_error(const Lower *c, const XrXirFunction *f, const XrXirInstruction *op) {
    XrXirTaskResultType outcome = {0};
    if (op->op != XR_XIR_ENUM_GET || op->immediate != XR_XIR_TASK_RESULT_ERROR || op->args[1] ||
        !xr_xir_task_result_type_info(c->source->types, xr_xir_operand_type(f, op->args[0]), &outcome) ||
        !lower_is_reportable_error(c, outcome.error)) return XR_XIR_UNIT;
    return outcome.error;
}
static XrXirType lower_task_error(const Lower *c, XrXirType type) {
    const XrXirTypeNode *task = xr_xir_type_node(c->source->types, type);
    return task && task->kind == XR_XIR_TYPE_TASK ? task->result : XR_XIR_NEVER;
}
static XrXirType lower_origin_error(const Lower *, const XrXirFunction *, const XrXirInstruction *);
/* A runtime handle or an erased error snapshot needs a distinct Array row. */
static bool lower_array_handle(const Lower *c, XrXirType type) {
    if (type == XR_XIR_ERROR) return true;
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return node && (node->kind == XR_XIR_TYPE_ATOMIC || node->kind == XR_XIR_TYPE_TASK ||
        node->kind == XR_XIR_TYPE_ITERATOR || xr_xir_type_kind_is_channel_endpoint(node->kind));
}
/* The row of an Array<ELEMENT>. */
static XrLirType lower_array_row(const Lower *c, XrXirType element) {
    if (lower_array_handle(c, element)) return xr_lir_internal_array_row(c->module, lower_type(c, element));
    XrLirType inline_element = element == XR_XIR_JSON_VALUE ? c->json_scalar : lower_constructed_type(c, element);
    if (xr_lir_inline_array_ordinal(c->module, inline_element)) return inline_element;
    switch (element) {
    case XR_XIR_BOOL: return XR_LIR_I1;
    case XR_XIR_I64: return XR_LIR_I64;
    case XR_XIR_STRING: return XR_LIR_STRING;
    case XR_XIR_U8: return XR_LIR_U8;
    case XR_XIR_U32: return XR_LIR_U32;
    case XR_XIR_U64: return XR_LIR_U64;
    case XR_XIR_F64: return XR_LIR_F64;
    case XR_XIR_RUNE: return XR_LIR_RUNE;
    case XR_XIR_I8: return XR_LIR_I8;
    case XR_XIR_I16: return XR_LIR_I16;
    case XR_XIR_U16: return XR_LIR_U16;
    case XR_XIR_I32: return XR_LIR_I32;
    case XR_XIR_F32: return XR_LIR_F32;
    default: return XR_LIR_TYPE_INVALID;
    }
}
static XrLirType lower_array_element(const Lower *c, XrXirType type) {
    return xr_xir_type_is_array(c->source->types, type) ?
        lower_array_row(c, xr_xir_array_element(c->source->types, type)) : XR_LIR_TYPE_INVALID;
}

static bool lower_managed_type(const Lower *c, XrLirType type) {
    return xr_lir_block_owner_type(c->module, type);
}
/* XIR types whose text PRINT formats itself; their LIR types are exactly
 * the ones xr_lir_print_operand admits. */
static bool lower_print_direct(XrXirType type) {
    return type == XR_XIR_I64 || type == XR_XIR_U8 || type == XR_XIR_F64 || type == XR_XIR_RUNE ||
        type == XR_XIR_BOOL || type == XR_XIR_STRING;
}
/* These scalar values have no direct text operation, but their entire
 * mathematical range fits the existing signed decimal formatter. */
static bool lower_widen_for_text(XrXirType type) {
    return type == XR_XIR_I8 || type == XR_XIR_I16 || type == XR_XIR_I32 || type == XR_XIR_U16;
}
static XrLirOp lower_retain_operation(XrLirType type) {
    return type == XR_LIR_STRING ? XR_LIR_STRING_RETAIN : type == XR_LIR_ARRAY ? XR_LIR_ARRAY_RETAIN :
        type == XR_LIR_MAP_STRING_I64 ? XR_LIR_MAP_RETAIN : XR_LIR_VALUE_RETAIN;
}
static XrLirOp lower_drop_operation(XrLirType type) {
    return type == XR_LIR_STRING ? XR_LIR_STRING_DROP : type == XR_LIR_ARRAY ? XR_LIR_ARRAY_DROP :
        type == XR_LIR_MAP_STRING_I64 ? XR_LIR_MAP_DROP : XR_LIR_VALUE_DROP;
}
static bool lower_map_type(const Lower *c, XrXirType type) {
    return xr_xir_type_is_map(c->source->types, type) &&
        xr_xir_map_key(c->source->types, type) == XR_XIR_STRING &&
        xr_xir_map_element(c->source->types, type) == XR_XIR_I64;
}
/* A Map or a Set whose table has a type of its own. The i64 Map has builtin ones. */
static bool lower_hash_type(const Lower *c, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    return node && (node->kind == XR_XIR_TYPE_SET || (node->kind == XR_XIR_TYPE_MAP && !lower_map_type(c, type)));
}
static const LowerCatchUnion *lower_extra_catch_union(const Lower *c, XrXirType type) {
    if (!c->catch_union_count) return NULL;
    const uint32_t first = XR_XIR_CONSTRUCTED_TYPE_BASE + c->source->types->count;
    const uint32_t index = (uint32_t)type - first;
    return index < c->catch_union_count ? &c->catch_unions[index] : NULL;
}

static const XrXirTypeNode *lower_catch_node(const Lower *c, XrXirType type) {
    const LowerCatchUnion *extra = lower_extra_catch_union(c, type);
    return extra ? &extra->node : xr_xir_type_node(c->source->types, type);
}

/* The physical type of the storage that holds a value of type CONTENTS. */
static XrLirType lower_cell_type(const Lower *c, XrXirType contents) {
    uint32_t id = (uint32_t)contents;
    if (c->constructed_cells && id >= XR_XIR_CONSTRUCTED_TYPE_BASE &&
        id - XR_XIR_CONSTRUCTED_TYPE_BASE < c->source->types->count) {
        XrLirType owned = c->constructed_cells[id - XR_XIR_CONSTRUCTED_TYPE_BASE];
        if (owned) return owned;
    }
    if (id < XR_XIR_CONSTRUCTED_TYPE_BASE && c->plain_cells[id]) return c->plain_cells[id];
    if (lower_map_type(c, contents)) return XR_LIR_MAP_STRING_I64_CELL;
    if (xr_lir_internal_array_element(c->module, lower_array_element(c, contents))) return XR_LIR_ARRAY_CELL;
    return contents == XR_XIR_STRING ? XR_LIR_STRING_CELL :
        contents == XR_XIR_I64 ? XR_LIR_I64_CELL : XR_LIR_TYPE_INVALID;
}
static XrLirType lower_type(const Lower *c, XrXirType type) {
    if (xr_xir_type_is_cell(c->source->types, type)) return lower_cell_type(c, xr_xir_cell_element(c->source->types, type));
    if (type == XR_XIR_ERROR) return XR_LIR_ERASED_ERROR;
    const LowerCatchUnion *extra = lower_extra_catch_union(c, type);
    if (extra) return extra->physical;
    XrXirType atomic = xr_xir_atomic_element(c->source->types, type);
    if (atomic == XR_XIR_I64) return XR_LIR_ATOMIC_I64;
    if (atomic == XR_XIR_F64) return XR_LIR_ATOMIC_F64;
    if (atomic == XR_XIR_BOOL) return XR_LIR_ATOMIC_BOOL;
    XrLirType handle = lower_iterator_type(c, type);
    if (handle) return handle;
    if (xr_xir_type_is_sender(c->source->types, type) || xr_xir_type_is_receiver(c->source->types, type)) {
        bool sender = xr_xir_type_is_sender(c->source->types, type);
        XrXirType element = xr_xir_channel_element(c->source->types, type);
        if (element == XR_XIR_I64) return sender ? XR_LIR_SENDER_I64 : XR_LIR_RECEIVER_I64;
        if (element == XR_XIR_STRING) return sender ? XR_LIR_SENDER_STRING : XR_LIR_RECEIVER_STRING;
        return lower_constructed_type(c, type);
    }
    if (type == XR_XIR_JSON_VALUE) return c->json_scalar;
    if (type == XR_XIR_BUFFER_STORAGE) return c->buffer_storage;
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (node && node->element == XR_XIR_U8) {
        if (node->kind == XR_XIR_TYPE_MUT_PTR) return c->buffer_pointer;
        if (node->kind == XR_XIR_TYPE_PTR) return c->readonly_pointer;
    }
    XrLirType owned = lower_constructed_type(c, type);
    if (owned && !xr_lir_array_collection_element(c->module, owned)) return owned;
    if (lower_map_type(c, type)) return XR_LIR_MAP_STRING_I64;
    if (lower_array_element(c, type)) return XR_LIR_ARRAY;
    if (type == XR_XIR_UNIT)
        return XR_LIR_UNIT;
    if (type == XR_XIR_RUNE)
        return XR_LIR_RUNE;
    if (type == XR_XIR_I64)
        return XR_LIR_I64;
    if (type == XR_XIR_U8)
        return XR_LIR_U8;
    if (type == XR_XIR_U16)
        return XR_LIR_U16;
    if (type == XR_XIR_U32)
        return XR_LIR_U32;
    if (type == XR_XIR_U64)
        return XR_LIR_U64;
    /* Narrow scalars and their bit operations preserve the exact width.
     * Other width-sensitive arithmetic remains closed during admission. */
    if (type == XR_XIR_I8)
        return XR_LIR_I8;
    if (type == XR_XIR_I16)
        return XR_LIR_I16;
    if (type == XR_XIR_I32)
        return XR_LIR_I32;
    if (type == XR_XIR_F32)
        return XR_LIR_F32;
    if (type == XR_XIR_BOOL)
        return XR_LIR_I1;
    if (type == XR_XIR_F64)
        return XR_LIR_F64;
    if (type == XR_XIR_STRING)
        return XR_LIR_STRING;
    return XR_LIR_TYPE_INVALID;
}
/* Whether the display operation makes the text of a value of TYPE. */
static bool lower_display_type(const Lower *c, XrXirType type) {
    return xr_lir_display_type(c->module, lower_type(c, type), lower_array_element(c, type));
}
