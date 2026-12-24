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
struct LowerRecordFrame { XrXirType type; uint32_t next; };

/* JSON qualification belongs to the Checked declaration, not its ABI. */
static uint32_t lower_record_flags(const XrXirTypeDescription *description) {
    uint32_t flags = description->definition ? description->definition->flags : description->identity->flags;
    return flags & ~(XR_XIR_NOMINAL_DERIVE_JSON | XR_XIR_NOMINAL_JSON_DECODABLE);
}
static bool lower_record_description(Lower *c, XrXirType type, XrXirTypeDescription *description) {
    if (xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
        c->source->types, type, description) != XR_XIR_OK || description->kind != XR_XIR_TYPE_NOMINAL) return false;
    uint32_t flags = lower_record_flags(description);
    uint32_t native = description->definition ? description->definition->native.native_id : description->identity->native.native_id;
    return description->nominal_kind == XR_XIR_NOMINAL_STRUCT && !native &&
        !(flags & ~(XR_XIR_NOMINAL_MODULE_LITERAL | XR_XIR_NOMINAL_ALIGN_MASK));
}
typedef enum LowerEnumUse {
    LOWER_ENUM_ARRAY_ROW,
    LOWER_ENUM_OPTIONAL_FIELD,
    LOWER_ENUM_RECURSIVE_GROUP
} LowerEnumUse;

/* A direct class field has a finite handle layout. An Array of class
 * references inside an arm still requires a grouped recursive plan. */
static bool lower_inline_array_enum(const Lower *c, XrXirType type, LowerEnumUse use) {
    const XrXirCompileContext *context = xr_xir_compile_artifact_context(c->request->closed);
    XrXirTypeDescription description = {0};
    if (xr_xir_compile_type_description(context, c->source->types, type, &description) != XR_XIR_OK ||
        description.nominal_kind != XR_XIR_NOMINAL_ENUM || !description.variant_count) return false;
    if (!description.field_count)
        return use != LOWER_ENUM_RECURSIVE_GROUP && description.instance && !description.instance->argument_count;
    bool backedge = false, needs_group = use == LOWER_ENUM_RECURSIVE_GROUP;
    for (uint32_t n = 0; n < description.field_count; ++n) {
        XrXirFieldDescription field = {0};
        if (xr_xir_compile_description_field(context, &description, n, &field) != XR_XIR_OK || !field.resolved ||
            field.type == XR_XIR_UNIT) return false;
        XrLirType physical = lower_type(c, field.type);
        XrXirType array_element = xr_xir_array_element(c->source->types, field.type);
        if (array_element == type && description.instance && !description.instance->argument_count) {
            backedge = true;
            continue;
        }
        XrXirType leaf = array_element != XR_XIR_UNIT ? array_element : field.type;
        if (xr_xir_type_is_class(c->source->types, leaf)) {
            const XrXirNominalNativeRecord *native = xr_xir_nominal_native_record(c->source->types, leaf);
            if (!native || native->native_id) return false;
            /* Receiving the class still requires its Checked acyclicity proof. */
            if (use != LOWER_ENUM_ARRAY_ROW || array_element != XR_XIR_UNIT) needs_group = true;
            continue;
        }
        if (physical == XR_LIR_ARRAY) {
            XrLirType element = lower_array_element(c, field.type);
            if (xr_lir_internal_array_family(element) != UINT32_MAX && !xr_lir_task_handle(element)) continue;
        }
        if (physical != XR_LIR_STRING && lir_pod_scalar(physical) >= XR_POD_SCALAR_COUNT) return false;
    }
    return backedge || !needs_group;
}

static XrXirType lower_inline_array_source_element(Lower *c, XrXirType type) {
    const XrXirTypeNode *array = xr_xir_type_node(c->source->types, type);
    if (!array || array->kind != XR_XIR_TYPE_ARRAY) return 0;
    if (array->element == XR_XIR_JSON_VALUE || xir_json_nullable_scalar_array_element(c->source->types, type))
        return array->element;
    XrXirTaskResultType outcome = {0};
    if (xr_xir_task_result_type_info(c->source->types, array->element, &outcome))
        return outcome.element == XR_XIR_UNIT && outcome.error == XR_XIR_NEVER ? array->element : 0;
    const XrXirTypeNode *row = xr_xir_type_node(c->source->types, array->element);
    if (row && row->kind == XR_XIR_TYPE_DATA_UNION && row->parameter_count == 2 &&
        xr_xir_data_union_contains(c->source->types, array->element, XR_XIR_STRING) &&
        xr_xir_data_union_contains(c->source->types, array->element, XR_XIR_I64)) return array->element;
    XrXirTypeDescription description = {0};
    if (row && (row->kind == XR_XIR_TYPE_TUPLE || row->kind == XR_XIR_TYPE_CALLABLE ||
        (row->kind == XR_XIR_TYPE_NOMINAL && (xr_xir_type_is_class(c->source->types, array->element) ||
            lower_record_description(c, array->element, &description) ||
            lower_inline_array_enum(c, array->element, LOWER_ENUM_ARRAY_ROW))))) return array->element;
    return 0;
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
static bool lower_class_description(Lower *c, XrXirType type, XrXirTypeDescription *description, XrXirType *base) {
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
    if (xr_xir_class_cycles_query(c->class_cycles, artifact, type, &cycle) != XR_XIR_OK ||
        cycle != XR_XIR_CLASS_CYCLE_ACYCLIC)
        return lower_unsupported(c, "class without a proven acyclic allocation layout");
    if (xr_xir_compile_type_description(xr_xir_compile_artifact_context(artifact), c->source->types,
        type, description) != XR_XIR_OK || description->nominal_kind != XR_XIR_NOMINAL_CLASS)
        return lower_unsupported(c, "class with unresolved Checked field types");
    uint32_t parent = description->definition ? description->definition->parent : description->identity->parent;
    return !parent || lower_class_parent_type(c, parent - 1, base);
}
static bool lower_record_member(Lower *c, const XrXirTypeDescription *description,
    uint32_t index, XrXirFieldDescription *field) {
    if (xr_xir_compile_description_field(xr_xir_compile_artifact_context(c->request->closed),
        description, index, field) != XR_XIR_OK || !field->resolved)
        return lower_unsupported(c, "record field has no resolved Checked description");
    return true;
}
static bool lower_record_finish(Lower *c, XrXirType type, const XrXirTypeDescription *description,
    bool class_type, XrXirType base) {
    uint32_t count = description->field_count;
    XrLirRecordField *fields = count ? lower_alloc(c, count, sizeof(*fields)) : NULL;
    if (count && !fields) return false;
    uint32_t argument_count = description->instance->argument_count;
    XrLirRecordArgument *arguments = argument_count ? lower_alloc(c, argument_count, sizeof(*arguments)) : NULL;
    if (argument_count && !arguments) { xr_free(fields); return false; }
    bool good = true;
    for (uint32_t n = 0; n < count && good; ++n) {
        XrXirFieldDescription member = {0};
        good = lower_record_member(c, description, n, &member);
        XrLirType field = good ? lower_type(c, member.type) : XR_LIR_TYPE_INVALID;
        XrLirType element = good && field == XR_LIR_ARRAY ? lower_array_element(c, member.type) : XR_LIR_TYPE_INVALID;
        bool owned_class = good && xr_xir_type_is_class(c->source->types, member.type) &&
            xr_lir_class_payload(c->module, field, NULL) && !xr_lir_class_storage(c->module, field);
        if (good && !(field == XR_LIR_STRING || lir_inline_scalar(field) ||
            field == XR_LIR_RUNE || xr_lir_channel_endpoint(c->module, field) ||
            xr_lir_function_owner_type(c->module, field) ||
            (!class_type && (xr_lir_map_value_type(c->module, field) ||
                xr_lir_record_scalar_optional(c->module, field) || xr_lir_json_scalar_type(c->module, field) ||
                owned_class || xr_lir_internal_fixed_array_type(c->module, field) ||
                (xr_xir_type_is_enum(c->source->types, member.type) &&
                    (xr_lir_record_tag_enum(c->module, field) || xr_lir_record_rune_enum(c->module, field) ||
                        xr_lir_invoke_string_array_enum(c->module, field) ||
                        xr_lir_record_callback_enum(c->module, field))) ||
                (field == XR_LIR_ARRAY && xr_lir_record_array_field_supported(c->module, element,
                    (member.flags & XR_XIR_FIELD_MUTABLE) != 0)))) ||
            (class_type && (xr_lir_recursive_array_sum_type(c->module, field) ||
                (field == XR_LIR_ARRAY &&
                    (xr_lir_class_array_field_supported(element) ||
                        xr_lir_class_inline_array_element(c->module, element))) ||
                xr_lir_class_payload(c->module, field, NULL) ||
                xr_lir_atomic_handle(field) ||
                xr_lir_internal_class_only_field(c->module, field) || xr_lir_class_map_field(c->module, field))) ||
            xr_lir_inline_aggregate_type(c->module, field))) good = lower_unsupported(c, "record field has no canonical physical carrier");
        fields[n] = (XrLirRecordField){member.name.bytes, member.name.length, field, member.flags, element};
    }
    for (uint32_t a = 0; a < argument_count && good; ++a) {
        XrXirType actual = description->instance->arguments[a];
        arguments[a] = (XrLirRecordArgument){lower_type(c, actual), lower_array_element(c, actual)};
        if (!arguments[a].type) good = lower_unsupported(c, "struct type argument has no canonical physical carrier");
    }
    uint32_t native = description->definition ? description->definition->native.native_id : description->identity->native.native_id;
    uint32_t storage = native == XR_NATIVE_DECLARATION_FILE_STORAGE ? native : 0;
    if (native == XR_NATIVE_DECLARATION_NET_CONN_STORAGE || native == XR_NATIVE_DECLARATION_NET_LISTENER_STORAGE ||
        native == XR_NATIVE_DECLARATION_TLS_CONTEXT_STORAGE || native == XR_NATIVE_DECLARATION_PROTECTED_SLOT_STORAGE)
        storage = native;
    if (good && storage && (!class_type || base || count))
        good = lower_unsupported(c, "invalid host storage class");
    XrLirRecordIdentity identity = {.module=description->module.bytes, .module_length=description->module.length,
        .name=description->name.bytes, .name_length=description->name.length, .arguments=arguments,
        .argument_count=argument_count, .exported=description->definition ? description->definition->exported : description->identity->exported,
        .flags=class_type ? 0 : lower_record_flags(description),
        .native_id=storage, .role=lower_type_role(c, type)};
    XrLirType physical = XR_LIR_TYPE_INVALID;
    if (good && class_type) {
        XrLirType parent = base ? lower_type(c, base) : XR_LIR_TYPE_INVALID;
        XrLirType declared = lower_type(c, type);
        if (base && !parent) good = lower_unsupported(c, "class parent layout has no exact physical carrier");
        else if (declared) {
            physical = declared;
            good = lower_build(c, xr_lir_internal_class_define(c->module, declared, &identity, fields, count, parent));
        } else good = lower_build(c, xr_lir_internal_named_class_type(c->module, &identity, fields, count, parent, &physical));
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
    if (!xr_lir_channel_scalar(message) && !xr_lir_task_owner_argument(c->module, message))
        return lower_unsupported(c, "channel message type");
    c->arrays |= message == XR_LIR_ARRAY;
    return lower_build(c, xr_lir_channel_type(c->module, node->kind == XR_XIR_TYPE_SENDER, message, element,
        &c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
}
/* Whether TYPE is a class that has its handle but not its fields yet. */
static bool lower_class_is_open(const Lower *c, XrXirType type) {
    XrLirType physical = lower_constructed_type(c, type);
    return physical && xr_lir_internal_class_is_open(c->module, physical);
}
static void lower_push_frame(Lower *c, LowerRecordFrame *frames, uint32_t *depth, XrXirType type) {
    frames[(*depth)++] = (LowerRecordFrame){type, 0};
    c->constructed_places[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE] =
        (uint32_t)(frames - c->constructed_frames) + *depth;
}
static void lower_pop_frame(Lower *c, const LowerRecordFrame *frames, uint32_t *depth) {
    c->constructed_places[(uint32_t)frames[--*depth].type - XR_XIR_CONSTRUCTED_TYPE_BASE] = 0;
}
/* TYPE waits for itself. A signature needs only the handle of a class, so the
 * class that a signature on the way back names is declared here. What waited
 * for its fields starts again after that signature is there. Without such a
 * signature the value would have to hold itself. */
static bool lower_receive_cycle(Lower *c, LowerRecordFrame *frames, uint32_t *depth, XrXirType type) {
    const XrXirTypes *types = c->source->types;
    uint32_t place = c->constructed_places[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE] - 1;
    uint32_t start = (uint32_t)(frames - c->constructed_frames);
    XrXirType named = type;
    for (uint32_t n = *depth; n && start + n > place; --n) {
        if (xr_xir_type_is_callable(types, frames[n - 1].type) && xr_xir_type_is_class(types, named)) {
            while (*depth > n) lower_pop_frame(c, frames, depth);
            if (lower_class_is_open(c, named)) return true;
            if (!c->declared_classes)
                c->declared_classes = lower_alloc(c, types->count, sizeof(*c->declared_classes));
            if (!c->declared_classes) return false;
            c->declared_classes[c->declared_class_count++] = named;
            return lower_build(c, xr_lir_internal_class_declare(c->module,
                &c->constructed_types[(uint32_t)named - XR_XIR_CONSTRUCTED_TYPE_BASE]));
        }
        named = frames[n - 1].type;
    }
    for (uint32_t n = place; n < start + *depth; ++n)
        if (xr_xir_type_is_callable(types, c->constructed_frames[n].type))
            return lower_unsupported(c, LOWER_HOLDER_IN_SIGNATURE);
    return lower_unsupported(c, "cyclic canonical record dependency");
}
static bool lower_receive_record_shapes(Lower *c, XrXirType type) {
    uint32_t capacity = c->source->types->count;
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, capacity, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    if (c->constructed_types[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE]) return true;
    if (!c->constructed_frames) c->constructed_frames = lower_alloc(c, capacity, sizeof(*c->constructed_frames));
    if (!c->constructed_places) c->constructed_places = lower_alloc(c, capacity, sizeof(*c->constructed_places));
    if (!c->constructed_frames || !c->constructed_places) return false;
    /* A field such as Array<Array<T?>> enters this walk again for T?. That
     * walk stacks its frames above the ones that wait for it. Each frame has
     * its own type, so the stack never outgrows the types. */
    uint32_t start = c->constructed_depth, depth = 0;
    LowerRecordFrame *frames = c->constructed_frames + start;
    if (c->constructed_places[(uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE])
        return lower_receive_cycle(c, frames, &depth, type);
    lower_push_frame(c, frames, &depth, type);
    bool good = true;
    while (depth && good) {
        c->constructed_depth = start + depth;
        LowerRecordFrame *frame = &frames[depth - 1];
        const XrXirTypeNode *node = xr_xir_type_node(c->source->types, frame->type);
        XrXirType map_row = lower_record_map_row(c, frame->type);
        XrXirTypeDescription description = {0};
        XrXirType base = 0;
        bool class_type = node && node->kind == XR_XIR_TYPE_NOMINAL && xr_xir_type_is_class(c->source->types, frame->type);
        bool record = node && node->kind == XR_XIR_TYPE_NOMINAL &&
            (class_type ? lower_class_description(c, frame->type, &description, &base) : lower_record_description(c, frame->type, &description));
        if (class_type && !record) { good = false; break; }
        bool enumeration = node && node->kind == XR_XIR_TYPE_NOMINAL && xr_xir_type_is_enum(c->source->types, frame->type);
        if (enumeration && xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
            c->source->types, frame->type, &description) != XR_XIR_OK) {
            good = lower_unsupported(c, "enum type has no resolved Checked variants"); break;
        }
        bool callable = node && node->kind == XR_XIR_TYPE_CALLABLE;
        bool tuple = node && node->kind == XR_XIR_TYPE_TUPLE;
        bool channel = node && xr_xir_type_kind_is_channel_endpoint(node->kind);
        /* A row with one payload of its own. */
        bool holder = node && (node->kind == XR_XIR_TYPE_NULLABLE || channel);
        if (!node || (!record && !enumeration && !callable && !tuple && map_row == XR_XIR_UNIT && !holder)) {
            good = lower_unsupported(c, "Nullable payload has no inline POD layout"); break;
        }
        uint32_t count = record ? description.field_count + description.instance->argument_count + (base != 0) :
            enumeration ? description.field_count : callable ? node->parameter_count + 1u : tuple ? node->parameter_count : 1u;
        if (frame->next < count) {
            XrXirType dependency = map_row != XR_XIR_UNIT ? map_row : node->element;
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
            } else if (callable) {
                dependency = frame->next ? node->parameters[frame->next - 1].type : node->result;
                XrXirType lent = xr_xir_cell_element(c->source->types, dependency);
                if (xr_xir_type_is_class(c->source->types, lent)) dependency = lent;
            }
            else if (tuple) dependency = node->parameters[frame->next].type;
            else {
                XrXirType array_element = lower_inline_array_source_element(c, dependency);
                if (array_element == XR_XIR_JSON_VALUE) good = lower_receive_type(c, array_element);
                if (array_element) dependency = array_element;
            }
            ++frame->next;
            if (record_field || tuple || enumeration) {
                XrXirType element = lower_inline_array_source_element(c, dependency);
                bool class_element = (class_field || tuple || enumeration) && element &&
                    xr_xir_type_is_class(c->source->types, element);
                bool recursive_element = (class_field || tuple) && element && !class_element &&
                    lower_inline_array_enum(c, element, LOWER_ENUM_RECURSIVE_GROUP);
                XrXirTypeDescription value_row = {0};
                bool record_element = (record_field || tuple) && element && lower_record_description(c, element, &value_row);
                bool function_element = (record_field || tuple) && element && xr_xir_type_is_callable(c->source->types, element);
                if (class_element || recursive_element || record_element || function_element) {
                    XrLirType physical = lower_constructed_type(c, element);
                    if (physical && !lower_class_is_open(c, element)) {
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
            if (record && !class_type && xr_xir_json_array_type(c->source->types, dependency)) {
                good = lower_receive_type(c, dependency);
                continue;
            }
            if ((record || tuple || holder) && lower_json_map_type(c, dependency)) {
                good = lower_receive_type(c, dependency);
                continue;
            }
            if (class_field && dependency == XR_XIR_BUFFER_STORAGE) {
                if (!xir_mem_buffer_type(c->source->types, frame->type))
                    good = lower_unsupported(c, "Buffer storage requires its owning Checked declaration");
                else good = lower_receive_type(c, dependency);
                continue;
            }
            if ((record || tuple || holder) && dependency == XR_XIR_JSON_VALUE) {
                good = lower_receive_type(c, dependency);
                continue;
            }
            if (xir_json_scalar_map_array_element(c->source->types, dependency)) {
                c->arrays = true;
                good = lower_receive_type(c, dependency);
                continue;
            }
            XrXirType nested_element = lower_nested_array_element(c, dependency);
            if (nested_element && (((record && !class_type) || tuple || holder) ||
                (class_field && xr_xir_array_element(c->source->types, nested_element) == XR_XIR_STRING))) {
                c->arrays = true;
                good = lower_receive_type(c, dependency);
                continue;
            }
            XrXirType nullable_row = record && !class_type ?
                xir_json_nullable_scalar_array_element(c->source->types, dependency) : XR_XIR_UNIT;
            if (nullable_row) {
                XrLirType physical = lower_constructed_type(c, nullable_row);
                if (physical) {
                    c->arrays = true;
                    good = lower_build(c, xr_lir_require_inline_array_element(c->module, physical));
                } else if (c->constructed_places[(uint32_t)nullable_row - XR_XIR_CONSTRUCTED_TYPE_BASE]) {
                    good = lower_receive_cycle(c, frames, &depth, nullable_row);
                } else {
                    --frame->next;
                    lower_push_frame(c, frames, &depth, nullable_row);
                }
                continue;
            }
            const XrXirTypeNode *child = xr_xir_type_node(c->source->types, dependency);
            if (!child || xr_lir_channel_endpoint(c->module, lower_type(c, dependency))) continue;
            /* Class fields have a narrower storage contract than local and module values. */
            if (class_field && child->kind == XR_XIR_TYPE_NULLABLE &&
                xr_xir_type_is_enum(c->source->types, child->element) &&
                !lower_inline_array_enum(c, child->element, LOWER_ENUM_OPTIONAL_FIELD)) {
                good = lower_unsupported(c, "Nullable payload has no inline POD layout");
                break;
            }
            if (class_field && xr_xir_type_is_enum(c->source->types, dependency) &&
                !lower_inline_array_enum(c, dependency, LOWER_ENUM_RECURSIVE_GROUP)) {
                XrXirTypeDescription marker = {0};
                if (xr_xir_compile_type_description(xr_xir_compile_artifact_context(c->request->closed),
                    c->source->types, dependency, &marker) != XR_XIR_OK ||
                    marker.field_count || marker.instance->argument_count)
                    good = lower_unsupported(c, "class enum field requires a payloadless nominal enum");
                else good = lower_receive_type(c, dependency);
                continue;
            }
            if (c->constructed_types[(uint32_t)dependency - XR_XIR_CONSTRUCTED_TYPE_BASE] &&
                (callable || !lower_class_is_open(c, dependency))) continue;
            if (child->kind == XR_XIR_TYPE_NULLABLE || child->kind == XR_XIR_TYPE_NOMINAL ||
                child->kind == XR_XIR_TYPE_CALLABLE || child->kind == XR_XIR_TYPE_TUPLE ||
                xr_xir_type_kind_is_channel_endpoint(child->kind) ||
                (((record && !class_type) || tuple || holder) &&
                    lower_record_map_row(c, dependency) != XR_XIR_UNIT)) {
                if (c->constructed_places[(uint32_t)dependency - XR_XIR_CONSTRUCTED_TYPE_BASE])
                    good = lower_receive_cycle(c, frames, &depth, dependency);
                else lower_push_frame(c, frames, &depth, dependency);
            } else if (child->kind == XR_XIR_TYPE_FIXED_ARRAY)
                good = lower_receive_type(c, dependency);
            continue;
        }
        if (record) good = lower_record_finish(c, frame->type, &description, class_type, base);
        else if (enumeration) good = lower_receive_enum_sum(c, frame->type);
        else if (callable) good = lower_receive_callable(c, frame->type, node);
        else if (tuple) good = lower_tuple_finish(c, frame->type, node);
        else if (channel) good = lower_channel_finish(c, frame->type, node);
        else if (map_row != XR_XIR_UNIT) {
            c->maps = true;
            good = lower_build(c, xr_lir_record_map_type(c->module, lower_type(c, map_row),
                &c->constructed_types[frame->type - XR_XIR_CONSTRUCTED_TYPE_BASE]));
        } else {
            XrXirType inline_element = lower_inline_array_source_element(c, node->element);
            if (inline_element) {
                good = lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, inline_element)));
                if (!good) break;
                c->arrays = true;
            }
            /* A previously received class union shares an erased member carrier.
             * That carrier does not describe all present Optional payloads. */
            XrLirType element = xr_xir_data_union_all_classes(c->source->types, node->element) ?
                XR_LIR_TYPE_INVALID : node->element == XR_XIR_ERROR ? XR_LIR_ERASED_ERROR :
                lower_type(c, node->element);
            XrLirType array_element = element == XR_LIR_ARRAY ? lower_array_element(c, node->element) : XR_LIR_TYPE_INVALID;
            XrLirType *output = &c->constructed_types[(uint32_t)frame->type - XR_XIR_CONSTRUCTED_TYPE_BASE];
            if (inline_element || array_element == XR_LIR_I1 || array_element == XR_LIR_U8 || array_element == XR_LIR_I64 ||
                array_element == XR_LIR_STRING || array_element == XR_LIR_F64 ||
                xr_lir_array_collection_element(c->module, array_element))
                good = lower_build(c, xr_lir_nullable_array_type(c->module, array_element, output));
            else if (!element || element == XR_LIR_ARRAY)
                good = lower_unsupported(c, "Nullable payload has no inline POD layout");
            else good = lower_build(c, xr_lir_nullable_type(c->module, element, output));
        }
        lower_pop_frame(c, frames, &depth);
        /* A declared class whose own frame went away still needs its fields. */
        while (good && !start && !depth && c->defined_class_count < c->declared_class_count) {
            XrXirType declared = c->declared_classes[c->defined_class_count++];
            if (lower_class_is_open(c, declared)) lower_push_frame(c, frames, &depth, declared);
        }
    }
    while (depth) lower_pop_frame(c, frames, &depth);
    c->constructed_depth = start;
    return good;
}
