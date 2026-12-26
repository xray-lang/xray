/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable_import.inc.c - Iterative receiving of constructed dependencies
 *
 * KEY CONCEPT:
 *   Inline dependencies precede their user. A reverse marking pass and a
 *   forward receiving pass import only the requested shape without recursive C calls.
 */
static void lir_import_dependency(uint8_t *needed, XrLirType dependency) {
    if (dependency >= XR_LIR_TYPE_COUNT) needed[dependency - XR_LIR_TYPE_COUNT] = 1;
}

static XrLirType lir_imported_dependency(const XrLirType *mapping, XrLirType type) {
    return type < XR_LIR_TYPE_COUNT ? type : mapping[type - XR_LIR_TYPE_COUNT];
}

/* A constructed element names a type of the source pool too, and it needs the
 * rows of an Array in the receiving one. */
static XrLirStatus lir_import_array_element(XrLirModule *target, const XrLirType *mapping, XrLirType *element) {
    if (*element < XR_LIR_TYPE_COUNT) return XR_LIR_OK;
    *element = lir_imported_dependency(mapping, *element);
    return xr_lir_require_inline_array_element(target, *element);
}

static XrLirStatus lir_import_dependencies(XrLirModule *target, const XrLirModule *source,
    XrLirType type, XrLirType *output) {
    if (target == source) { *output = type; return XR_LIR_OK; }
    uint32_t count = type - XR_LIR_TYPE_COUNT + 1;
    uint8_t *needed = lir_allocate(target, count, sizeof(*needed));
    XrLirType *mapping = lir_allocate(target, count, sizeof(*mapping));
    XrLirCallableParameter *parameters = NULL;
    XrLirRecordField *fields = NULL;
    XrLirRecordArgument *arguments = NULL;
    XrLirSumVariant *variants = NULL;
    XrLirStatus status = target->failure;
    if (!needed || !mapping) goto done;
    memset(needed, 0, count * sizeof(*needed));
    memset(mapping, 0, count * sizeof(*mapping));
    needed[count - 1] = 1;
    uint32_t largest = 0, largest_record = 0, largest_arguments = 0, largest_variants = 0, largest_sum = 0;
    for (uint32_t n = count; n-- > 0;) {
        if (!needed[n]) continue;
        const XrLirTypeData *data = &source->types[n];
        lir_import_dependency(needed, data->shape.element);
        if (lir_array_payload_shape(data->shape)) lir_import_dependency(needed, data->cell_element);
        if (data->shape.kind == XR_LIR_TYPE_MAP) lir_import_dependency(needed, (XrLirType)data->shape.count);
        lir_import_dependency(needed, data->class_parent);
        if (data->shape.kind == XR_LIR_TYPE_RECORD || data->shape.kind == XR_LIR_TYPE_TUPLE) {
            if (data->shape.count > largest_record) largest_record = data->shape.count;
            for (uint32_t f = 0; f < data->shape.count; ++f) {
                lir_import_dependency(needed, data->fields[f].type);
                lir_import_dependency(needed, data->fields[f].array_element);
            }
        }
        if (data->record.argument_count > largest_arguments) largest_arguments = data->record.argument_count;
        for (uint32_t a = 0; a < data->record.argument_count; ++a) {
            lir_import_dependency(needed, data->record.arguments[a].type);
            lir_import_dependency(needed, data->record.arguments[a].array_element);
        }
        if (data->shape.kind == XR_LIR_TYPE_SUM) {
            if (data->variant_count > largest_variants) largest_variants = data->variant_count;
            uint32_t total = 0;
            for (uint32_t v = 0; v < data->variant_count; ++v) {
                for (uint32_t f = 0; f < data->variants[v].field_count; ++f) {
                    const XrLirRecordField *field = &data->fields[data->variants[v].field_begin + f];
                    lir_import_dependency(needed, field->type);
                    if (data->record.flags != LIR_SUM_RECURSIVE_ARRAY || field->array_element != XR_LIR_TYPE_COUNT + n)
                        lir_import_dependency(needed, field->array_element);
                }
                total += data->variants[v].field_count;
            }
            if (total > largest_sum) largest_sum = total;
        }
        if (data->shape.kind != XR_LIR_TYPE_CALLABLE) continue;
        lir_import_dependency(needed, data->callable.error_type);
        lir_import_dependency(needed, data->callable.result_element);
        if (data->callable.parameter_count > largest) largest = data->callable.parameter_count;
        for (uint32_t p = 0; p < data->callable.parameter_count; ++p) {
            lir_import_dependency(needed, data->callable.parameters[p].type);
            lir_import_dependency(needed, data->callable.parameters[p].array_element);
        }
    }
    parameters = largest ? lir_allocate(target, largest, sizeof(*parameters)) : NULL;
    if (largest && !parameters) { status = target->failure; goto done; }
    uint32_t largest_fields = largest_record > largest_sum ? largest_record : largest_sum;
    fields = largest_fields ? lir_allocate(target, largest_fields, sizeof(*fields)) : NULL;
    if (largest_fields && !fields) { status = target->failure; goto done; }
    arguments = largest_arguments ? lir_allocate(target, largest_arguments, sizeof(*arguments)) : NULL;
    if (largest_arguments && !arguments) { status = target->failure; goto done; }
    variants = largest_variants ? lir_allocate(target, largest_variants, sizeof(*variants)) : NULL;
    if (largest_variants && !variants) { status = target->failure; goto done; }
    for (uint32_t n = 0; n < count && status == XR_LIR_OK; ++n) {
        if (!needed[n]) continue;
        const XrLirTypeData *data = &source->types[n];
        XrLirTypeView shape = data->shape;
        shape.element = lir_imported_dependency(mapping, shape.element);
        if (shape.kind == XR_LIR_TYPE_MAP) shape.count = lir_imported_dependency(mapping, (XrLirType)shape.count);
        XrLirCallableType callable = data->callable;
        XrLirRecordIdentity record = data->record;
        uint32_t sum_fields = 0;
        if (shape.kind == XR_LIR_TYPE_SUM) {
            for (uint32_t v = 0; v < data->variant_count; ++v) {
                variants[v] = data->variants[v];
                for (uint32_t f = 0; f < variants[v].field_count; ++f) {
                    fields[sum_fields] = data->fields[variants[v].field_begin + f];
                    fields[sum_fields].type = lir_imported_dependency(mapping, fields[sum_fields].type);
                    ++sum_fields;
                }
            }
        }
        if (shape.kind == XR_LIR_TYPE_CALLABLE) {
            callable.result = shape.element;
            callable.error_type = lir_imported_dependency(mapping, callable.error_type);
            callable.parameters = callable.parameter_count ? parameters : NULL;
            status = lir_import_array_element(target, mapping, &callable.result_element);
            for (uint32_t p = 0; p < callable.parameter_count && status == XR_LIR_OK; ++p) {
                parameters[p] = data->callable.parameters[p];
                parameters[p].type = lir_imported_dependency(mapping, parameters[p].type);
                status = lir_import_array_element(target, mapping, &parameters[p].array_element);
            }
        }
        if (shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_TUPLE) {
            for (uint32_t f = 0; f < shape.count && status == XR_LIR_OK; ++f) {
                fields[f] = data->fields[f];
                fields[f].type = lir_imported_dependency(mapping, fields[f].type);
                status = lir_import_array_element(target, mapping, &fields[f].array_element);
            }
        }
        record.arguments = record.argument_count ? arguments : NULL;
        for (uint32_t a = 0; a < record.argument_count && status == XR_LIR_OK; ++a) {
            arguments[a] = data->record.arguments[a];
            arguments[a].type = lir_imported_dependency(mapping, arguments[a].type);
            status = lir_import_array_element(target, mapping, &arguments[a].array_element);
        }
        XrLirType cell_element = data->cell_element;
        if (lir_array_payload_shape(shape) && status == XR_LIR_OK)
            status = lir_import_array_element(target, mapping, &cell_element);
        if (status != XR_LIR_OK) break;
        if (shape.kind == XR_LIR_TYPE_SUM && record.flags == LIR_SUM_RECURSIVE_ARRAY) {
            XrLirType source_self = XR_LIR_TYPE_COUNT + n;
            for (uint32_t f = 0; f < sum_fields && status == XR_LIR_OK; ++f) {
                if (fields[f].array_element == source_self) fields[f].array_element = XR_LIR_TYPE_INVALID;
                else status = lir_import_array_element(target, mapping, &fields[f].array_element);
            }
            if (status != XR_LIR_OK) break;
            record.flags = 0;
            status = xr_lir_internal_recursive_array_sum(target, &record, fields, sum_fields,
                variants, shape.count, &mapping[n]);
            continue;
        }
        for (uint32_t f = 0; f < sum_fields && status == XR_LIR_OK; ++f)
            status = lir_import_array_element(target, mapping, &fields[f].array_element);
        if (status != XR_LIR_OK) break;
        uint32_t prior_types = target->type_count;
        status = lir_intern_type(target, shape,
            shape.kind == XR_LIR_TYPE_CALLABLE ? &callable : NULL, cell_element,
            lir_imported_dependency(mapping, data->class_parent),
            (shape.kind == XR_LIR_TYPE_RECORD || shape.kind == XR_LIR_TYPE_TUPLE) && shape.count ? fields :
                shape.kind == XR_LIR_TYPE_SUM ? fields : NULL,
            (LirNominalType){.identity=record.name ? &record : NULL, .allow_class_fields=data->class_payload_only},
            shape.kind == XR_LIR_TYPE_SUM ? variants : NULL, &mapping[n]);
        if (status == XR_LIR_OK) {
            XrLirTypeData *imported = &target->types[mapping[n] - XR_LIR_TYPE_COUNT];
            if (target->type_count != prior_types) imported->error_sendable = data->error_sendable;
            else if (imported->error_sendable != data->error_sendable) status = lir_fail(target, XR_LIR_INVALID_ARGUMENT);
        }
    }
    if (status == XR_LIR_OK) *output = mapping[count - 1];
done:
    xr_free(parameters);
    xr_free(fields);
    xr_free(arguments);
    xr_free(variants);
    xr_free(mapping);
    xr_free(needed);
    return status;
}
