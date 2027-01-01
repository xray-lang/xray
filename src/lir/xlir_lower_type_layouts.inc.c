/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_lower_type_layouts.inc.c - Registration of compound type layouts
 *
 * KEY CONCEPT:
 *   Register the layouts needed by a value before using its LIR type.
 */
static bool lower_receive_type(Lower *, XrXirType);
static bool lower_receive_array_row(Lower *, XrXirType);
static bool lower_receive_enum_sum(Lower *, XrXirType);
/* Refuses ERROR as an error type, and tells a field that a report cannot show
 * from OTHER. */
static bool lower_error_refused(Lower *c, XrXirType error, const char *other) {
    uint32_t index = (uint32_t)error - XR_XIR_CONSTRUCTED_TYPE_BASE;
    bool field = c->error_types && xr_xir_type_node(c->source->types, error) && c->error_types[index] == LOWER_ERROR_FIELD;
    return lower_unsupported(c, field ? "error enum field of a type that a report cannot show" : other);
}
#include "xlir_lower_callable_types.inc.c"
static XrXirType lower_nested_array_element(const Lower *c, XrXirType type) {
    const XrXirType inner = xr_xir_array_element(c->source->types, type);
    return xr_xir_type_is_array(c->source->types, inner) ? inner : XR_XIR_UNIT;
}
/* A Sendable class. The runtime itself makes the instances of a native one. */
static bool lower_shared_class(const XrXirTypes *types, XrXirType type) {
    const XrXirTypeNode *node = xr_xir_type_node(types, type);
    const XrXirNominalTable *table = types->nominals;
    if (!xr_xir_type_is_class(types, type) || !table || node->nominal.declaration >= table->count) return false;
    const XrXirNominalDeclaration *d = table->declarations ? &table->declarations[node->nominal.declaration] : NULL;
    const XrXirNominalIdentity *identity = d ? NULL : &table->identities[node->nominal.declaration];
    return ((d ? d->flags : identity->flags) & XR_XIR_NOMINAL_SENDABLE) &&
        !(d ? d->native.native_id : identity->native.native_id);
}
/* The declared types the runtime itself acts on. */
static XrLirTypeRole lower_type_role(const Lower *c, XrXirType type) {
    const XrXirTypes *types = c->source->types;
    return xir_context_type(types, type) ? XR_LIR_TYPE_ROLE_CONTEXT :
        xir_weak_type(types, type) ? XR_LIR_TYPE_ROLE_WEAK :
        xir_task_local_key_type(types, type) ? XR_LIR_TYPE_ROLE_TASK_LOCAL_KEY :
        xir_test_failure_type(types, type) ? XR_LIR_TYPE_ROLE_TEST_FAILURE :
        lower_shared_class(types, type) ? XR_LIR_TYPE_ROLE_SHARED : XR_LIR_TYPE_ROLE_NONE;
}
#include "xlir_lower_record_types.inc.c"

/* The active variant selects the owner walk. Ordinary block owners move
 * into the payload. Persistent functions keep an independent code lease. */
static bool lower_sum_payload_carrier(Lower *c, XrXirType type, XrLirType *output, XrLirType *element) {
    if (!lower_receive_type(c, type)) return false;
    XrLirType carrier = lower_type(c, type);
    *element = carrier == XR_LIR_ARRAY ? lower_array_element(c, type) : XR_LIR_TYPE_INVALID;
    *output = carrier;
    return xr_lir_member_type(c->module, carrier, *element) || lower_unsupported(c, "enum payload field type");
}
static bool lower_managed_copy(LowerFunction *, uint32_t, XrLirValue, XrLirValue *);
/* A data union is a compiler-synthesized enum: its canonical member ordinals are
 * the variant ordinals, and each variant carries exactly its member value. The
 * tag separates members that share a numeric family, so `A | B` and `B | A`
 * receive one physical type and `is A` is one tag comparison. */
static bool lower_receive_data_union_sum(Lower *c, XrXirType type) {
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (c->constructed_types[index]) return true;
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (!node || node->kind != XR_XIR_TYPE_DATA_UNION || node->parameter_count < 2 ||
        node->parameter_count > 65535 || !node->parameters)
        return lower_unsupported(c, "data union has no canonical member list");
    uint32_t count = node->parameter_count;
    XrLirRecordField *fields = lower_alloc(c, count, sizeof(*fields));
    XrLirSumVariant *variants = lower_alloc(c, count, sizeof(*variants));
    if (!fields || !variants) { xr_free(fields); xr_free(variants); return false; }
    bool good = true;
    for (uint32_t p = 0; p < count && good; ++p) {
        XrLirType carrier = XR_LIR_TYPE_INVALID, element = XR_LIR_TYPE_INVALID;
        XrXirType member = node->parameters[p].type;
        if (member == XR_XIR_RUNE) carrier = XR_LIR_RUNE;
        else if (!lower_sum_payload_carrier(c, member, &carrier, &element)) { good = false; break; }
        fields[p] = (XrLirRecordField){.type = carrier, .array_element = element};
        variants[p] = (XrLirSumVariant){.field_begin=p,.field_count=1};
    }
    if (good) good = lower_build(c, xr_lir_sum_type(c->module, fields, count, variants, count,
        &c->constructed_types[index]));
    xr_free(fields); xr_free(variants);
    return good;
}
/* A nominal enum becomes one tagged-sum LIR type. Construction, tag reads and
 * payload reads lower to SUM_NEW, SUM_TAG and SUM_GET. */
static bool lower_receive_enum_sum(Lower *c, XrXirType type) {
    const uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    if (c->constructed_types[index]) return true;
    XrXirTypeDescription description = {0};
    if (!lower_value_description(c, type, &description)) return false;
    uint32_t field_count = description.field_count;
    XrLirRecordField *fields = field_count ? lower_alloc(c, field_count, sizeof(*fields)) : NULL;
    XrLirSumVariant *variants = lower_alloc(c, description.variant_count, sizeof(*variants));
    if ((field_count && !fields) || !variants) { xr_free(fields); return false; }
    XrXirTaskResultType task_result = {0};
    bool observation = xr_xir_task_result_type_info(c->source->types, type, &task_result);
    bool unit_success = observation && task_result.element == XR_XIR_UNIT;
    LowerErrorKind kind = c->error_types ? (LowerErrorKind)c->error_types[index] : LOWER_ERROR_UNKNOWN;
    bool error = kind == LOWER_ERROR_PLAIN || kind == LOWER_ERROR_STRUCTURED;
    bool named = error || (!field_count && !description.instance->argument_count);
    XrLirRecordArgument *arguments = NULL;
    XrLirRecordIdentity identity = {0};
    bool good = lower_nominal_identity(c, type, &description, error, &arguments, &identity);
    uint32_t physical_fields = 0;
    for (uint32_t v = 0; v < description.variant_count && good; ++v) {
        XrXirNominalVariant variant = description.variants[v];
        if (variant.field_begin > field_count || variant.field_count > field_count - variant.field_begin) {
            good = lower_unsupported(c, "enum variant payload range is not resolved");
            break;
        }
        /* The Checked sum retains the Success value field. Unit has one
         * inhabitant and needs only its variant tag in the value image. */
        uint32_t stored = unit_success && v == XR_XIR_TASK_RESULT_SUCCESS ? 0 : variant.field_count;
        variants[v] = (XrLirSumVariant){.field_begin=physical_fields,.field_count=stored,
            .name=named ? variant.name.bytes : NULL,.name_length=named ? variant.name.length : 0};
        for (uint32_t f = 0; f < stored && good; ++f) {
            XrXirFieldDescription member = {0};
            if (!lower_record_member(c, &description, variant.field_begin + f, &member)) { good = false; break; }
            XrLirType carrier = XR_LIR_TYPE_INVALID, element = XR_LIR_TYPE_INVALID;
            if (observation && member.type == XR_XIR_ERROR) carrier = XR_LIR_ERASED_ERROR;
            else if (!lower_sum_payload_carrier(c, member.type, &carrier, &element)) { good = false; break; }
            fields[physical_fields++] = (XrLirRecordField){.type=carrier,.array_element=element,
                .name=error ? member.name.bytes : NULL, .name_length=error ? member.name.length : 0};
        }
    }
    if (good && observation) {
        /* Success and cancellation do not need a materialized error. The
         * erased lane remains an owner even when E is a recursive graph. */
        XrLirType bound = XR_LIR_UNIT;
        if (task_result.error != XR_XIR_NEVER) {
            const XrXirTypeNode *shape = xr_xir_type_node(c->source->types, task_result.error);
            if (shape && shape->kind == XR_XIR_TYPE_UNION) {
                good = lower_receive_error_union(c, task_result.error, shape);
                bound = lower_type(c, task_result.error);
            } else if (lower_is_reportable_error_enum(c, task_result.error)) {
                good = lower_receive_type(c, task_result.error);
                bound = lower_type(c, task_result.error);
            } else bound = XR_LIR_ERASED_ERROR;
        }
        if (good) good = lower_build(c, xr_lir_internal_task_result_type(c->module, bound, fields,
            physical_fields, variants, &c->constructed_types[index]));
    } else if (good && named) {
        good = lower_build(c, error ? xr_lir_error_sum_type(c->module,&identity,fields,physical_fields,variants,
            description.variant_count,&c->constructed_types[index]) :
            xr_lir_internal_payloadless_enum_type(c->module,&identity,variants,
                description.variant_count,&c->constructed_types[index]));
    } else if (good) {
        good = lower_build(c,xr_lir_sum_type(c->module,fields,physical_fields,variants,
            description.variant_count,&c->constructed_types[index]));
    }
    if (good && error) {
        const XrXirProofContext proof = {.module=c->source, .owner={.kind=XR_XIR_CONTEXT_CLOSED}};
        XrXirStatus status = xr_xir_compile_type_markers_prove(xr_xir_compile_artifact_context(c->request->closed),
            &proof, type, XR_XIR_CONSTRAINT_SENDABLE);
        if (status != XR_XIR_OK && status != XR_XIR_BAD_TYPE) {
            lower_error(c, status == XR_XIR_OUT_OF_MEMORY ? XR_LIR_OUT_OF_MEMORY : XR_LIR_UNSUPPORTED,
                "cannot prove whether a displaced error may cross a task boundary");
            good = false;
        } else c->module->types[c->constructed_types[index] - XR_LIR_TYPE_COUNT].error_sendable = status == XR_XIR_OK;
    }
    xr_free(fields); xr_free(variants); xr_free(arguments);
    return good;
}
/* An error union bound becomes the LIR error union of its member enums, in
 * the canonical member order, so a member's variant is its ordinal. */
static bool lower_receive_error_union(Lower *c, XrXirType type, const XrXirTypeNode *node) {
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    if (!c->error_types || c->error_types[index] != LOWER_ERROR_UNION)
        return lower_error_refused(c, type, "error union member other than an error enum");
    if (!c->constructed_types) c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    if (c->constructed_types[index]) return true;
    XrLirType *members = lower_alloc(c, node->parameter_count, sizeof(*members));
    if (!members) return false;
    bool good = true;
    for (uint32_t p = 0; p < node->parameter_count && good; ++p) {
        good = lower_receive_type(c, node->parameters[p].type);
        members[p] = good ? lower_type(c, node->parameters[p].type) : XR_LIR_TYPE_INVALID;
    }
    if (good) good = lower_build(c, xr_lir_error_union_type(c->module, members, node->parameter_count,
        &c->constructed_types[index]));
    xr_free(members);
    return good;
}
static bool lower_receive_array_collection(Lower *c, XrXirType inner) {
    if (lower_constructed_type(c, inner)) return true;
    if (!lower_receive_type(c, inner)) return false;
    if (!c->constructed_types)
        c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
    if (!c->constructed_types) return false;
    XrLirType *element = &c->constructed_types[(uint32_t)inner - XR_XIR_CONSTRUCTED_TYPE_BASE];
    XrLirType child = lower_map_type(c, inner) ?
        lower_type(c, inner) : lower_array_element(c, inner);
    if (!child) return lower_unsupported(c, "Array of Arrays with this element");
    return lower_build(c, xr_lir_intern_array_element(c->module, child, element)) &&
        lower_build(c, xr_lir_require_inline_array_element(c->module, *element));
}

/* Such an Array has a row type, which the type of the handle does not name. */
static bool lower_receive_handle_array(Lower *c, XrXirType handle) {
    if (!lower_receive_type(c, handle)) return false;
    XrLirType inner = lower_type(c, handle), row = XR_LIR_TYPE_INVALID;
    if (!inner) return lower_unsupported(c, "Array of this handle type");
    c->arrays = true;
    return lower_build(c, xr_lir_intern_array_element(c->module, inner, &row)) &&
        lower_build(c, xr_lir_require_inline_array_element(c->module, row));
}

/* Only admitted payloads and signatures receive physical type identities.
 * An unused source descriptor cannot change the retained program's frontier. */
static bool lower_receive_buffer_carrier(Lower *c, uint32_t storage, const char *name, XrLirType *type) {
    static const char owner[] = "builtin:buffer";
    const XrLirRecordIdentity identity = {.module=owner,.module_length=sizeof(owner) - 1,
        .name=name,.name_length=(uint32_t)strlen(name),.native_id=storage};
    return *type || lower_build(c, xr_lir_internal_named_class_type(c->module,
        &identity, NULL, 0, XR_LIR_TYPE_INVALID, type));
}
/* The storage of a class value, of an inline value or of a Map has a type for
 * each type of its contents. Any other one stays without. */
static bool lower_receive_cell(Lower *c, XrXirType contents) {
    if (lower_cell_type(c, contents)) return true;
    if (!lower_receive_type(c, contents)) return false;
    XrLirType payload = lower_type(c, contents);
    uint32_t id = (uint32_t)contents;
    if (!lower_hash_type(c, contents) && !xr_lir_inline_payload(c->module, payload)) return true;
    XrLirType *cell = &c->plain_cells[id < XR_XIR_CONSTRUCTED_TYPE_BASE ? id : 0];
    if (id >= XR_XIR_CONSTRUCTED_TYPE_BASE) {
        if (!c->constructed_cells) c->constructed_cells = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_cells));
        if (!c->constructed_cells) return false;
        cell = &c->constructed_cells[id - XR_XIR_CONSTRUCTED_TYPE_BASE];
    }
    return lower_build(c, xr_lir_value_ref_type(c->module, payload, cell));
}
/* What the rows of an Array<ELEMENT> need. */
static bool lower_receive_array_row(Lower *c, XrXirType element) {
    if (xr_xir_type_is_array(c->source->types, element) || lower_map_type(c, element))
        return lower_receive_array_collection(c, element);
    if (lower_array_handle(c, element)) return lower_receive_handle_array(c, element);
    if (lower_inline_row(c, element)) {
        c->arrays = true;
        return lower_receive_type(c, element) &&
            lower_build(c, xr_lir_require_inline_array_element(c->module, lower_type(c, element)));
    }
    XrLirType row = lower_array_row(c, element);
    uint32_t family = xr_lir_internal_array_family(row);
    if (family != UINT32_MAX && family >= XR_LIR_ARRAY_FIRST_REQUESTED)
        c->module->requested_arrays[family - XR_LIR_ARRAY_FIRST_REQUESTED] = true;
    return true;
}
static bool lower_receive_type(Lower *c, XrXirType type) {
    if (lower_extra_catch_union(c, type)) return true;
    if (xr_xir_type_is_array(c->source->types, type))
        return lower_receive_array_row(c, xr_xir_array_element(c->source->types, type));
    if (type == XR_XIR_JSON_VALUE)
        return c->json_scalar || lower_build(c, xr_lir_internal_json_scalar_type(c->module, &c->json_scalar));
    if (type == XR_XIR_BUFFER_STORAGE)
        return lower_receive_buffer_carrier(c, XR_NATIVE_DECLARATION_BUFFER_STORAGE,
            "Storage", &c->buffer_storage);
    if (lower_hash_type(c, type)) return lower_receive_record_shapes(c, type);
    if (xr_xir_type_is_cell(c->source->types, type))
        return lower_receive_cell(c, xr_xir_cell_element(c->source->types, type));
    const XrXirTypeNode *node = xr_xir_type_node(c->source->types, type);
    if (node && node->kind == XR_XIR_TYPE_TASK) return lower_receive_record_shapes(c, type);
    if (node && node->kind == XR_XIR_TYPE_MUT_PTR && node->element == XR_XIR_U8)
        return lower_receive_buffer_carrier(c, XR_NATIVE_DECLARATION_BUFFER_MUT_PTR,
            "MutPtr", &c->buffer_pointer);
    if (node && node->kind == XR_XIR_TYPE_PTR && node->element == XR_XIR_U8)
        return lower_receive_buffer_carrier(c, XR_NATIVE_DECLARATION_BUFFER_PTR,
            "Ptr", &c->readonly_pointer);
    if (node && node->kind == XR_XIR_TYPE_UNION) return lower_receive_error_union(c, type, node);
    if (node && node->kind == XR_XIR_TYPE_DATA_UNION) return lower_receive_data_union_sum(c, type);
    bool received = false;
    if (!lower_receive_recursive(c, type, &received)) return false;
    if (received) return true;
    if (node && node->kind == XR_XIR_TYPE_NOMINAL && xr_xir_type_is_enum(c->source->types, type))
        return lower_receive_enum_sum(c, type);
    if (node && (node->kind == XR_XIR_TYPE_SLICE || node->kind == XR_XIR_TYPE_MUT_SLICE)) {
        bool exclusive = node->kind == XR_XIR_TYPE_MUT_SLICE;
        bool record = !exclusive && xr_xir_type_is_struct(c->source->types, node->element) &&
            xr_xir_fixed_array_value_element(c->source->types, node->element);
        if (record && !lower_receive_type(c, node->element)) return false;
        XrLirType element = lower_type(c, node->element);
        if (!record && !xr_lir_array_window_element(element))
            return lower_unsupported(c, "Array view element type");
        if (!c->constructed_types)
            c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
        if (!c->constructed_types) return false;
        uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
        return c->constructed_types[index] || lower_build(c,
            exclusive ? xr_lir_mutable_window_type(c->module, element, &c->constructed_types[index]) :
                xr_lir_slice_type(c->module, element, &c->constructed_types[index]));
    }
    if (node && node->kind == XR_XIR_TYPE_CALLABLE) {
        return lower_receive_callable(c, type, node);
    }
    if (node && node->kind == XR_XIR_TYPE_NULLABLE) {
        const XrXirTypeNode *child = xr_xir_type_node(c->source->types, node->element);
        if (child && (child->kind == XR_XIR_TYPE_SLICE || child->kind == XR_XIR_TYPE_MUT_SLICE))
            return lower_unsupported(c, "Nullable Slice requires a checked optional loan");
    }
    XrXirTypeDescription description = {0};
    if (node && (node->kind == XR_XIR_TYPE_NULLABLE || node->kind == XR_XIR_TYPE_TUPLE ||
        node->kind == XR_XIR_TYPE_ITERATOR || lower_fixed_records(node) ||
        (xr_xir_type_kind_is_channel_endpoint(node->kind) && !lower_type(c, type)) ||
        (node->kind == XR_XIR_TYPE_NOMINAL && (xr_xir_type_is_class(c->source->types, type) ||
            lower_record_description(c, type, &description)))))
        return lower_receive_record_shapes(c, type);
    if (!node || node->kind != XR_XIR_TYPE_FIXED_ARRAY) return true;
    if (!c->constructed_types) {
        c->constructed_types = lower_alloc(c, c->source->types->count, sizeof(*c->constructed_types));
        if (!c->constructed_types) return false;
    }
    uint32_t index = (uint32_t)type - XR_XIR_CONSTRUCTED_TYPE_BASE;
    return c->constructed_types[index] || lower_build(c, xr_lir_fixed_array_type(c->module,
        lower_type(c, node->element), node->parameter_count, &c->constructed_types[index]));
}
