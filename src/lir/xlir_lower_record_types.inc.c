/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_record_types.inc.c - Bounded receiving of canonical value shapes
 *
 * KEY CONCEPT:
 *   A heap stack closes dependencies before publishing a physical identity.
 *   Descriptions accept both declaration-backed and identity-backed pools.
 */
#include "../types/xty_comparison.h"
struct LowerRecordFrame { XrXirType type; uint32_t next; };

/* Comparison and JSON derivation and the copy restriction are declaration
 * facts. They leave the physical record layout unchanged. */
static uint32_t lower_record_flags(const XrXirTypeDescription *description) {
    uint32_t flags = description->definition ? description->definition->flags : description->identity->flags;
    return flags & ~(XR_XIR_NOMINAL_DERIVE_JSON | XR_XIR_NOMINAL_JSON_DECODABLE |
                     XR_XIR_NOMINAL_MOVE_ONLY | XR_XIR_NOMINAL_COMPARISONS);
}
static bool lower_record_description(Lower *c, XrXirType type, XrXirTypeDescription *description) {
    if (xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
        c->source->types, type, description) != XR_XIR_OK || description->kind != XR_XIR_TYPE_NOMINAL) return false;
    uint32_t flags = lower_record_flags(description);
    uint32_t native = description->definition ? description->definition->native.native_id : description->identity->native.native_id;
    return description->nominal_kind == XR_XIR_NOMINAL_STRUCT && !native &&
        !(flags & ~(XR_XIR_NOMINAL_MODULE_LITERAL | XR_XIR_NOMINAL_ALIGN_MASK));
}
/* Whether an Array<ELEMENT> keeps the whole value of each element in its row.
 * The only Array of an error union brings the error of a generator. */
static bool lower_inline_row(Lower *c, XrXirType element) {
    const XrXirTypes *types = c->source->types;
    XrXirTaskResultType outcome = {0};
    if (element == XR_XIR_JSON_VALUE || xr_xir_task_result_type_info(types, element, &outcome)) return true;
    const XrXirTypeNode *row = xr_xir_type_node(types, element);
    XrXirTypeDescription description = {0};
    return row && (lower_hash_type(c, element) || row->kind == XR_XIR_TYPE_TUPLE || row->kind == XR_XIR_TYPE_FIXED_ARRAY ||
        row->kind == XR_XIR_TYPE_DATA_UNION || row->kind == XR_XIR_TYPE_UNION ||
        row->kind == XR_XIR_TYPE_CALLABLE || row->kind == XR_XIR_TYPE_NULLABLE ||
        (row->kind == XR_XIR_TYPE_NOMINAL && (xr_xir_type_is_class(types, element) || xr_xir_type_is_enum(types, element) ||
            lower_record_description(c, element, &description))));
}
static XrXirType lower_inline_array_source_element(Lower *c, XrXirType type) {
    const XrXirType element = xr_xir_type_is_array(c->source->types, type) ?
        xr_xir_array_element(c->source->types, type) : XR_XIR_UNIT;
    return element != XR_XIR_UNIT && lower_inline_row(c, element) ? element : 0;
}
static bool lower_class_parent_type(Lower *c, uint32_t declaration, XrXirType *parent) {
    const XrXirTypes *types = c->source->types;
    const XrXirNominalTable *table = types->nominals;
    if (!table || declaration >= table->count)
        return lower_unsupported(c, "class ancestry has no exact Checked declaration");
    if (!c->class_types) {
        c->class_types = lower_alloc(c, table->count, sizeof(*c->class_types));
        if (!c->class_types) return false;
        for (uint32_t i = 0; i < types->count; ++i) {
            const XrXirTypeNode *node = &types->nodes[i];
            XrXirType type = (XrXirType)(XR_XIR_CONSTRUCTED_TYPE_BASE + i);
            if (!xr_xir_type_is_class(types, type) || node->nominal.argument_count) continue;
            uint32_t owner = node->nominal.declaration;
            if (c->class_types[owner]) {
                lower_error(c, XR_LIR_VERIFY_ERROR, "class declaration has multiple concrete Checked identities");
                return false;
            }
            c->class_types[owner] = type;
        }
    }
    *parent = c->class_types[declaration];
    if (!*parent) return lower_unsupported(c, "class ancestry has no exact non-generic Checked instance");
    return true;
}
/* The class that TYPE extends, or zero. */
static bool lower_class_base(Lower *c, XrXirType type, XrXirType *base) {
    const XrXirNominalTable *table = c->source->types->nominals;
    const uint32_t declaration = xr_xir_type_node(c->source->types, type)->nominal.declaration;
    const uint32_t parent = !table || declaration >= table->count ? 0 : table->declarations ?
        table->declarations[declaration].parent : table->identities[declaration].parent;
    *base = 0;
    return !parent || lower_class_parent_type(c, parent - 1, base);
}
/* Whether nothing that OWNER holds can lead back to it. OWNER is a class or the
 * Cell of a captured variable. */
static bool lower_acyclic(Lower *c, XrXirType owner, const char *refusal) {
    const XrXirArtifact *artifact = c->request->closed;
    if (!c->class_cycles) {
        XrXirStatus status = xr_xir_class_cycles_build(artifact, &c->class_cycles, NULL);
        if (status != XR_XIR_OK) {
            lower_error(c, status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_VERIFY_ERROR,
                "class lowering requires Checked allocation-cycle facts");
            return false;
        }
    }
    XrXirClassCycleKind cycle;
    return (xr_xir_class_cycles_query(c->class_cycles, artifact, owner, &cycle) == XR_XIR_OK &&
        cycle == XR_XIR_CLASS_CYCLE_ACYCLIC) || lower_unsupported(c, refusal);
}
static bool lower_class_description(Lower *c, XrXirType type, XrXirTypeDescription *description, XrXirType *base) {
    const XrXirArtifact *artifact = c->request->closed;
    if (!lower_acyclic(c, type, "class without a proven acyclic allocation layout")) return false;
    if (xr_xir_compile_type_description(xr_xir_compile_artifact_context(artifact), c->source->types,
        type, description) != XR_XIR_OK || description->nominal_kind != XR_XIR_NOMINAL_CLASS)
        return lower_unsupported(c, "class with unresolved Checked field types");
    return lower_class_base(c, type, base);
}
static bool lower_record_member(Lower *c, const XrXirTypeDescription *description,
    uint32_t index, XrXirFieldDescription *field) {
    if (xr_xir_compile_description_field(xr_xir_compile_artifact_context(c->request->closed),
        description, index, field) != XR_XIR_OK || !field->resolved)
        return lower_unsupported(c, "record field has no resolved Checked description");
    return true;
}
/* The flags of a field of the struct or class TYPE. */
static uint32_t lower_field_flags(const Lower *c, XrXirType type, uint32_t flags) {
    const bool guarded = lower_shared_class(c->source->types, type) && xr_xir_field_guarded(XR_XIR_NOMINAL_SENDABLE, flags);
    return guarded ? flags | XR_LIR_RECORD_GUARDED : flags;
}
#include "xlir_lower_recursive_types.inc.c"
static bool lower_record_finish(Lower *c, XrXirType type, const XrXirTypeDescription *description,
    bool class_type, XrXirType base) {
    uint32_t count = description->field_count;
    XrLirRecordField *fields = count ? lower_alloc(c, count, sizeof(*fields)) : NULL;
    if (count && !fields) return false;
    bool good = true;
    for (uint32_t n = 0; n < count && good; ++n) {
        XrXirFieldDescription member = {0};
        good = lower_record_member(c, description, n, &member);
        XrLirType field = good ? lower_type(c, member.type) : XR_LIR_TYPE_INVALID;
        XrLirType element = good && field == XR_LIR_ARRAY ? lower_array_element(c, member.type) : XR_LIR_TYPE_INVALID;
        fields[n] = (XrLirRecordField){member.name.bytes, member.name.length, field,
            lower_field_flags(c, type, member.flags), element};
        if (good && !xr_lir_record_field_type(c->module, &fields[n], class_type))
            good = lower_unsupported(c, "record field has no canonical physical carrier");
    }
    XrLirRecordArgument *arguments = NULL;
    XrLirRecordIdentity identity = {0};
    good = good && lower_nominal_identity(c, type, description, true, &arguments, &identity);
    uint32_t native = description->definition ? description->definition->native.native_id : description->identity->native.native_id;
    uint32_t storage = native == XR_NATIVE_DECLARATION_FILE_STORAGE ? native : 0;
    if (native == XR_NATIVE_DECLARATION_NET_CONN_STORAGE || native == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
        native == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE)
        storage = native;
    if (good && storage && (!class_type || base || count))
        good = lower_unsupported(c, "invalid host storage class");
    identity.flags = class_type ? 0 : lower_record_flags(description);
    identity.native_id = storage;
    XrLirType physical = XR_LIR_TYPE_INVALID;
    if (good && class_type) {
        XrLirType parent = base ? lower_type(c, base) : XR_LIR_TYPE_INVALID;
        if (base && !parent) good = lower_unsupported(c, "class parent layout has no exact physical carrier");
        else good = lower_build(c, xr_lir_internal_named_class_type(c->module, &identity, fields, count, parent, &physical));
    } else if (good) good = lower_build(c, xr_lir_record_type(c->module, &identity, fields, count, &physical));
    if (good) c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE] = physical;
    xr_free(arguments);
    xr_free(fields);
    return good;
}
static bool lower_tuple_finish(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    uint32_t count = node->parameter_count;
    if (!count || count > 65535) return lower_unsupported(c, "Tuple has no admitted positional arity");
    XrLirRecordField *fields = lower_alloc(c, count, sizeof(*fields));
    if (!fields) return false;
    for (uint32_t f = 0; f < count; ++f) {
        XrXirType field_type = node->parameters[f].type;
        XrLirType field = lower_type(c, field_type);
        XrLirType element = field == XR_LIR_ARRAY ? lower_array_element(c, field_type) : XR_LIR_TYPE_INVALID;
        if (!xr_lir_tuple_field_type(c->module, field, element)) {
            xr_free(fields);
            return lower_unsupported(c, "Tuple field has no canonical inline value carrier");
        }
        fields[f] = (XrLirRecordField){.type=field,.array_element=element};
    }
    bool good = lower_build(c, xr_lir_tuple_type(c->module, fields, count,
        &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
    xr_free(fields);
    return good;
}
/* An end of a channel, once the type of its message is there. */
static bool lower_channel_finish(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    XrXirType inline_element = lower_inline_array_source_element(c, node->element);
    if (inline_element &&
        !lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, inline_element)))) return false;
    XrLirType message = lower_type(c, node->element);
    XrLirType element = message == XR_LIR_ARRAY ? lower_array_element(c, node->element) : XR_LIR_TYPE_INVALID;
    if (lower_message_boxes(c, message)) {
        if (!lower_receive_array_row(c, node->element)) return false;
        element = lower_array_row(c, node->element);
        message = XR_LIR_ARRAY;
        if (!element) return lower_unsupported(c, "channel message type");
    }
    c->arrays |= message == XR_LIR_ARRAY;
    return lower_build(c, xr_lir_channel_type(c->module, node->kind == XR_XIR_TYPE_SENDER, message, element,
        &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
}
/* A task, once the type of its result is there. Its record has room for one
 * word or one reference, so any other result is the only row of an Array. */
static bool lower_task_finish(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    const XrXirType result = node->element, failure = node->result;
    const bool wraps = lower_task_wraps(c, type);
    if (!lower_receive_type(c, result) || (wraps && !lower_receive_array_row(c, result))) return false;
    const XrLirType delivered = wraps ? XR_LIR_ARRAY : lower_type(c, result);
    const XrLirType row = wraps ? lower_array_row(c, result) : lower_array_element(c, result);
    if (delivered == XR_LIR_ARRAY && !row) return lower_unsupported(c, "Task result type");
    c->arrays |= delivered == XR_LIR_ARRAY;
    if (failure != XR_XIR_NEVER && !lower_is_reportable_error(c, failure)) return lower_unsupported(c, "Task error type");
    if (failure != XR_XIR_NEVER && !lower_receive_type(c, failure)) return false;
    return lower_build(c, xr_lir_task_type(c->module, delivered, row,
        failure == XR_XIR_NEVER ? XR_LIR_TYPE_INVALID : lower_type(c, failure),
        &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
}
/* The handle of a generator, once the type of its element is there. The element
 * travels as a message does. An erased error is one reference, and any other
 * comes in an Array of its own. */
static bool lower_iterator_finish(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    XrXirType inline_element = lower_inline_array_source_element(c, node->element);
    if (inline_element &&
        !lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, inline_element)))) return false;
    XrLirType element = lower_type(c, node->element), error = XR_LIR_TYPE_INVALID;
    XrLirType array_element = element == XR_LIR_ARRAY ? lower_array_element(c, node->element) : XR_LIR_TYPE_INVALID;
    if (lower_element_boxes(c, element)) {
        if (!lower_receive_array_row(c, node->element)) return false;
        array_element = lower_array_row(c, node->element);
        element = XR_LIR_ARRAY;
        if (!array_element) return lower_unsupported(c, "generator element type");
    }
    if (node->result == XR_XIR_ERROR) error = XR_LIR_ERASED_ERROR;
    else if (!lower_empty_error(node->result)) {
        if (!lower_receive_array_row(c, node->result)) return false;
        error = lower_array_row(c, node->result);
        if (!error) return lower_unsupported(c, "generator error type");
    }
    c->arrays |= element == XR_LIR_ARRAY || error;
    return lower_build(c, xr_lir_iterator_type(c->module, element, array_element, error,
        &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
}
/* A Map or a Set, once the types of its key and its value are there. */
static bool lower_hash_finish(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    XrLirType *output = &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE];
    const bool map = node->kind == XR_XIR_TYPE_MAP;
    const XrXirType content = map ? xr_xir_map_element(c->source->types, type) : node->element;
    XrXirType inline_element = lower_inline_array_source_element(c, content);
    if (inline_element &&
        !lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, inline_element)))) return false;
    const XrLirType key = lower_type(c, map ? xr_xir_map_key(c->source->types, type) : node->element);
    if (!xr_lir_hash_key_valid(c->module, key))
        return lower_unsupported(c, map ? "Map key type" : "Set element type");
    c->maps = true;
    if (!map) return lower_build(c, xr_lir_set_type(c->module, key, output));
    const XrLirType value = lower_type(c, content);
    const XrLirType element = value == XR_LIR_ARRAY ? lower_array_element(c, content) : XR_LIR_TYPE_INVALID;
    if (!xr_lir_member_type(c->module, value, element)) return lower_unsupported(c, "Map value type");
    c->arrays |= value == XR_LIR_ARRAY;
    return lower_build(c, xr_lir_map_type(c->module, key, value, element, output));
}
/* A fixed array with a constructed element waits for that record in the
 * same bounded walk as a field that names the record directly. */
static bool lower_fixed_records(const XrXirTypeNode *node) {
    return node->kind == XR_XIR_TYPE_FIXED_ARRAY && (uint32_t)node->element >= XR_XIR_CONSTRUCTED_TYPE_BASE;
}
static bool lower_receive_record_shapes(Lower *c, XrXirType type) {
    const uint32_t count_types = c->source->types->count;
    uint32_t capacity = 2 * count_types;
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, count_types, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    if (c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]) return true;
    if (!c->constructed_frames) c->constructed_frames = lower_alloc(c, capacity, sizeof(*c->constructed_frames));
    if (!c->constructed_frames) return false;
    /* A field such as Array<Array<T?>> enters this walk again for T?. That
     * walk stacks its frames above the ones that wait for it. Only a type of a
     * cycle can wait twice: outside of the cycle, and for a field of it. */
    uint32_t start = c->constructed_depth;
    if (start >= capacity) return lower_unsupported(c, "cyclic canonical record dependency");
    LowerRecordFrame *frames = c->constructed_frames + start;
    capacity -= start;
    uint32_t depth = 1;
    frames[0] = (LowerRecordFrame){type, 0};
    bool good = true;
    while (depth && good) {
        c->constructed_depth = start + depth;
        LowerRecordFrame *frame = &frames[depth - 1];
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, frame->type);
        bool hash = lower_hash_type(c, frame->type);
        XrXirTypeDescription description = {0};
        XrXirType base = 0;
        bool class_type = node && node->kind == XR_XIR_TYPE_NOMINAL && xr_xir_type_is_class(c->source->types, frame->type);
        bool record = node && node->kind == XR_XIR_TYPE_NOMINAL &&
            (class_type ? lower_class_description(c, frame->type, &description, &base) : lower_record_description(c, frame->type, &description));
        if (class_type && !record) { good = false; break; }
        bool enumeration = node && node->kind == XR_XIR_TYPE_NOMINAL && xr_xir_type_is_enum(c->source->types, frame->type);
        if (enumeration && !lower_value_description(c, frame->type, &description)) { good = false; break; }
        bool callable = node && node->kind == XR_XIR_TYPE_CALLABLE;
        bool tuple = node && node->kind == XR_XIR_TYPE_TUPLE;
        bool channel = node && xr_xir_type_kind_is_channel_endpoint(node->kind);
        bool task = node && node->kind == XR_XIR_TYPE_TASK;
        bool iterator = node && node->kind == XR_XIR_TYPE_ITERATOR;
        /* A row with one payload of its own. */
        bool holder = node && (node->kind == XR_XIR_TYPE_NULLABLE || lower_fixed_records(node) || channel || task || iterator);
        if (!node || (!record && !enumeration && !callable && !tuple && !hash && !holder)) {
            good = lower_unsupported(c, "Nullable payload has no inline POD layout"); break;
        }
        uint32_t count = record ? description.field_count + description.instance->argument_count + (base != 0) :
            enumeration ? description.field_count : callable ? node->parameter_count + 1u : tuple ? node->parameter_count :
            hash && node->kind == XR_XIR_TYPE_MAP ? 2u : 1u;
        if (frame->next < count) {
            XrXirType dependency = !hash || node->kind != XR_XIR_TYPE_MAP ? node->element : frame->next ?
                xr_xir_map_key(c->source->types, frame->type) : xr_xir_map_element(c->source->types, frame->type);
            bool record_field = record && frame->next < description.field_count;
            bool class_field = class_type && record_field;
            if (record || enumeration) {
                if (frame->next < description.field_count) {
                    XrXirFieldDescription member = {0};
                    if (!lower_record_member(c, &description, frame->next, &member)) { good = false; break; }
                    dependency = member.type;
                } else {
                    uint32_t argument = frame->next - description.field_count;
                    dependency = argument < description.instance->argument_count ? description.instance->arguments[argument] : base;
                }
            } else if (callable) dependency = frame->next ? node->parameters[frame->next - 1].type : node->result;
            else if (tuple) dependency = node->parameters[frame->next].type;
            else {
                XrXirType array_element = lower_inline_array_source_element(c, dependency);
                if (array_element == XR_XIR_JSON_VALUE) good = lower_receive_type(c, array_element);
                if (array_element) dependency = array_element;
            }
            ++frame->next;
            /* An Array names the layout of its rows, as a type argument too:
             * the identity of Slot<Array<S>> needs S even without such a field. */
            if (record || tuple || enumeration) {
                XrXirType element = lower_inline_array_source_element(c, dependency);
                const XrXirTypeNode *row = element ? xr_xir_type_node(c->source->types, element) : NULL;
                if (row && (row->kind == XR_XIR_TYPE_NOMINAL || row->kind == XR_XIR_TYPE_TUPLE ||
                        row->kind == XR_XIR_TYPE_CALLABLE || row->kind == XR_XIR_TYPE_NULLABLE ||
                        lower_hash_type(c, element)) &&
                    (!enumeration || xr_xir_type_is_class(c->source->types, element))) {
                    XrLirType physical = lower_constructed_type(c, element);
                    if (physical) {
                        if (!xr_lir_class_storage(c->module, physical)) {
                            c->arrays = true;
                            good = lower_build(c, xr_lir_require_inline_array_element(c->module, physical));
                        }
                        continue;
                    }
                    /* Finish the exact row layout before receiving the Array field. */
                    --frame->next;
                    class_field = false;
                    dependency = element;
                }
            }
            if (record && xr_xir_json_array_type(c->source->types, dependency)) {
                good = lower_receive_type(c, dependency);
                continue;
            }
            if (class_field && dependency == XR_XIR_BUFFER_STORAGE) {
                if (!xir_mem_buffer_type(c->source->types, frame->type))
                    good = lower_unsupported(c, "Buffer storage requires its owning Checked declaration");
                else good = lower_receive_type(c, dependency);
                continue;
            }
            if ((record || tuple || holder || hash) && dependency == XR_XIR_JSON_VALUE) {
                good = lower_receive_type(c, dependency);
                continue;
            }
            const XrXirType item = xr_xir_array_element(c->source->types, dependency);
            const XrXirTypeNode *item_node = xr_xir_type_node(c->source->types, item);
            if (lower_map_type(c, item) || lower_array_handle(c, item) ||
                (item_node && (item_node->kind == XR_XIR_TYPE_FIXED_ARRAY || item_node->kind == XR_XIR_TYPE_DATA_UNION))) {
                c->arrays = true;
                good = lower_receive_type(c, dependency);
                continue;
            }
            XrXirType nested_element = lower_nested_array_element(c, dependency);
            if (nested_element && (record || tuple || holder || hash)) {
                c->arrays = true;
                good = lower_receive_type(c, dependency);
                continue;
            }
            const XrXirTypeNode *child = xr_xir_type_node(c->source->types, dependency);
            if (!child || xr_lir_channel_endpoint(c->module, lower_type(c, dependency))) continue;
            bool received = false;
            good = lower_receive_recursive(c, dependency, &received);
            if (!good || received) continue;
            if (child->kind == XR_XIR_TYPE_NULLABLE || child->kind == XR_XIR_TYPE_NOMINAL ||
                child->kind == XR_XIR_TYPE_CALLABLE || child->kind == XR_XIR_TYPE_TUPLE ||
                child->kind == XR_XIR_TYPE_TASK || child->kind == XR_XIR_TYPE_ITERATOR || lower_fixed_records(child) ||
                xr_xir_type_kind_is_channel_endpoint(child->kind) || lower_hash_type(c, dependency)) {
                if (depth == capacity) { good = lower_unsupported(c, "cyclic canonical record dependency"); break; }
                frames[depth++] = (LowerRecordFrame){dependency, 0};
            } else if (child->kind == XR_XIR_TYPE_FIXED_ARRAY || child->kind == XR_XIR_TYPE_DATA_UNION)
                good = lower_receive_type(c, dependency);
            continue;
        }
        if (record) good = lower_record_finish(c, frame->type, &description, class_type, base);
        else if (enumeration) good = lower_receive_enum_sum(c, frame->type);
        else if (callable) good = lower_receive_callable(c, frame->type, node);
        else if (tuple) good = lower_tuple_finish(c, frame->type, node);
        else if (channel) good = lower_channel_finish(c, frame->type, node);
        else if (task) good = lower_task_finish(c, frame->type, node);
        else if (iterator) good = lower_iterator_finish(c, frame->type, node);
        else if (hash) good = lower_hash_finish(c, frame->type, node);
        else if (lower_fixed_records(node))
            good = lower_build(c, xr_lir_fixed_array_type(c->module, lower_type(c, node->element), node->parameter_count,
                &c->constructed_types[(uint32_t)frame->type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
        else {
            XrXirType inline_element = lower_inline_array_source_element(c, node->element);
            if (inline_element) {
                good = lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, inline_element)));
                if (!good) break;
                c->arrays = true;
            }
            XrLirType element = node->element == XR_XIR_ERROR ? XR_LIR_ERASED_ERROR :
                lower_type(c, node->element);
            XrLirType array_element = element == XR_LIR_ARRAY ? lower_array_element(c, node->element) : XR_LIR_TYPE_INVALID;
            XrLirType *output = &c->constructed_types[(uint32_t)frame->type - XR_XIR_CONSTRUCTED_TYPE_BASE];
            if (inline_element || array_element)
                good = lower_build(c, xr_lir_nullable_array_type(c->module, array_element, output));
            else if (!element || element == XR_LIR_ARRAY)
                good = lower_unsupported(c, "Nullable payload has no inline POD layout");
            else good = lower_build(c, xr_lir_nullable_type(c->module, element, output));
        }
        --depth;
    }
    c->constructed_depth = start;
    return good;
}
