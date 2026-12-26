/*
 * xray - Lightweight typed scripting with native concurrency
 * https://www.xray-lang.org
 * Copyright (c) 2026 Xinglei Xu <xingleixu@gmail.com>
 * Licensed under the MIT License
 *
 * xlir_callable_import.inc.c - Iterative receiving of constructed dependencies
 *
 * KEY CONCEPT:
 *   Every type precedes its users, except in a type that contains itself. One
 *   pass marks what the requested type needs, one receives that in the order
 *   of the source, and one gives each recursive type its fields.
 */
typedef struct LirImport {
    const XrLirModule *source;
    XrLirType *mapping; /* Where each received type went. */
    uint8_t *needed;
    uint32_t *pending, count; /* Needed rows whose own parts nobody has looked at. */
    XrLirRecordField *fields;
    XrLirRecordArgument *arguments;
    XrLirCallableParameter *parameters;
} LirImport;

static void lir_import_need(LirImport *import, XrLirType type, XrLirType element) {
    const XrLirType parts[] = {type, element};
    for (uint32_t p = 0; p < 2; ++p) {
        if (parts[p] < XR_LIR_TYPE_COUNT || import->needed[parts[p] - XR_LIR_TYPE_COUNT]) continue;
        import->needed[parts[p] - XR_LIR_TYPE_COUNT] = 1;
        import->pending[import->count++] = parts[p] - XR_LIR_TYPE_COUNT;
    }
}
static bool lir_count_names_type(XrLirTypeKind kind) {
    return kind == XR_LIR_TYPE_MAP || kind == XR_LIR_TYPE_TASK || kind == XR_LIR_TYPE_ITERATOR;
}
static XrLirType lir_imported(const LirImport *import, XrLirType type) {
    return type < XR_LIR_TYPE_COUNT ? type : import->mapping[type - XR_LIR_TYPE_COUNT];
}
/* Marks every row that TYPE needs, and makes room for the longest of each list. */
static XrLirStatus lir_import_mark(XrLirModule *target, LirImport *import, XrLirType type) {
    uint32_t fields = 0, arguments = 0, parameters = 0;
    lir_import_need(import, type, XR_LIR_TYPE_INVALID);
    while (import->count) {
        const XrLirTypeData *data = &import->source->types[import->pending[--import->count]];
        lir_import_need(import, data->shape.element, data->cell_element);
        if (lir_count_names_type(data->shape.kind)) lir_import_need(import, (XrLirType)data->shape.count, XR_LIR_TYPE_INVALID);
        lir_import_need(import, data->class_parent, XR_LIR_TYPE_INVALID);
        const uint32_t held = lir_row_fields(data);
        for (uint32_t f = 0; f < held; ++f) lir_import_need(import, data->fields[f].type, data->fields[f].array_element);
        for (uint32_t a = 0; a < data->record.argument_count; ++a)
            lir_import_need(import, data->record.arguments[a].type, data->record.arguments[a].array_element);
        lir_import_need(import, data->callable.error_type, data->callable.result_element);
        for (uint32_t p = 0; p < data->callable.parameter_count; ++p)
            lir_import_need(import, data->callable.parameters[p].type, data->callable.parameters[p].array_element);
        if (held > fields) fields = held;
        if (data->record.argument_count > arguments) arguments = data->record.argument_count;
        if (data->callable.parameter_count > parameters) parameters = data->callable.parameter_count;
    }
    if (fields) import->fields = lir_allocate(target, fields, sizeof(*import->fields));
    if (arguments) import->arguments = lir_allocate(target, arguments, sizeof(*import->arguments));
    if (parameters) import->parameters = lir_allocate(target, parameters, sizeof(*import->parameters));
    return target->failure;
}
static const XrLirRecordField *lir_imported_fields(LirImport *import, const XrLirTypeData *data) {
    const uint32_t count = lir_row_fields(data);
    for (uint32_t f = 0; f < count; ++f) {
        import->fields[f] = data->fields[f];
        import->fields[f].type = lir_imported(import, data->fields[f].type);
        import->fields[f].array_element = lir_imported(import, data->fields[f].array_element);
    }
    return count ? import->fields : NULL;
}
static XrLirStatus lir_import_row(XrLirModule *target, LirImport *import, uint32_t n) {
    const XrLirTypeData *data = &import->source->types[n];
    XrLirRecordIdentity record = data->record;
    record.arguments = record.argument_count ? import->arguments : NULL;
    for (uint32_t a = 0; a < record.argument_count; ++a)
        import->arguments[a] = (XrLirRecordArgument){lir_imported(import, data->record.arguments[a].type),
            lir_imported(import, data->record.arguments[a].array_element), data->record.arguments[a].source_type};
    XrLirCallableType callable = data->callable;
    callable.result = lir_imported(import, callable.result);
    callable.result_element = lir_imported(import, callable.result_element);
    callable.error_type = lir_imported(import, callable.error_type);
    callable.parameters = callable.parameter_count ? import->parameters : NULL;
    for (uint32_t p = 0; p < callable.parameter_count; ++p) {
        import->parameters[p] = data->callable.parameters[p];
        import->parameters[p].type = lir_imported(import, import->parameters[p].type);
        import->parameters[p].array_element = lir_imported(import, import->parameters[p].array_element);
    }
    XrLirTypeView shape = data->shape;
    shape.element = lir_imported(import, shape.element);
    if (lir_count_names_type(shape.kind)) shape.count = lir_imported(import, (XrLirType)shape.count);
    const uint32_t before = target->type_count;
    XrLirStatus status;
    if (data->recursive) {
        status = xr_lir_internal_declare_recursive_type(target, &record, data->fields, lir_row_fields(data),
            data->variants, data->variant_count, &import->mapping[n]);
    } else {
        status = lir_intern_type(target, shape, shape.kind == XR_LIR_TYPE_CALLABLE ? &callable : NULL,
            lir_imported(import, data->cell_element), lir_imported(import, data->class_parent),
            lir_imported_fields(import, data),
            (LirNominalType){.identity=record.name ? &record : NULL, .allow_class_fields=data->class_payload_only},
            data->variants, &import->mapping[n]);
    }
    if (status != XR_LIR_OK) return status;
    XrLirTypeData *imported = &target->types[import->mapping[n] - XR_LIR_TYPE_COUNT];
    if (target->type_count != before) imported->error_sendable = data->error_sendable;
    else if (imported->error_sendable != data->error_sendable) return lir_fail(target, XR_LIR_INVALID_ARGUMENT);
    /* The users of an element look for the rows of its Array. */
    return data->inline_array_ordinal ? xr_lir_require_inline_array_element(target, import->mapping[n]) : XR_LIR_OK;
}

static XrLirStatus lir_import_dependencies(XrLirModule *target, const XrLirModule *source,
    XrLirType type, XrLirType *output) {
    if (target == source) { *output = type; return XR_LIR_OK; }
    const uint32_t count = source->type_count;
    LirImport import = {.source=source};
    import.needed = lir_allocate(target, count, sizeof(*import.needed));
    import.mapping = lir_allocate(target, count, sizeof(*import.mapping));
    import.pending = lir_allocate(target, count, sizeof(*import.pending));
    XrLirStatus status = target->failure;
    if (import.needed && import.mapping && import.pending) {
        memset(import.needed, 0, count * sizeof(*import.needed));
        memset(import.mapping, 0, count * sizeof(*import.mapping));
        status = lir_import_mark(target, &import, type);
        for (uint32_t n = 0; n < count && status == XR_LIR_OK; ++n)
            if (import.needed[n]) status = lir_import_row(target, &import, n);
        for (uint32_t n = 0; n < count && status == XR_LIR_OK; ++n)
            if (import.needed[n] && source->types[n].recursive)
                status = xr_lir_internal_define_recursive_type(target, import.mapping[n],
                    lir_imported_fields(&import, &source->types[n]));
        if (status == XR_LIR_OK) *output = import.mapping[type - XR_LIR_TYPE_COUNT];
    }
    xr_free(import.fields);
    xr_free(import.arguments);
    xr_free(import.parameters);
    xr_free(import.pending);
    xr_free(import.mapping);
    xr_free(import.needed);
    return status;
}
